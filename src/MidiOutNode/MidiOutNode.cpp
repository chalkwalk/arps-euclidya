#include "MidiOutNode.h"

#include <chalkwalk/music/Euclidean.h>

MidiOutNode::MidiOutNode(NoteExpressionManager &midiCtx, ClockManager &clockCtx)
    : noteExpressionManager(midiCtx), clockManager(clockCtx) {
  addMacroParam(&macroPSteps);
  addMacroParam(&macroPBeats);
  addMacroParam(&macroPOffset);
  addMacroParam(&macroRSteps);
  addMacroParam(&macroRBeats);
  addMacroParam(&macroROffset);
  addMacroParam(&macroClockDivisionIndex);
  addMacroParam(&macroSyncModeParam);
  addMacroParam(&macroPatternModeParam);
  addMacroParam(&macroChannelMode);
  addMacroParam(&macroMpeVelX);
  addMacroParam(&macroMpeVelY);
  addMacroParam(&macroMpeVelZ);
  addMacroParam(&macroMpeRatX);
  addMacroParam(&macroMpeRatY);
  addMacroParam(&macroMpeRatZ);
  addMacroParam(&macroMpeGateX);
  addMacroParam(&macroMpeGateY);
  addMacroParam(&macroMpeGateZ);
  addMacroParam(&macroMpeOctX);
  addMacroParam(&macroMpeOctY);
  addMacroParam(&macroMpeOctZ);
  addMacroParam(&macroHumTiming);
  addMacroParam(&macroHumVelocity);
  addMacroParam(&macroHumGate);
  addMacroParam(&macroGatePercent);
  addMacroParam(&macroTempoScale);
}

namespace {
bool stepsAreEqual(const EventStep &a, const EventStep &b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) {
    const auto *na = asNote(a[i]);
    const auto *nb = asNote(b[i]);
    if (na && nb) {
      if (!(*na == *nb)) return false;
    } else if (na != nb) {
      return false;  // one is note, one is CC
    } else {
      // Both are CC events
      const auto *ca = asCC(a[i]);
      const auto *cb = asCC(b[i]);
      if (ca && cb) {
        if (ca->ccNumber != cb->ccNumber || ca->value != cb->value ||
            ca->channel != cb->channel)
          return false;
      }
    }
  }
  return true;
}

int findClosestNoteIndex(const EventStep &stepToFind,
                         const NoteSequence &oldSequence,
                         const NoteSequence &newSequence, int previousIndex) {
  if (newSequence.empty()) {
    return 0;
  }

  int nL = newSequence.size();

  for (int i = 0; i < nL; ++i) {
    int cI = ((previousIndex + i) % nL);
    if (stepsAreEqual(newSequence[(size_t)cI], stepToFind)) {
      return cI;
    }
  }

  for (int i = 0; i < nL; ++i) {
    if (stepsAreEqual(newSequence[(size_t)i], stepToFind)) {
      return i;
    }
  }

  int oL = std::max(1, (int)oldSequence.size());
  return ((previousIndex * nL) / oL) % nL;
}

// Clock division table: PPQ values for each division
// Index: 0=4/1, 1=2/1, 2=1/1, 3=1/2, 4=1/4, 5=1/8, 6=1/16, 7=1/32
constexpr double DIVISIONS[] = {16.0, 8.0, 4.0, 2.0, 1.0, 0.5, 0.25, 0.125};
constexpr int NUM_DIVISIONS = 8;

int countOnes(const std::vector<bool> &pattern, int upTo) {
  int count = 0;
  for (int i = 0; i < upTo && i < (int)pattern.size(); ++i) {
    if (pattern[static_cast<size_t>(i)]) {
      count++;
    }
  }
  return count;
}

int findIndexOfNote(const std::vector<bool> &pattern, int n) {
  int seen = 0;
  for (int i = 0; i < (int)pattern.size(); ++i) {
    if (pattern[static_cast<size_t>(i)]) {
      if (seen == n) {
        return i;
      }
      seen++;
    }
  }
  return 0;  // Should not happen if beats > 0
}

int posMod(long long a, long long m) {
  return static_cast<int>(((a % m) + m) % m);
}

long long floorDiv(long long a, long long b) {
  long long q = a / b;
  long long r = a % b;
  return (r != 0 && ((a < 0) != (b < 0))) ? (q - 1) : q;
}

}  // namespace

void MidiOutNode::clampParameters() {
  pSteps = std::max(1, pSteps);
  pBeats = std::clamp(pBeats, 1, pSteps);
  pOffset = std::clamp(pOffset, -(pSteps + 1) / 2, (pSteps + 1) / 2);

  rSteps = std::max(1, rSteps);
  rBeats = std::clamp(rBeats, 1, rSteps);
  rOffset = std::clamp(rOffset, -(rSteps + 1) / 2, (rSteps + 1) / 2);

  syncMode = static_cast<SyncMode>(resolveMacroInt(macroSyncModeParam, ui_syncMode, 0, 3));
  patternMode = static_cast<PatternMode>(resolveMacroInt(macroPatternModeParam, ui_patternMode, 0, 1));
  channelMode = resolveMacroInt(macroChannelMode, ui_channelMode, 0, 1);
  patternResetOnRelease = (ui_patternResetOnRelease != 0);
  rhythmResetOnRelease = (ui_rhythmResetOnRelease != 0);
  triplet = (ui_triplet != 0);
  passExpressions = (ui_passExpressions != 0);
  flexGate = (ui_flexGate != 0);
  tempoScale = juce::jlimit(0.5f, 2.0f, tempoScale);

  ui_pBeatsMin = 1;
  ui_pBeatsMax = pSteps;
  ui_pOffsetMin = -(pSteps + 1) / 2;
  ui_pOffsetMax = (pSteps + 1) / 2;

  ui_rBeatsMin = 1;
  ui_rBeatsMax = rSteps;
  ui_rOffsetMin = -(rSteps + 1) / 2;
  ui_rOffsetMax = (rSteps + 1) / 2;
}

std::vector<NoteInfo> MidiOutNode::drainPlayingNotes() {
  std::vector<NoteInfo> drained;
  drained.swap(playingNotes);
  pendingNoteOns.clear();
  mptAllocator.reset();
  return drained;
}

void MidiOutNode::flushAndSilence(NoteEventCollector &collector) {
  for (const auto &pn : playingNotes) {
    collector.addNoteOff(pn.channel, pn.noteNumber, 0.0f, 0, pn.noteID);
  }
  playingNotes.clear();
  pendingNoteOns.clear();
  mptAllocator.reset();
}

std::vector<CCLaneState> MidiOutNode::getCCLanesSnapshot() const {
  const juce::SpinLock::ScopedLockType sl(ccLanesLock);
  return ccLanes;
}

void MidiOutNode::setCCLaneAnchor(int ccNumber, float val) {
  const juce::SpinLock::ScopedLockType sl(ccLanesLock);
  for (auto &lane : ccLanes) {
    if (lane.ccNumber == ccNumber) {
      lane.anchorValue = std::clamp(val, 0.0f, 1.0f);
      break;
    }
  }
}

void MidiOutNode::setCCLaneHoldOnRest(int ccNumber, bool hold) {
  const juce::SpinLock::ScopedLockType sl(ccLanesLock);
  for (auto &lane : ccLanes) {
    if (lane.ccNumber == ccNumber) {
      lane.holdOnRest = hold;
      break;
    }
  }
}

void MidiOutNode::setCCLaneSlew(int ccNumber, float slew) {
  const juce::SpinLock::ScopedLockType sl(ccLanesLock);
  for (auto &lane : ccLanes) {
    if (lane.ccNumber == ccNumber) {
      lane.slewAmount = std::clamp(slew, 0.0f, 1.0f);
      break;
    }
  }
}

void MidiOutNode::setCCLaneName(int ccNumber, const juce::String &name) {
  const juce::SpinLock::ScopedLockType sl(ccLanesLock);
  for (auto &lane : ccLanes) {
    if (lane.ccNumber == ccNumber) {
      lane.name = name;
      break;
    }
  }
}

void MidiOutNode::fireSingleNote(NoteEventCollector &collector, int numSamples,
                                 int noteNumber, float velocity, int32_t noteID,
                                 float totalPitchBend, float pressure,
                                 float timbre, bool passExpr, bool emitTuning,
                                 bool usePerNoteChannels, int sampleOffset,
                                 int duration, bool isFlexGate) {
  const int safeOffset = std::clamp(sampleOffset, 0, numSamples - 1);
  int usedChannel = outputChannel;

  if (usePerNoteChannels) {
    auto allocation = mptAllocator.allocate(noteID);
    usedChannel =
        allocation.first + 1;  // slot 0 -> channel 2 (via collector)
    if (allocation.second != -1) {
      auto itC = playingNotes.begin();
      while (itC != playingNotes.end()) {
        if (itC->noteID == allocation.second) {
          collector.addNoteOff(itC->channel, itC->noteNumber, 0.0f, safeOffset,
                               itC->noteID);
          itC = playingNotes.erase(itC);
          break;
        }
        ++itC;
      }
    }
  } else {
    auto itC = playingNotes.begin();
    while (itC != playingNotes.end()) {
      if (itC->channel == usedChannel && itC->noteNumber == noteNumber) {
        collector.addNoteOff(itC->channel, itC->noteNumber, 0.0f, safeOffset,
                             itC->noteID);
        itC = playingNotes.erase(itC);
      } else {
        ++itC;
      }
    }
  }

  if (emitTuning) {
    collector.addNoteExpression(usedChannel, noteNumber,
                                NoteExpressionType::Tuning, totalPitchBend,
                                safeOffset, noteID);
  }
  if (passExpr) {
    if (pressure > 0.001f) {
      collector.addNoteExpression(usedChannel, noteNumber,
                                  NoteExpressionType::Pressure, pressure,
                                  safeOffset, noteID);
    }
    if (timbre > 0.001f) {
      collector.addNoteExpression(usedChannel, noteNumber,
                                  NoteExpressionType::Brightness, timbre,
                                  safeOffset, noteID);
    }
  }

  collector.addNoteOn(usedChannel, noteNumber, velocity, safeOffset, noteID);

  const int scheduledSamples =
      isFlexGate ? -1 : (safeOffset + std::max(0, duration));
  playingNotes.push_back({usedChannel, noteNumber, noteID, scheduledSamples});
}

void MidiOutNode::flushPlayingNotes(NoteEventCollector &collector,
                                    int numSamples) {
  if (numSamples <= 0) {
    return;
  }
  const bool usePerNoteChannels =
      (channelMode == 1) ||
      (activeTuning != nullptr && !activeTuning->isIdentity());

  for (auto it = playingNotes.begin(); it != playingNotes.end();) {
    if (it->remainingSamples == -1) {
      // No scheduled NoteOff — leave this note alone.
      ++it;
      continue;
    }
    if (it->remainingSamples < numSamples) {
      // It expires in THIS block (at offset clamped to [0, numSamples - 1])
      int offset = std::clamp(it->remainingSamples, 0, numSamples - 1);
      if (usePerNoteChannels) {
        mptAllocator.release(it->noteID);
      }
      collector.addNoteOff(it->channel, it->noteNumber, 0.0f, offset,
                           it->noteID);
      it = playingNotes.erase(it);
    } else {
      it->remainingSamples -= numSamples;
      ++it;
    }
  }
}

void MidiOutNode::flushPendingNoteOns(NoteEventCollector &collector,
                                      int numSamples) {
  if (numSamples <= 0) {
    return;
  }
  const bool usePerNoteChannels =
      (channelMode == 1) ||
      (activeTuning != nullptr && !activeTuning->isIdentity());

  for (auto it = pendingNoteOns.begin(); it != pendingNoteOns.end();) {
    if (it->samplesUntilFire < numSamples) {
      int offset = std::clamp(it->samplesUntilFire, 0, numSamples - 1);
      fireSingleNote(collector, numSamples, it->noteNumber, it->velocity,
                     it->noteID, it->totalPitchBend, it->pressure, it->timbre,
                     it->passExpr, it->emitTuning, usePerNoteChannels, offset,
                     it->noteDuration, /*isFlexGate=*/false);
      it = pendingNoteOns.erase(it);
    } else {
      it->samplesUntilFire -= numSamples;
      ++it;
    }
  }
}

void MidiOutNode::process() {
  clampParameters();

  auto it = inputSequences.find(0);
  if (it != inputSequences.end()) {
    const NoteSequence &newSequence = it->second;
    int numSteps = (int)newSequence.size();

    if (numSteps == 0) {
      sequenceIndex = 0;
    } else if (!previousSequence.empty() &&
               sequenceIndex < (int)previousSequence.size()) {
      auto stepToFind = previousSequence[static_cast<size_t>(sequenceIndex)];
      sequenceIndex = findClosestNoteIndex(stepToFind, previousSequence,
                                           newSequence, sequenceIndex);
    } else {
      if (sequenceIndex >= numSteps) {
        sequenceIndex = 0;
      }
    }

    previousSequence = newSequence;
  }

  // Refresh CC lane registry from the CC input sequence (port 1).
  {
    const juce::SpinLock::ScopedLockType sl(ccLanesLock);
    auto it1 = inputSequences.find(1);
    if (it1 != inputSequences.end() && !it1->second.empty()) {
      // Collect all unique CC# present in the sequence.
      std::vector<int> activeCCs;
      for (const auto &step : it1->second) {
        for (const auto &ev : step) {
          if (const auto *cc = asCC(ev)) {
            bool found = false;
            for (int n : activeCCs) {
              if (n == cc->ccNumber) {
                found = true;
                break;
              }
            }
            if (!found) {
              activeCCs.push_back(cc->ccNumber);
            }
          }
        }
      }
      // Ensure a lane exists for every active CC#.
      for (int ccNum : activeCCs) {
        bool found = false;
        for (const auto &lane : ccLanes) {
          if (lane.ccNumber == ccNum) {
            found = true;
            break;
          }
        }
        if (!found) {
          CCLaneState lane;
          lane.ccNumber = ccNum;
          lane.name = "CC " + juce::String(ccNum);
          ccLanes.push_back(lane);
        }
      }
      // Remove lanes for CC#s no longer in the sequence.
      ccLanes.erase(
          std::remove_if(ccLanes.begin(), ccLanes.end(),
                         [&activeCCs](const CCLaneState &l) {
                           for (int n : activeCCs) {
                             if (n == l.ccNumber) return false;
                           }
                           return true;
                         }),
          ccLanes.end());
      // Clamp ccIndex.
      int ccLen = (int)it1->second.size();
      if (ccLen > 0 && ccIndex >= ccLen) {
        ccIndex = 0;
      }
    } else {
      ccLanes.clear();
      ccIndex = 0;
    }
  }
}

void MidiOutNode::flushCCSlew(NoteEventCollector &collector, int numSamples) {
  if (numSamples <= 0) {
    return;
  }
  const juce::SpinLock::ScopedLockType sl(ccLanesLock);
  // Per-block slew: advance a centered linear ramp toward targetValue.
  // setTarget() initialises elapsed = slewTotal/2, so the value jumps to the
  // midpoint immediately on the beat and completes the second half linearly
  // slewTotal/2 samples later.  slewAmount=1 → full division to settle.
  for (auto &lane : ccLanes) {
    if (lane.slewTotalSamples < 1.0f) {
      // Instant or already complete: hold at target.
      lane.currentValue = lane.targetValue;
    } else {
      float elapsed = lane.slewElapsedSamples;
      float total = lane.slewTotalSamples;
      if (elapsed < total) {
        float frac = elapsed / total;
        lane.currentValue =
            lane.slewFromValue +
            (lane.targetValue - lane.slewFromValue) * frac;
        lane.slewElapsedSamples += (float)numSamples;
      } else {
        lane.currentValue = lane.targetValue;
        lane.slewTotalSamples = 0.0f;  // mark complete
      }
    }

    int quantised = juce::roundToInt(
        std::clamp(lane.currentValue, 0.0f, 1.0f) * 127.0f);
    if (quantised != lane.lastEmitted127) {
      lane.lastEmitted127 = quantised;
      collector.addCC(outputChannel, lane.ccNumber, quantised, numSamples - 1);
    }
  }
}

void MidiOutNode::generateOutput(NoteEventCollector &collector, int numSamples,
                                 std::atomic<int32_t> &noteIDCounter) {
  if (numSamples <= 0) {
    return;
  }
  // Ensure macro-modulated syncMode/patternMode/channelMode are up to date
  // even when stopped or before a tick fires.
  clampParameters();

  auto it0 = inputSequences.find(0);
  bool holdingNotes = (it0 != inputSequences.end() && !it0->second.empty());
  bool isPlaying = clockManager.isHostPlaying();
  double currentPpq = clockManager.getCumulativePpq();

  // --- Compute current division ---
  int divIdx = std::clamp(
      resolveMacroInt(macroClockDivisionIndex, clockDivisionIndex, 0, NUM_DIVISIONS - 1),
      0, NUM_DIVISIONS - 1);
  double division = DIVISIONS[divIdx];
  if (triplet) {
    division *= (2.0 / 3.0);
  }
  {
    float scale = juce::jlimit(0.5f, 2.0f,
        resolveMacroFloat(macroTempoScale, tempoScale, 0.5f, 2.0f));
    division /= static_cast<double>(scale);
  }

  // CC ticks independently of notes in transport-driven modes.
  // Gestural and Forgiving are key-gated: CC only runs while notes are held.
  // Synchronized and Deterministic are transport-gated: CC runs whenever the
  // transport is playing, even with no notes held.
  const bool ccTicksWithTransport =
      (syncMode == SyncMode::Synchronized ||
       syncMode == SyncMode::Deterministic);

  // PPQ tolerance for "landed on a division" tests. Sized to half a block so
  // that loop wraps, locator jumps and transport starts whose PPQ lands within
  // the current block are recognised even when the host quantises slightly off
  // the boundary.
  const double samplesPerPpqVal = clockManager.getSamplesPerPpq();
  const double ppqPerBlock =
      (samplesPerPpqVal > 0.0) ? (double)numSamples / samplesPerPpqVal : 0.0;
  const double onsetTolerance = std::max(0.001, ppqPerBlock * 0.5);
  auto onDivision = [&](double ppq) {
    double phase = std::fmod(ppq, division);
    if (phase < 0.0) phase += division;
    return phase < onsetTolerance || (division - phase) < onsetTolerance;
  };

  // --- Backward PPQ jump (loop wrap, manual locator) ---
  // The standard tick detector compares floor(currentPpq/div) against
  // floor(lastTickPpq/div) and so cannot see ticks until currentPpq grows back
  // past the stale lastTickPpq. Detect any backward motion explicitly and let
  // each mode react.
  const double jumpEpsilon = 1e-6;
  const bool backwardJump =
      (lastTickPpq >= 0.0) && (currentPpq + jumpEpsilon < lastTickPpq);
  if (backwardJump) {
    lastTickPpq = currentPpq;
    lastActualTickPpq = -1.0;
    // Loop wraps frequently land mid-block, so currentPpq sits a little past
    // the boundary and an onDivision() check would miss it. Treat the wrap
    // itself as a boundary crossing and fire if there is anything to consume.
    const bool hasCCInput =
        (inputSequences.count(1) > 0 && !inputSequences.at(1).empty());
    const bool fireOnWrap =
        isPlaying && (holdingNotes || (ccTicksWithTransport && hasCCInput));
    switch (syncMode) {
      case SyncMode::Gestural:
        // Phase stays keydown-relative; transport jumps don't perturb it.
        break;
      case SyncMode::Synchronized:
        anchorPpq = std::floor(currentPpq / division) * division;
        if (fireOnWrap) forceTick = true;
        break;
      case SyncMode::Deterministic:
        // Indices are derived absolutely from currentPpq, so no anchor reset.
        if (fireOnWrap) forceTick = true;
        break;
      case SyncMode::Forgiving:
        forgivingSlipFraction = 0.0;
        anchorPpq = std::floor(currentPpq / division) * division;
        if (fireOnWrap) forceTick = true;
        break;
    }
  }

  // --- Reset/Sync State Tracking ---
  if (wasHoldingNotes && !holdingNotes) {
    if (patternResetOnRelease) {
      sequenceIndex = 0;
      patternIndex = 0;
      visualPatternIndex = 0;
      // Only reset ccIndex for key-gated modes; in transport-driven modes the
      // CC sequence keeps running through note releases.
      if (!ccTicksWithTransport) {
        ccIndex = 0;
      }
    }
    if (rhythmResetOnRelease) {
      rhythmIndex = 0;
      visualRhythmIndex = 0;
    }
    syncArmed = true;
  }

  // Detect onset (start trigger)
  if (!wasHoldingNotes && holdingNotes) {
    if (syncMode == SyncMode::Gestural) {
      anchorPpq = currentPpq;
      forceTick = true;
      syncArmed = false;
    } else if (syncMode == SyncMode::Synchronized ||
               syncMode == SyncMode::Deterministic) {
      // Snap anchor to the nearest past division boundary of the DAW grid.
      // No forceTick: both modes delay playback until the next beat naturally
      // arrives via the floor-based tick detector below.
      anchorPpq = std::floor(currentPpq / division) * division;
      syncArmed = false;
    } else if (syncMode == SyncMode::Forgiving) {
      // Snap anchor to the nearest past boundary
      anchorPpq = std::floor(currentPpq / division) * division;
      double lateness = currentPpq - anchorPpq;

      // Late-only forgiveness window: ~80 ms of human timing tolerance,
      // expressed in absolute time so it doesn't scale with clock division.
      // Clamped to division/2 so it never reaches back past the midpoint
      // toward the previous beat at very fast tempos / short divisions.
      const double bpm = clockManager.getBPM();
      const double graceMs = 80.0;
      const double graceFromMs = (graceMs / 1000.0) * (bpm / 60.0);
      const double graceThreshold = std::min(graceFromMs, division * 0.5);

      if (lateness < graceThreshold) {
        // Close enough to the beat — fire immediately and schedule phase slip
        // convergence so that subsequent ticks arrive progressively earlier
        // until we are back in phase with the grid.
        forgivingSlipFraction = lateness / division;
        forceTick = true;
      } else {
        // Too late (or before the beat) — behave like Synchronized: no
        // immediate fire, wait for the next beat via the tick detector below.
        forgivingSlipFraction = 0.0;
      }
      syncArmed = false;
    }
  }

  // Detect transport start
  if (!wasPlaying && isPlaying) {
    // If transport starts exactly on a grid division, fire immediately.
    // Notes require holdingNotes; CC-independent modes fire regardless.
    bool hasCCInput =
        (inputSequences.count(1) > 0 && !inputSequences.at(1).empty());
    if ((holdingNotes || (ccTicksWithTransport && hasCCInput)) &&
        onDivision(currentPpq)) {
      forceTick = true;
    }
  }

  // --- Tick Detection ---
  bool isTick = false;

  // adjustedDivision is slightly shorter than division while a Forgiving
  // phase-slip is in progress (forgivingSlipFraction > 0). Once the slip
  // converges to zero it equals division and the standard path takes over.
  double adjustedDivision = division;
  if (syncMode == SyncMode::Forgiving && forgivingSlipFraction > 0.0) {
    adjustedDivision = division * (1.0 - forgivingSlipFraction);
  }

  // effectivePpq / currTick are always computed: Deterministic mode uses
  // currTick for its absolute-position index calculation further below.
  double effectivePpq = (syncMode == SyncMode::Deterministic)
                            ? currentPpq
                            : (currentPpq - anchorPpq);
  double prevEffective = (syncMode == SyncMode::Deterministic)
                             ? lastTickPpq
                             : (lastTickPpq - anchorPpq);
  double currTick = std::floor(effectivePpq / adjustedDivision);
  double prevTick = std::floor(prevEffective / adjustedDivision);

  if (forceTick) {
    // forceTick is set on Gestural onset and transport-start-on-division.
    if (syncMode == SyncMode::Gestural || isPlaying) {
      isTick = true;
      forceTick = false;
      if (syncMode == SyncMode::Forgiving && forgivingSlipFraction > 0.0) {
        forgivingSlipFraction *= 0.5;
        if (forgivingSlipFraction < 0.001)
          forgivingSlipFraction = 0.0;
      }
    }
  } else if (syncMode == SyncMode::Forgiving && forgivingSlipFraction > 0.0) {
    // Phase-slip convergence path: measure elapsed time from the previous tick
    // rather than using a floor comparison.  The floor approach causes a
    // spurious immediate re-fire each time adjustedDivision grows (i.e. every
    // tick), because floor(lastTickPpq / newLargerDivision) resets to a lower
    // integer.  Elapsed-time measurement is immune to this: it only asks "has
    // enough time passed since the last tick?"  Each interval is
    // adjustedDivision = division * (1 - slip), converging to division as the
    // slip fraction halves each tick.
    if (isPlaying && lastActualTickPpq >= 0.0 &&
        (currentPpq - lastActualTickPpq) >= adjustedDivision) {
      isTick = true;
      forgivingSlipFraction *= 0.5;
      if (forgivingSlipFraction < 0.001)
        forgivingSlipFraction = 0.0;
    }
  } else {
    // Standard floor-based grid detection for Gestural, Synchronized, and
    // Deterministic (and Forgiving once the slip has fully converged).
    if (currTick > prevTick && (syncMode == SyncMode::Gestural || isPlaying)) {
      isTick = true;
    }
  }

  // Advance CC slew interpolation every block.
  double samplesPerTick = clockManager.getSamplesPerPpq() * division;
  flushCCSlew(collector, numSamples);

  bool prevWasPlaying = wasPlaying;
  wasHoldingNotes = holdingNotes;
  wasPlaying = isPlaying;
  lastTickPpq = currentPpq;

  if (isTick) {
    lastTickPlayedNote = false;
    lastActualTickPpq = currentPpq;
  }

  if (!isPlaying && prevWasPlaying) {
    // Discard any humanize-deferred note-ons — they should not fire after stop.
    pendingNoteOns.clear();
    // Don't carry Forgiving phase-slip across a stop: a fresh restart should
    // start fresh, not resume a partially-converged shortened division.
    forgivingSlipFraction = 0.0;
    // Cap all pending note-offs to within one clock division so notes
    // drain naturally rather than cutting off hard. flushPlayingNotes
    // handles the actual note-offs and channel-allocator cleanup.
    int maxRemaining = (int)samplesPerTick;
    for (auto &note : playingNotes) {
      if (note.remainingSamples == -1 || note.remainingSamples > maxRemaining) {
        note.remainingSamples = maxRemaining;
      }
    }
  }

  // --- CC-only path: transport-driven modes, no notes held ---
  // Runs the full Euclidean rhythm/pattern clock for CC when the transport is
  // playing but nothing is connected to the note input.  Shares rhythmIndex,
  // patternIndex, and ccIndex with the note path so that positions stay aligned
  // when notes eventually come in.
  if (isTick && ccTicksWithTransport && !holdingNotes) {
    auto ccIt1 = inputSequences.find(1);
    if (ccIt1 != inputSequences.end() && !ccIt1->second.empty()) {
      const auto &ccSeqT = ccIt1->second;
      int ccLenT = (int)ccSeqT.size();
      if (ccLenT > 0) {
        clampParameters();
        int aRS = resolveMacroInt(macroRSteps, rSteps, 1, 32);
        int aRB = resolveMacroInt(macroRBeats, rBeats, 1, aRS);
        aRB = std::clamp(aRB, 1, aRS);
        int aRO = resolveMacroOffset(macroROffset, rOffset, aRS);
        aRO = std::clamp(aRO, -(aRS + 1) / 2, (aRS + 1) / 2);
        std::vector<bool> rPat =
            chalkwalk::music::pattern(aRS, aRB, aRO);
        int aPS = resolveMacroInt(macroPSteps, pSteps, 1, 32);
        int aPB = resolveMacroInt(macroPBeats, pBeats, 1, aPS);
        aPB = std::clamp(aPB, 1, aPS);
        int aPO = resolveMacroOffset(macroPOffset, pOffset, aPS);
        aPO = std::clamp(aPO, -(aPS + 1) / 2, (aPS + 1) / 2);
        std::vector<bool> pat =
            chalkwalk::music::pattern(aPS, aPB, aPO);
        if (!rPat.empty() && !pat.empty()) {
          // Helper: apply rest behaviour to all CC lanes
          auto applyRest = [this, samplesPerTick]() {
            const juce::SpinLock::ScopedLockType sl(ccLanesLock);
            for (auto &lane : ccLanes) {
              if (!lane.holdOnRest)
                lane.setTarget(lane.anchorValue, (float)samplesPerTick);
            }
          };
          // Helper: set CC lane targets from a sequence step
          auto applyStep = [this, samplesPerTick](const EventStep &step) {
            const juce::SpinLock::ScopedLockType sl(ccLanesLock);
            for (const auto &ev : step) {
              if (const auto *cc = asCC(ev)) {
                for (auto &lane : ccLanes) {
                  if (lane.ccNumber == cc->ccNumber) {
                    lane.setTarget(cc->value, (float)samplesPerTick);
                    break;
                  }
                }
              }
            }
          };

          if (syncMode == SyncMode::Deterministic) {
            long long absTick = (long long)currTick;
            rhythmIndex = posMod(absTick, (long long)aRS);
            long long cycles = floorDiv(absTick, (long long)aRS);
            int partial = posMod(absTick, (long long)aRS);
            long long nR = (cycles * (long long)aRB) +
                           (long long)countOnes(rPat, partial);
            if (patternMode == PatternMode::Clocked) {
              // See note in note path: nR is already the 0-indexed beat.
              long long k = nR;
              long long pCyc = floorDiv(k, (long long)aPB);
              int pNoteIdx = posMod(k, (long long)aPB);
              long long pos = (pCyc * (long long)aPS) +
                              (long long)findIndexOfNote(pat, pNoteIdx);
              patternIndex = posMod(pos, (long long)aPS);
              ccIndex = posMod(pos, (long long)ccLenT);
            } else {
              patternIndex = posMod(nR, (long long)aPS);
              ccIndex = posMod(nR, (long long)ccLenT);
            }
            bool isBeat = rPat[(size_t)rhythmIndex % rPat.size()];
            visualRhythmIndex.store(rhythmIndex % (int)rPat.size(),
                                    std::memory_order_relaxed);
            if (!isBeat) {
              applyRest();
            } else {
              const auto &ccStep = ccSeqT[(size_t)(ccIndex % ccLenT)];
              ccStep.empty() ? applyRest() : applyStep(ccStep);
            }
          } else {
            // Synchronized (non-Deterministic) CC-only
            bool isBeat = rPat[(size_t)rhythmIndex % rPat.size()];
            visualRhythmIndex.store(rhythmIndex % (int)rPat.size(),
                                    std::memory_order_relaxed);
            rhythmIndex = (rhythmIndex + 1) % (int)rPat.size();
            if (!isBeat) {
              applyRest();
            } else {
              if (patternMode == PatternMode::Clocked) {
                int limit = (int)pat.size();
                while (!pat[(size_t)patternIndex % pat.size()] &&
                       limit-- > 0) {
                  patternIndex = (patternIndex + 1) % aPS;
                  ccIndex = (ccIndex + 1) % ccLenT;
                }
              }
              bool shouldPlay = pat[(size_t)patternIndex % pat.size()];
              const auto &ccStep = ccSeqT[(size_t)(ccIndex % ccLenT)];
              if (shouldPlay) {
                ccStep.empty() ? applyRest() : applyStep(ccStep);
              } else {
                applyRest();
              }
              ccIndex = (ccIndex + 1) % ccLenT;
              patternIndex = (patternIndex + 1) % aPS;
            }
          }
        }
      }
    }
  }

  if (!holdingNotes) {
    // Discard any humanize-deferred note-ons — keys are up.
    pendingNoteOns.clear();
    // Release any indefinitely-held flex-gate notes immediately.
    if (flexGate) {
      for (auto &pn : playingNotes)
        if (pn.remainingSamples == -1)
          pn.remainingSamples = 0;
    }
    flushPlayingNotes(collector, numSamples);
    return;
  }

  // Fire any pending (timing-humanize-delayed) note-ons whose delay has elapsed.
  flushPendingNoteOns(collector, numSamples);

  if (isTick) {
    const auto &sequence = it0->second;
    clampParameters();

    // CC sequence (port 1) — may be absent
    auto ccIt2 = inputSequences.find(1);
    const EventSequence *ccSeqPtr =
        (ccIt2 != inputSequences.end() && !ccIt2->second.empty())
            ? &ccIt2->second
            : nullptr;
    int ccLen = ccSeqPtr ? (int)ccSeqPtr->size() : 0;

    // --- Retrieve Parameters (Macros etc) ---
    int actualRSteps = resolveMacroInt(macroRSteps, rSteps, 1, 32);
    int actualRBeats = resolveMacroInt(macroRBeats, rBeats, 1, actualRSteps);
    actualRBeats = std::clamp(actualRBeats, 1, actualRSteps);
    int halfR = (actualRSteps + 1) / 2;
    int actualROffset = resolveMacroOffset(macroROffset, rOffset, actualRSteps);
    actualROffset = std::clamp(actualROffset, -halfR, halfR);

    std::vector<bool> rhythmPattern = chalkwalk::music::pattern(
        actualRSteps, actualRBeats, actualROffset);

    // --- Pattern Logic ---
    int actualPSteps = resolveMacroInt(macroPSteps, pSteps, 1, 32);
    int actualPBeats = resolveMacroInt(macroPBeats, pBeats, 1, actualPSteps);
    actualPBeats = std::clamp(actualPBeats, 1, actualPSteps);
    int halfP = (actualPSteps + 1) / 2;
    int actualPOffset = resolveMacroOffset(macroPOffset, pOffset, actualPSteps);
    actualPOffset = std::clamp(actualPOffset, -halfP, halfP);

    std::vector<bool> pattern = chalkwalk::music::pattern(
        actualPSteps, actualPBeats, actualPOffset);

    // Only process tick when both Euclidean patterns are non-empty.
    // Never early-return before flushPlayingNotes() at the bottom of generateOutput().
    if (!rhythmPattern.empty() && !pattern.empty()) {
      // --- Mode-Specific Index Calculation ---
      if (syncMode == SyncMode::Deterministic) {
        long long absTick = (long long)currTick;
        rhythmIndex = posMod(absTick, (long long)actualRSteps);

        long long cycles = floorDiv(absTick, (long long)actualRSteps);
        int partialSteps = posMod(absTick, (long long)actualRSteps);
        long long nR = (cycles * (long long)actualRBeats) +
                       (long long)countOnes(rhythmPattern, partialSteps);

        if (patternMode == PatternMode::Clocked) {
          long long k = nR;
          long long pCycles = floorDiv(k, (long long)actualPBeats);
          int pNoteIdx = posMod(k, (long long)actualPBeats);
          long long pos = (pCycles * (long long)actualPSteps) +
                          (long long)findIndexOfNote(pattern, pNoteIdx);

          patternIndex = posMod(pos, (long long)actualPSteps);
          sequenceIndex = posMod(pos, (long long)sequence.size());
          if (ccLen > 0) ccIndex = posMod(pos, (long long)ccLen);
        } else {
          // Gated: Rhythm counts map directly to Indices
          patternIndex = posMod(nR, (long long)actualPSteps);
          sequenceIndex = posMod(nR, (long long)sequence.size());
          if (ccLen > 0) ccIndex = posMod(nR, (long long)ccLen);
        }
      }

      bool isRhythmBeat =
          rhythmPattern[(size_t)rhythmIndex % rhythmPattern.size()];
      visualRhythmIndex.store(rhythmIndex % (int)rhythmPattern.size(),
                              std::memory_order_relaxed);

      if (syncMode != SyncMode::Deterministic) {
        rhythmIndex = ((rhythmIndex + 1) % (int)rhythmPattern.size());
      }

      if (!isRhythmBeat) {
        // CC rest: rhythm didn't fire this tick
        if (ccLen > 0) {
          const juce::SpinLock::ScopedLockType sl(ccLanesLock);
          for (auto &lane : ccLanes) {
            if (!lane.holdOnRest)
              lane.setTarget(lane.anchorValue, (float)samplesPerTick);
          }
        }
        // Flex gate: a rhythm rest breaks any held notes. Give them their
        // gate%-based duration so flushPlayingNotes expires them cleanly.
        if (flexGate) {
          float agp =
              resolveMacroFloat(macroGatePercent, gatePercent, 0.01f, 1.50f);
          double sr =
              clockManager.getSamplesPerPpq() * clockManager.getBPM() / 60.0;
          int minDur = (int)std::ceil(sr * 0.001);
          int relDur = std::max(minDur, (int)(samplesPerTick * agp));
          for (auto &pn : playingNotes)
            if (pn.remainingSamples == -1)
              pn.remainingSamples = relDur;
        }
      } else {
        // --- Note Triggering & Advance ---
        if (syncMode != SyncMode::Deterministic) {
          if (patternMode == PatternMode::Clocked) {
            // Skip over rests instantaneously; CC sequence mirrors the skip
            int limit = (int)pattern.size();
            while (!pattern[(size_t)patternIndex % pattern.size()] &&
                   limit-- > 0) {
              patternIndex = ((patternIndex + 1) % actualPSteps);
              sequenceIndex = ((sequenceIndex + 1) % (int)sequence.size());
              if (ccLen > 0) ccIndex = (ccIndex + 1) % ccLen;
            }
          }
        }

        bool shouldPlay = pattern[(size_t)patternIndex % pattern.size()];

        // --- CC emission (Gated: also fires on !shouldPlay as a rest) ---
        if (ccLen > 0 && ccSeqPtr) {
          const juce::SpinLock::ScopedLockType sl(ccLanesLock);
          const auto &ccStep = (*ccSeqPtr)[(size_t)(ccIndex % ccLen)];
          if (shouldPlay) {
            if (ccStep.empty()) {
              for (auto &lane : ccLanes) {
                if (!lane.holdOnRest)
                  lane.setTarget(lane.anchorValue, (float)samplesPerTick);
              }
            } else {
              for (const auto &ev : ccStep) {
                if (const auto *cc = asCC(ev)) {
                  for (auto &lane : ccLanes) {
                    if (lane.ccNumber == cc->ccNumber) {
                      lane.setTarget(cc->value, (float)samplesPerTick);
                      break;
                    }
                  }
                }
              }
            }
          } else {
            // Pattern rest: CC also rests this step
            for (auto &lane : ccLanes) {
              if (!lane.holdOnRest)
                lane.setTarget(lane.anchorValue, (float)samplesPerTick);
            }
          }
        }

        // Flex gate Step 1: give finite duration to held notes absent from step.
        if (flexGate) {
          float agp =
              resolveMacroFloat(macroGatePercent, gatePercent, 0.01f, 1.50f);
          double sr =
              clockManager.getSamplesPerPpq() * clockManager.getBPM() / 60.0;
          int minDur = (int)std::ceil(sr * 0.001);
          int relDur = std::max(minDur, (int)(samplesPerTick * agp));

          std::vector<int> stepPitches;
          if (shouldPlay) {
            const auto &flexStep =
                sequence[(size_t)sequenceIndex % sequence.size()];
            for (const auto &ev : flexStep)
              if (const auto *n = asNote(ev))
                stepPitches.push_back(n->noteNumber);
          }

          for (auto &pn : playingNotes) {
            if (pn.remainingSamples != -1) continue;
            bool present = false;
            for (int p : stepPitches)
              if (p == pn.noteNumber) { present = true; break; }
            if (!present)
              pn.remainingSamples = relDur;
          }
        }

        if (shouldPlay) {
          const auto &step =
              sequence[(size_t)sequenceIndex % (size_t)sequence.size()];
          visualPatternIndex.store(patternIndex % (int)pattern.size(),
                                   std::memory_order_relaxed);

          if (!step.empty()) {
            lastTickPlayedNote = true;
          }

          const bool usePerNoteChannels =
              (channelMode == 1) ||
              (activeTuning != nullptr && !activeTuning->isIdentity());

          for (const auto &ev : step) {
            const auto *noteTrigger = asNote(ev);
            if (!noteTrigger) continue;

            // --- Fetch MPE axes ---
            float currentX = 0.0f;
            float currentY = 0.0f;
            float currentZ = 0.0f;

            if (noteTrigger->sourceNoteNumber != -1) {
              currentX = noteExpressionManager.getMpeX(
                  noteTrigger->sourceChannel, noteTrigger->sourceNoteNumber,
                  noteTrigger->sourceNoteID);
              currentY = noteExpressionManager.getMpeY(
                  noteTrigger->sourceChannel, noteTrigger->sourceNoteNumber,
                  noteTrigger->sourceNoteID);
              currentZ = noteExpressionManager.getMpeZ(
                  noteTrigger->sourceChannel, noteTrigger->sourceNoteNumber,
                  noteTrigger->sourceNoteID);
            }

            // Evaluate MPE condition at playback time.
            // Normalize X from [-1, +1] pitch bend into MpeCondition's [0, 1] range.
            if (!noteTrigger->mpeCondition.isPassThrough() &&
                noteTrigger->sourceNoteNumber != -1) {
              const float cxNorm =
                  std::clamp((currentX + 1.0f) * 0.5f, 0.0f, 1.0f);
              if (!noteTrigger->mpeCondition.passes(cxNorm, currentY, currentZ)) {
                continue;  // condition not met — note becomes a rest this tick
              }
            }

            // --- MPE matrix deltas ---
            float velDelta =
                resolveMacroFloat(macroMpeVelX, mpeVelocity.x, -1.0f, 1.0f) * currentX +
                resolveMacroFloat(macroMpeVelY, mpeVelocity.y, -1.0f, 1.0f) * currentY +
                resolveMacroFloat(macroMpeVelZ, mpeVelocity.z, -1.0f, 1.0f) * currentZ;
            float ratchetDelta =
                resolveMacroFloat(macroMpeRatX, mpeRatchet.x, -1.0f, 1.0f) * currentX +
                resolveMacroFloat(macroMpeRatY, mpeRatchet.y, -1.0f, 1.0f) * currentY +
                resolveMacroFloat(macroMpeRatZ, mpeRatchet.z, -1.0f, 1.0f) * currentZ;
            float gateDelta =
                resolveMacroFloat(macroMpeGateX, mpeGate.x, -1.0f, 1.0f) * currentX +
                resolveMacroFloat(macroMpeGateY, mpeGate.y, -1.0f, 1.0f) * currentY +
                resolveMacroFloat(macroMpeGateZ, mpeGate.z, -1.0f, 1.0f) * currentZ;
            float octaveDelta =
                resolveMacroFloat(macroMpeOctX, mpeOctave.x, -1.0f, 1.0f) * currentX +
                resolveMacroFloat(macroMpeOctY, mpeOctave.y, -1.0f, 1.0f) * currentY +
                resolveMacroFloat(macroMpeOctZ, mpeOctave.z, -1.0f, 1.0f) * currentZ;

            int finalNoteNumber = std::clamp(
                noteTrigger->noteNumber +
                    (int)std::round(std::clamp(octaveDelta, -1.0f, 1.0f) * 3.0f) * 12,
                0, 127);
            int ratchetCount =
                1 + (int)std::floor(std::clamp(ratchetDelta, 0.0f, 1.0f) * 3.0f);

            // --- Humanize Calculation ---
            float actualHumTiming =
                resolveMacroFloat(macroHumTiming, humTiming, 0.0f, 1.0f);
            float actualHumVelocity =
                resolveMacroFloat(macroHumVelocity, humVelocity, 0.0f, 1.0f);
            float actualHumGate =
                resolveMacroFloat(macroHumGate, humGate, 0.0f, 1.0f);

            float vIntermediate =
                std::clamp(noteTrigger->velocity + velDelta, 0.0f, 1.0f);
            float finalVelocity = std::clamp(
                vIntermediate + actualHumVelocity * (rng.nextFloat() - 0.5f),
                0.0f, 1.0f);

            // Flex-gate notes are always immediate (no timing jitter).
            double jitterPpq =
                rng.nextDouble() * actualHumTiming * 0.5 * division;
            int tJitter =
                flexGate ? 0 : (int)(jitterPpq * clockManager.getSamplesPerPpq());

            double divSamples = division * clockManager.getSamplesPerPpq();
            float actualGatePercent =
                resolveMacroFloat(macroGatePercent, gatePercent, 0.01f, 1.50f);
            float humJitter = actualHumGate * (rng.nextFloat() - 0.5f) * 1.5f;
            float finalGateFactor =
                std::clamp(actualGatePercent + humJitter + gateDelta, 0.01f, 1.50f);
            double sampleRate =
                clockManager.getSamplesPerPpq() * clockManager.getBPM() / 60.0;
            int minDuration = (int)std::ceil(sampleRate * 0.001);
            int duration =
                std::max(minDuration, (int)(divSamples * finalGateFactor));
            int subDuration = std::max(minDuration, duration / ratchetCount);

            if (flexGate) {
              bool extended = false;
              for (auto &pn : playingNotes) {
                if (pn.noteNumber == finalNoteNumber &&
                    pn.remainingSamples == -1) {
                  extended = true;
                  break;
                }
              }
              if (extended) continue;
            }

            // In fixed mode, cancel any stale pending note for the same pitch.
            if (!usePerNoteChannels) {
              pendingNoteOns.erase(
                  std::remove_if(pendingNoteOns.begin(), pendingNoteOns.end(),
                                 [noteNum = finalNoteNumber,
                                  ch = outputChannel](const PendingNoteOn &p) {
                                   return p.noteNumber == noteNum &&
                                          p.channel == ch;
                                 }),
                  pendingNoteOns.end());
            }

            // ── Combined pitch bend: microtone offset + live input pitch bend ──
            float tuningOffsetSemitones = 0.0f;
            if (activeTuning != nullptr && !activeTuning->isIdentity()) {
              tuningOffsetSemitones =
                  activeTuning->centsDeviation[(size_t)finalNoteNumber] /
                  100.0f;
            }
            float inputBendSemitones =
                passExpressions ? (currentX * 48.0f) : 0.0f;
            float totalPitchBend = tuningOffsetSemitones + inputBendSemitones;
            bool emitTuning =
                (totalPitchBend != 0.0f || usePerNoteChannels);

            // Ratchet emission loop: fire in-block notes via fireSingleNote
            // and defer out-of-block notes WITHOUT allocating channels early.
            for (int ri = 0; ri < ratchetCount; ++ri) {
              int subSamplePos = tJitter + ri * subDuration;
              int32_t subNoteID = noteIDCounter.fetch_add(1);

              if (subSamplePos >= numSamples) {
                pendingNoteOns.push_back(
                    {outputChannel, finalNoteNumber, finalVelocity, subNoteID,
                     totalPitchBend, currentZ, currentY,
                     passExpressions && ri == 0, emitTuning, subSamplePos,
                     subDuration});
                continue;
              }

              fireSingleNote(collector, numSamples, finalNoteNumber,
                             finalVelocity, subNoteID, totalPitchBend, currentZ,
                             currentY, passExpressions && ri == 0, emitTuning,
                             usePerNoteChannels, subSamplePos, subDuration,
                             flexGate);
            }
          }
        }

        if (syncMode != SyncMode::Deterministic) {
          // Advance to prepare for next rhythm beat
          patternIndex = ((patternIndex + 1) % actualPSteps);
          sequenceIndex = ((sequenceIndex + 1) % (int)sequence.size());
          if (ccLen > 0) ccIndex = (ccIndex + 1) % ccLen;
        }
      }
    }
  }

  // Advance per-note scheduled NoteOffs every block, after tick/NoteOn
  // processing.  Running this last ensures that when a tick fires for the same
  // pitch that is currently playing, the kill loop in the tick block has already
  // removed the old note and emitted NoteOff at finalSamplePos — so
  // flushPlayingNotes never sees it and cannot produce a stale NoteOff at a
  // later offset.  That stale late NoteOff would otherwise arrive AFTER the
  // new NoteOn for the same pitch, and hosts that match NoteOff by key rather
  // than note_id would kill the newly-started note early.
  flushPlayingNotes(collector, numSamples);
}

juce::String MidiOutNode::getCycleLengthInfo() const {
  // Get input sequence length
  auto it = inputSequences.find(0);
  if (it == inputSequences.end() || it->second.empty()) {
    return "No input";
  }

  int L = (int)it->second.size();

  // Resolve actual pattern params (accounting for macros)
  int actualPSteps = resolveMacroInt(macroPSteps, pSteps, 1, 32);
  int actualPBeats = resolveMacroInt(macroPBeats, pBeats, 1, actualPSteps);
  actualPBeats = std::clamp(actualPBeats, 1, actualPSteps);

  // Resolve actual rhythm params
  int actualRSteps = resolveMacroInt(macroRSteps, rSteps, 1, 32);

  // Pattern cycle: number of played notes before the melodic sequence repeats
  // Formula: K * L / GCD(L, N) where K=beats, N=steps, L=input length
  auto gcd = [](int a, int b) -> int {
    while (b != 0) {
      int t = b;
      b = a % b;
      a = t;
    }
    return a;
  };
  auto lcm = [&gcd](int a, int b) -> int { return a / gcd(a, b) * b; };

  int patternCycle = actualPBeats * L / gcd(L, actualPSteps);

  // Total cycle in clock ticks: LCM(pattern_cycle, rSteps)
  int totalTicks = lcm(patternCycle, actualRSteps);

  // Convert to quarter beats using clock division
  int divIdx = std::clamp(clockDivisionIndex, 0, NUM_DIVISIONS - 1);
  double divisionPpq = DIVISIONS[divIdx];
  if (triplet) {
    divisionPpq *= (2.0 / 3.0);
  }

  double quarterBeats = totalTicks * divisionPpq;
  double bars = quarterBeats / 4.0;

  // Format output
  juce::String info;
  info << totalTicks << " ticks = ";

  // Show quarter beats as fraction if not whole
  if (std::abs(quarterBeats - std::round(quarterBeats)) < 0.001) {
    info << (int)quarterBeats;
  } else {
    info << juce::String(quarterBeats, 1);
  }
  info << " beats";

  // Show bars
  if (std::abs(bars - std::round(bars)) < 0.001) {
    info << " (" << (int)bars << " bar" << ((int)bars != 1 ? "s" : "") << ")";
  } else {
    info << " (" << juce::String(bars, 2) << " bars)";
  }

  return info;
}

void MidiOutNode::saveNodeState(juce::XmlElement *xml) {
  if (xml != nullptr) {
    xml->setAttribute("pSteps", pSteps);
    xml->setAttribute("pBeats", pBeats);
    xml->setAttribute("pOffset", pOffset);
    xml->setAttribute("rSteps", rSteps);
    xml->setAttribute("rBeats", rBeats);
    xml->setAttribute("rOffset", rOffset);

    xml->setAttribute("syncMode", ui_syncMode);
    xml->setAttribute("patternMode", ui_patternMode);
    xml->setAttribute("patternResetOnRelease", patternResetOnRelease ? 1 : 0);
    xml->setAttribute("rhythmResetOnRelease", rhythmResetOnRelease ? 1 : 0);
    xml->setAttribute("clockDivisionIndex", clockDivisionIndex);
    xml->setAttribute("triplet", triplet ? 1 : 0);
    xml->setAttribute("outputChannel", outputChannel);

    xml->setAttribute("mpeVelX", mpeVelocity.x);
    xml->setAttribute("mpeVelY", mpeVelocity.y);
    xml->setAttribute("mpeVelZ", mpeVelocity.z);
    xml->setAttribute("mpeRatX", mpeRatchet.x);
    xml->setAttribute("mpeRatY", mpeRatchet.y);
    xml->setAttribute("mpeRatZ", mpeRatchet.z);
    xml->setAttribute("mpeGateX", mpeGate.x);
    xml->setAttribute("mpeGateY", mpeGate.y);
    xml->setAttribute("mpeGateZ", mpeGate.z);
    xml->setAttribute("mpeOctX", mpeOctave.x);
    xml->setAttribute("mpeOctY", mpeOctave.y);
    xml->setAttribute("mpeOctZ", mpeOctave.z);
    xml->setAttribute("passExpressions", passExpressions ? 1 : 0);
    xml->setAttribute("channelMode", ui_channelMode);

    xml->setAttribute("humTiming", humTiming);
    xml->setAttribute("humVelocity", humVelocity);
    xml->setAttribute("humGate", humGate);
    xml->setAttribute("gatePercent", gatePercent);
    xml->setAttribute("flexGate", flexGate ? 1 : 0);
    xml->setAttribute("tempoScale", tempoScale);
    {
      const juce::SpinLock::ScopedLockType sl(ccLanesLock);
      if (!ccLanes.empty()) {
        auto *lanesXml = xml->createNewChildElement("CCLanes");
        for (const auto &lane : ccLanes) {
          auto *laneXml = lanesXml->createNewChildElement("CCLane");
          laneXml->setAttribute("cc", lane.ccNumber);
          laneXml->setAttribute("anchor", lane.anchorValue);
          laneXml->setAttribute("hold", lane.holdOnRest ? 1 : 0);
          laneXml->setAttribute("slew", lane.slewAmount);
          laneXml->setAttribute("name", lane.name);
        }
      }
    }
    saveMacroBindings(xml);
  }
}

void MidiOutNode::loadNodeState(juce::XmlElement *xml) {
  if (xml != nullptr) {
    pSteps = xml->getIntAttribute("pSteps", 16);
    pBeats = xml->getIntAttribute("pBeats", 4);
    pOffset = xml->getIntAttribute("pOffset", 0);
    rSteps = xml->getIntAttribute("rSteps", 16);
    rBeats = xml->getIntAttribute("rBeats", 16);
    rOffset = xml->getIntAttribute("rOffset", 0);

    // Load new syncMode, fallback to deprecated transportSyncMode
    if (xml->hasAttribute("syncMode")) {
      syncMode = (SyncMode)xml->getIntAttribute("syncMode", 1);
    } else {
      int oldMode = xml->getIntAttribute("transportSyncMode", 0);
      syncMode = (oldMode == 0) ? SyncMode::Synchronized : SyncMode::Gestural;
    }

    patternMode = (PatternMode)xml->getIntAttribute("patternMode",
                                                    (int)PatternMode::Gated);

    patternResetOnRelease =
        xml->getIntAttribute("patternResetOnRelease", 1) != 0;
    rhythmResetOnRelease = xml->getIntAttribute("rhythmResetOnRelease", 1) != 0;
    clockDivisionIndex = xml->getIntAttribute("clockDivisionIndex", 5);
    triplet = xml->getIntAttribute("triplet", 0) != 0;
    outputChannel = std::clamp(xml->getIntAttribute("outputChannel", 0), 0, 15);

    mpeVelocity.x = (float)xml->getDoubleAttribute("mpeVelX", 0.0);
    mpeVelocity.y = (float)xml->getDoubleAttribute("mpeVelY", 0.0);
    mpeVelocity.z = (float)xml->getDoubleAttribute("mpeVelZ", 0.0);
    mpeRatchet.x = (float)xml->getDoubleAttribute("mpeRatX", 0.0);
    mpeRatchet.y = (float)xml->getDoubleAttribute("mpeRatY", 0.0);
    mpeRatchet.z = (float)xml->getDoubleAttribute("mpeRatZ", 0.0);
    mpeGate.x = (float)xml->getDoubleAttribute("mpeGateX", 0.0);
    mpeGate.y = (float)xml->getDoubleAttribute("mpeGateY", 0.0);
    mpeGate.z = (float)xml->getDoubleAttribute("mpeGateZ", 0.0);
    mpeOctave.x = (float)xml->getDoubleAttribute("mpeOctX", 0.0);
    mpeOctave.y = (float)xml->getDoubleAttribute("mpeOctY", 0.0);
    mpeOctave.z = (float)xml->getDoubleAttribute("mpeOctZ", 0.0);
    // Legacy v1 migration: pressureToVelocity → mpeVelocity.z, timbreToVelocity → mpeVelocity.y
    pressureToVelocity = (float)xml->getDoubleAttribute("pressureToVelocity", 0.0);
    timbreToVelocity = (float)xml->getDoubleAttribute("timbreToVelocity", 0.0);
    if (pressureToVelocity != 0.0f && mpeVelocity.z == 0.0f)
      mpeVelocity.z = pressureToVelocity;
    if (timbreToVelocity != 0.0f && mpeVelocity.y == 0.0f)
      mpeVelocity.y = timbreToVelocity;
    passExpressions = xml->getIntAttribute("passExpressions", 0) != 0;
    ui_channelMode = xml->getIntAttribute("channelMode", 0);
    humTiming = static_cast<float>(xml->getDoubleAttribute("humTiming", 0.0));
    humVelocity =
        static_cast<float>(xml->getDoubleAttribute("humVelocity", 0.0));
    humGate = static_cast<float>(xml->getDoubleAttribute("humGate", 0.0));
    gatePercent =
        static_cast<float>(xml->getDoubleAttribute("gatePercent", 1.0));
    ui_flexGate = xml->getIntAttribute("flexGate", 0);
    flexGate = (ui_flexGate != 0);
    tempoScale = static_cast<float>(xml->getDoubleAttribute("tempoScale", 1.0));

    // Legacy single-macro migration
    struct LegacyMapping {
      const char *attr;
      MacroParam &param;
    };
    LegacyMapping legacy[] = {
        {"macroPSteps", macroPSteps},
        {"macroPBeats", macroPBeats},
        {"macroPOffset", macroPOffset},
        {"macroRSteps", macroRSteps},
        {"macroRBeats", macroRBeats},
        {"macroROffset", macroROffset},
        {"macroHumTiming", macroHumTiming},
        {"macroHumVelocity", macroHumVelocity},
        {"macroHumGate", macroHumGate}};
    for (auto &l : legacy) {
      if (xml->hasAttribute(l.attr)) {
        int m = xml->getIntAttribute(l.attr, -1);
        if (m != -1)
          l.param.bindings.push_back({m, 1.0f});
      }
    }
    loadMacroBindings(xml);

    // Restore CC lane settings (anchor, holdOnRest, slew, display name).
    if (auto *lanesXml = xml->getChildByName("CCLanes")) {
      const juce::SpinLock::ScopedLockType sl(ccLanesLock);
      ccLanes.clear();
      for (auto *laneXml : lanesXml->getChildIterator()) {
        CCLaneState lane;
        lane.ccNumber = std::clamp(laneXml->getIntAttribute("cc", 0), 0, 127);
        lane.anchorValue = std::clamp(
            static_cast<float>(laneXml->getDoubleAttribute("anchor", 0.0)),
            0.0f, 1.0f);
        lane.holdOnRest = laneXml->getIntAttribute("hold", 1) != 0;
        lane.slewAmount = std::clamp(
            static_cast<float>(laneXml->getDoubleAttribute("slew", 0.0)), 0.0f,
            1.0f);
        lane.name = laneXml->getStringAttribute("name",
                                                "CC " + juce::String(lane.ccNumber));
        ccLanes.push_back(lane);
      }
    }

    // Sync UI proxies
    ui_syncMode = static_cast<int>(syncMode);
    ui_patternMode = static_cast<int>(patternMode);
    ui_patternResetOnRelease = patternResetOnRelease ? 1 : 0;
    ui_rhythmResetOnRelease = rhythmResetOnRelease ? 1 : 0;
    ui_triplet = triplet ? 1 : 0;
    ui_passExpressions = passExpressions ? 1 : 0;
  }
}

std::vector<bool> MidiOutNode::getPattern() const {
  int actualPSteps = resolveMacroInt(macroPSteps, pSteps, 1, 32);
  int actualPBeats = resolveMacroInt(macroPBeats, pBeats, 1, actualPSteps);
  int actualPOffset = resolveMacroOffset(macroPOffset, pOffset, actualPSteps);

  return chalkwalk::music::pattern(
      std::max(1, actualPSteps), std::clamp(actualPBeats, 1, actualPSteps),
      actualPOffset);
}

std::vector<bool> MidiOutNode::getRhythm() const {
  int actualRSteps = resolveMacroInt(macroRSteps, rSteps, 1, 32);
  int actualRBeats = resolveMacroInt(macroRBeats, rBeats, 1, actualRSteps);
  int actualROffset = resolveMacroOffset(macroROffset, rOffset, actualRSteps);

  return chalkwalk::music::pattern(
      std::max(1, actualRSteps), std::clamp(actualRBeats, 1, actualRSteps),
      actualROffset);
}
