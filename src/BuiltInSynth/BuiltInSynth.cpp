#include "BuiltInSynth.h"

#include <chalkwalk/dsp/Denormal.h>
#include <chalkwalk/dsp/OnePole.h>
#include <chalkwalk/dsp/PolyBlep.h>
#include <chalkwalk/dsp/SoftCeiling.h>
#include <chalkwalk/dsp/Svf.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace {

constexpr std::array<SynthPreset, BuiltInSynth::kNumPresets> kFactoryPresets = {{
    // name,           abbr,  waveform,                sub,   cutoff,  Q,    A,     D,     S,     R,     dSend, dFb,   dDiv,  gain
    {"Warm Saw",       "SAW", SynthWaveform::Saw,      0.25f, 1800.0f, 1.2f, 0.008f, 0.25f, 0.65f, 0.25f, 0.20f, 0.35f, 0.75f, 0.28f},
    {"Pluck",          "PLK", SynthWaveform::Saw,      0.15f, 3200.0f, 1.8f, 0.002f, 0.14f, 0.05f, 0.12f, 0.28f, 0.40f, 0.75f, 0.32f},
    {"Square Lead",    "SQR", SynthWaveform::Square,   0.30f, 2400.0f, 1.5f, 0.005f, 0.18f, 0.75f, 0.18f, 0.22f, 0.32f, 0.50f, 0.26f},
    {"Soft Bell",      "BEL", SynthWaveform::Triangle, 0.05f, 5200.0f, 0.9f, 0.003f, 0.45f, 0.12f, 0.55f, 0.35f, 0.45f, 0.75f, 0.36f},
    {"Deep Sub",       "SUB", SynthWaveform::Triangle, 0.65f,  550.0f, 1.1f, 0.010f, 0.20f, 0.85f, 0.22f, 0.00f, 0.00f, 0.50f, 0.34f},
    {"Acid Squelch",   "ACD", SynthWaveform::Saw,      0.20f,  900.0f, 4.8f, 0.002f, 0.16f, 0.18f, 0.10f, 0.24f, 0.38f, 0.25f, 0.26f},
    {"Lush Pad",       "PAD", SynthWaveform::Saw,      0.35f, 1200.0f, 1.0f, 0.280f, 0.50f, 0.80f, 0.85f, 0.38f, 0.42f, 1.00f, 0.24f},
    {"Hollow Keys",    "KEY", SynthWaveform::Square,   0.10f, 1500.0f, 1.3f, 0.004f, 0.30f, 0.35f, 0.30f, 0.25f, 0.35f, 0.75f, 0.28f},
    {"Noise Perc",     "PRC", SynthWaveform::Noise,    0.15f, 2800.0f, 2.5f, 0.001f, 0.09f, 0.00f, 0.08f, 0.20f, 0.30f, 0.50f, 0.34f},
    {"Mute",           "---", SynthWaveform::Triangle, 0.00f, 1000.0f, 0.7f, 0.005f, 0.10f, 0.00f, 0.05f, 0.00f, 0.00f, 0.50f, 0.00f},
}};

inline float readDelayLinear(const std::vector<float> &line, int writePos,
                             float delaySamples) noexcept {
  const int size = static_cast<int>(line.size());
  if (size <= 2) {
    return 0.0f;
  }
  const float maxDelay = static_cast<float>(size - 2);
  const float d = std::clamp(delaySamples, 1.0f, maxDelay);
  float readPos = static_cast<float>(writePos) - d;
  while (readPos < 0.0f) {
    readPos += static_cast<float>(size);
  }
  const int i0 = static_cast<int>(readPos) % size;
  const int i1 = (i0 + 1) % size;
  const float frac = readPos - std::floor(readPos);
  return line[static_cast<size_t>(i0)] +
         frac * (line[static_cast<size_t>(i1)] - line[static_cast<size_t>(i0)]);
}

class BuiltInSynthVoice : public juce::MPESynthesiserVoice {
 public:
  BuiltInSynthVoice(BuiltInSynth &ownerSynth,
                    std::atomic<float> &feedbackRef,
                    std::atomic<float> &divPpqRef,
                    uint32_t seed)
      : owner(ownerSynth),
        delayFbRef(feedbackRef),
        delayDivRef(divPpqRef),
        rngState(seed != 0u ? seed : 0x9E3779B9u) {}

  void noteStarted() override {
    if (currentSampleRate <= 0.0) {
      currentSampleRate = 48000.0;
    }

    const SynthPreset &preset =
        owner.getActivePresetForChannel(currentlyPlayingNote.midiChannel);
    activePreset = preset;

    delayFbRef.store(preset.delayFeedback, std::memory_order_relaxed);
    delayDivRef.store(preset.delayDivPpq, std::memory_order_relaxed);

    juce::ADSR::Parameters envParams;
    envParams.attack = preset.attackSec;
    envParams.decay = preset.decaySec;
    envParams.sustain = preset.sustain;
    envParams.release = preset.releaseSec;
    adsr.setSampleRate(currentSampleRate);
    adsr.setParameters(envParams);
    adsr.reset();
    adsr.noteOn();

    phase = 0.0;
    subPhase = 0.0;
    targetFreqHz = std::max(8.0, currentlyPlayingNote.getFrequencyInHertz());
    currentFreqHz = targetFreqHz;
    targetTimbre = currentlyPlayingNote.timbre.asUnsignedFloat();
    targetPressure = currentlyPlayingNote.pressure.asUnsignedFloat();
    timbreSmoother.set(30.0, currentSampleRate);
    pressureSmoother.set(30.0, currentSampleRate);
    timbreSmoother.z = targetTimbre;
    pressureSmoother.z = targetPressure;
    svf.reset();
    svf.set(static_cast<double>(preset.cutoffHz),
            static_cast<double>(preset.resonance), currentSampleRate);
    velocityGain = currentlyPlayingNote.noteOnVelocity.asUnsignedFloat();
  }

  void noteStopped(bool allowTailOff) override {
    if (allowTailOff) {
      adsr.noteOff();
    } else {
      adsr.reset();
      clearCurrentNote();
    }
  }

  void notePressureChanged() override {
    targetPressure = currentlyPlayingNote.pressure.asUnsignedFloat();
  }

  void notePitchbendChanged() override {
    targetFreqHz = std::max(8.0, currentlyPlayingNote.getFrequencyInHertz());
  }

  void noteTimbreChanged() override {
    targetTimbre = currentlyPlayingNote.timbre.asUnsignedFloat();
  }

  void noteKeyStateChanged() override {}

  void renderNextBlock(juce::AudioBuffer<float> &outputBuffer, int startSample,
                       int numSamples) override {
    if (!adsr.isActive() || currentSampleRate <= 0.0 || numSamples <= 0) {
      return;
    }

    // Re-read the slot's preset if muted on the fly.
    const SynthPreset &slotPreset =
        owner.getActivePresetForChannel(currentlyPlayingNote.midiChannel);
    const float presetGain =
        (slotPreset.gain <= 0.0f) ? 0.0f : activePreset.gain;
    const float invSr = 1.0f / static_cast<float>(currentSampleRate);
    const double sr = currentSampleRate;
    const int numChannels = outputBuffer.getNumChannels();
    float *sendBuf = owner.getDelaySendBuffer();
    const int sendBufSize = owner.getDelaySendBufferSize();

    for (int i = 0; i < numSamples; ++i) {
      if (!adsr.isActive()) {
        clearCurrentNote();
        break;
      }

      // Light pitch glide to avoid zipper clicks on pitch-bend messages.
      currentFreqHz += 0.08 * (targetFreqHz - currentFreqHz);
      const double dt = currentFreqHz * static_cast<double>(invSr);

      const float zSmooth = pressureSmoother.lowPass(targetPressure);
      const float ySmooth = timbreSmoother.lowPass(targetTimbre);

      // Main oscillator (band-limited via chalkwalk::dsp::polyBlep)
      float osc = 0.0f;
      switch (activePreset.waveform) {
        case SynthWaveform::Saw: {
          osc = chalkwalk::dsp::polyBlepSaw(phase, dt);
          // Timbre (Y) subtly mixes in an octave-up saw harmonic for brightness.
          if (ySmooth > 0.01f) {
            double p2 = phase * 2.0;
            if (p2 >= 1.0) {
              p2 -= 1.0;
            }
            osc = osc * (1.0f - 0.30f * ySmooth) +
                  chalkwalk::dsp::polyBlepSaw(p2, dt * 2.0) * (0.30f * ySmooth);
          }
          break;
        }
        case SynthWaveform::Square: {
          // Timbre (Y) narrows pulse width from 0.5 down toward 0.15.
          const double pw = 0.5 - 0.32 * static_cast<double>(ySmooth);
          osc = chalkwalk::dsp::polyBlepPulse(phase, dt, pw);
          break;
        }
        case SynthWaveform::Triangle: {
          osc = static_cast<float>(4.0 * std::abs(phase - 0.5) - 1.0);
          if (ySmooth > 0.01f) {
            osc = osc * (1.0f - 0.35f * ySmooth) +
                  chalkwalk::dsp::polyBlepSaw(phase, dt) * (0.35f * ySmooth);
          }
          break;
        }
        case SynthWaveform::Noise: {
          osc = nextNoise();
          break;
        }
      }

      // -1 octave sub-oscillator
      const float sub = chalkwalk::dsp::polyBlepPulse(subPhase, dt * 0.5, 0.5);
      float sample = osc * (1.0f - 0.4f * activePreset.subMix) +
                     sub * (0.55f * activePreset.subMix);

      // Advance oscillator phases
      phase += dt;
      if (phase >= 1.0) {
        phase -= 1.0;
      }
      subPhase += dt * 0.5;
      if (subPhase >= 1.0) {
        subPhase -= 1.0;
      }

      // Update Svf every 8 samples to keep CPU low while staying smooth.
      if ((i & 7) == 0) {
        const float octBoost = 3.0f * zSmooth + 1.5f * ySmooth;
        const double cutoff =
            static_cast<double>(activePreset.cutoffHz) *
            std::pow(2.0, static_cast<double>(octBoost));
        svf.set(cutoff, static_cast<double>(activePreset.resonance), sr);
      }

      const float env = adsr.getNextSample();
      sample = svf.process(sample, chalkwalk::dsp::Svf::LowPass) * env *
               velocityGain * presetGain;
      sample = chalkwalk::dsp::flush(sample);

      const int outIdx = startSample + i;
      for (int ch = 0; ch < numChannels; ++ch) {
        outputBuffer.addSample(ch, outIdx, sample);
      }
      if (sendBuf != nullptr && outIdx >= 0 && outIdx < sendBufSize) {
        sendBuf[outIdx] += sample * activePreset.delaySend;
      }
    }

    if (!adsr.isActive()) {
      clearCurrentNote();
    }
  }

 private:
  float nextNoise() noexcept {
    // xorshift32: fast, deterministic, allocation-free
    uint32_t x = rngState;
    x ^= x << 13u;
    x ^= x >> 17u;
    x ^= x << 5u;
    rngState = x;
    return static_cast<float>(static_cast<int32_t>(x)) * (1.0f / 2147483648.0f);
  }

  BuiltInSynth &owner;
  std::atomic<float> &delayFbRef;
  std::atomic<float> &delayDivRef;
  SynthPreset activePreset = kFactoryPresets[0];

  juce::ADSR adsr;
  chalkwalk::dsp::Svf svf;
  chalkwalk::dsp::OnePole timbreSmoother;
  chalkwalk::dsp::OnePole pressureSmoother;

  double phase = 0.0;
  double subPhase = 0.0;
  double targetFreqHz = 440.0;
  double currentFreqHz = 440.0;
  float targetTimbre = 0.5f;
  float targetPressure = 0.0f;
  float velocityGain = 0.0f;
  uint32_t rngState = 0x9E3779B9u;
};

}  // namespace

BuiltInSynth::BuiltInSynth() {
  for (auto &slot : channelPresets) {
    slot.store(0, std::memory_order_relaxed);
  }

  // Legacy mode across all 16 MIDI channels (1..16) with ±48 semitone bend
  // range so BOTH Fixed-mode Channel 1 and MPE/Microtonal member channels
  // 2..16 sound with independent per-channel pitch bend, timbre, and pressure.
  synth.enableLegacyMode(48, juce::Range<int>(1, 17));
  synth.setVoiceStealingEnabled(true);

  for (int i = 0; i < kNumVoices; ++i) {
    synth.addVoice(new BuiltInSynthVoice(
        *this, activeDelayFeedback, activeDelayDivPpq,
        static_cast<uint32_t>(0x12345678u + static_cast<uint32_t>(i) * 2654435761u)));
  }

  prepareToPlay(48000.0, 512);
}

void BuiltInSynth::prepareToPlay(double sampleRate, int maxBlockSize) {
  currentSampleRate = (sampleRate > 0.0) ? sampleRate : 48000.0;
  preparedMaxBlockSize = std::max(64, maxBlockSize);

  synth.setCurrentPlaybackSampleRate(currentSampleRate);
  delaySendBuffer.assign(static_cast<size_t>(preparedMaxBlockSize), 0.0f);

  const size_t delayCap =
      static_cast<size_t>(std::ceil(currentSampleRate * 2.5)) + 16u;
  delayLineL.assign(delayCap, 0.0f);
  delayLineR.assign(delayCap, 0.0f);
  delayWritePos = 0;

  delayDampL.set(3500.0, currentSampleRate);
  delayDampR.set(3500.0, currentSampleRate);
  delayDampL.reset();
  delayDampR.reset();

  const float defaultSamples =
      static_cast<float>(currentSampleRate * 0.375);  // 1/8 dotted at 120 BPM
  smoothedDelaySamplesL = defaultSamples;
  smoothedDelaySamplesR = defaultSamples * 0.75f;
}

void BuiltInSynth::allNotesOff() {
  synth.turnOffAllVoices(false);
  std::fill(delayLineL.begin(), delayLineL.end(), 0.0f);
  std::fill(delayLineR.begin(), delayLineR.end(), 0.0f);
  std::fill(delaySendBuffer.begin(), delaySendBuffer.end(), 0.0f);
  delayDampL.reset();
  delayDampR.reset();
  delayWritePos = 0;
}

const SynthPreset &BuiltInSynth::getPreset(int presetIndex) {
  const int clamped = std::clamp(presetIndex, 0, kNumPresets - 1);
  return kFactoryPresets[static_cast<size_t>(clamped)];
}

const char *BuiltInSynth::getWaveformName(SynthWaveform wf) {
  switch (wf) {
    case SynthWaveform::Saw:      return "Saw";
    case SynthWaveform::Square:   return "Square";
    case SynthWaveform::Triangle: return "Tri";
    case SynthWaveform::Noise:    return "Noise";
  }
  return "Saw";
}

int BuiltInSynth::getChannelPresetIndex(int channelZeroBased) const {
  const int ch = std::clamp(channelZeroBased, 0, kNumChannels - 1);
  return std::clamp(channelPresets[static_cast<size_t>(ch)].load(
                        std::memory_order_relaxed),
                    0, kNumPresets - 1);
}

void BuiltInSynth::setChannelPresetIndex(int channelZeroBased,
                                         int presetIndex) {
  const int ch = std::clamp(channelZeroBased, 0, kNumChannels - 1);
  const int wrapped = std::clamp(presetIndex, 0, kNumPresets - 1);
  channelPresets[static_cast<size_t>(ch)].store(wrapped,
                                                std::memory_order_relaxed);
}

void BuiltInSynth::cycleChannelPreset(int channelZeroBased, int delta) {
  const int current = getChannelPresetIndex(channelZeroBased);
  int next = (current + delta) % kNumPresets;
  if (next < 0) {
    next += kNumPresets;
  }
  setChannelPresetIndex(channelZeroBased, next);
}

const SynthPreset &BuiltInSynth::getActivePresetForChannel(
    int midiChannelOneBased) const {
  if (mpeSharedSlot.load(std::memory_order_relaxed)) {
    return getPreset(channelPresets[0].load(std::memory_order_relaxed));
  }
  const int ch0 = std::clamp(midiChannelOneBased - 1, 0, kNumChannels - 1);
  return getPreset(
      channelPresets[static_cast<size_t>(ch0)].load(std::memory_order_relaxed));
}

void BuiltInSynth::renderBlock(juce::AudioBuffer<float> &buffer,
                               const juce::MidiBuffer &midiMessages, double bpm,
                               bool shareSlotForMpe) {
  mpeSharedSlot.store(shareSlotForMpe, std::memory_order_relaxed);

  const int totalSamples = buffer.getNumSamples();
  const int numChannels = buffer.getNumChannels();
  if (totalSamples <= 0 || numChannels <= 0 ||
      !enabled.load(std::memory_order_relaxed)) {
    return;
  }

  const double safeBpm =
      (bpm > 1.0 && std::isfinite(bpm)) ? std::clamp(bpm, 20.0, 300.0) : 120.0;

  // Fast path: block fits inside pre-allocated delaySendBuffer (zero allocs).
  if (totalSamples <= preparedMaxBlockSize) {
    renderChunk(buffer, midiMessages, 0, totalSamples, safeBpm);
    return;
  }

  // Fallback for oversized host buffers: slice into preparedMaxBlockSize chunks.
  for (int offset = 0; offset < totalSamples; offset += preparedMaxBlockSize) {
    const int chunkSize = std::min(preparedMaxBlockSize, totalSamples - offset);
    chunkMidiScratch.clear();
    for (const auto meta : midiMessages) {
      if (meta.samplePosition >= offset &&
          meta.samplePosition < offset + chunkSize) {
        chunkMidiScratch.addEvent(meta.getMessage(),
                                  meta.samplePosition - offset);
      }
    }
    juce::AudioBuffer<float> subBuffer(buffer.getArrayOfWritePointers(),
                                       numChannels, offset, chunkSize);
    renderChunk(subBuffer, chunkMidiScratch, 0, chunkSize, safeBpm);
  }
}

void BuiltInSynth::renderChunk(juce::AudioBuffer<float> &buffer,
                               const juce::MidiBuffer &midiMessages,
                               int startSample, int numSamples, double bpm) {
  std::fill_n(delaySendBuffer.data(), static_cast<size_t>(numSamples), 0.0f);

  synth.renderNextBlock(buffer, midiMessages, startSample, numSamples);

  const int numChannels = buffer.getNumChannels();
  const int delaySize = static_cast<int>(delayLineL.size());
  const float fb = std::clamp(
      activeDelayFeedback.load(std::memory_order_relaxed), 0.0f, 0.85f);
  const float divPpq = std::clamp(
      activeDelayDivPpq.load(std::memory_order_relaxed), 0.125f, 4.0f);
  const float targetDelayL = static_cast<float>(
      (60.0 / bpm) * static_cast<double>(divPpq) * currentSampleRate);
  const float targetDelayR = targetDelayL * 0.75f;
  const float gain = masterGain.load(std::memory_order_relaxed);

  for (int i = 0; i < numSamples; ++i) {
    smoothedDelaySamplesL += 0.002f * (targetDelayL - smoothedDelaySamplesL);
    smoothedDelaySamplesR += 0.002f * (targetDelayR - smoothedDelaySamplesR);

    const float send = delaySendBuffer[static_cast<size_t>(i)];
    float wetL = 0.0f;
    float wetR = 0.0f;

    if (delaySize > 2) {
      wetL = readDelayLinear(delayLineL, delayWritePos, smoothedDelaySamplesL);
      wetR = readDelayLinear(delayLineR, delayWritePos, smoothedDelaySamplesR);

      const float dampedL = delayDampL.lowPass(wetL);
      const float dampedR = delayDampR.lowPass(wetR);

      // Gentle cross-feedback for width
      const float inL = chalkwalk::dsp::flush(send + fb * (0.75f * dampedL + 0.25f * dampedR));
      const float inR = chalkwalk::dsp::flush(send + fb * (0.75f * dampedR + 0.25f * dampedL));

      delayLineL[static_cast<size_t>(delayWritePos)] = inL;
      delayLineR[static_cast<size_t>(delayWritePos)] = inR;
      delayWritePos = (delayWritePos + 1) % delaySize;
    }

    const int outIdx = startSample + i;
    if (numChannels == 1) {
      const float dry = buffer.getSample(0, outIdx);
      const float mixed = (dry + 0.5f * (wetL + wetR)) * gain;
      buffer.setSample(0, outIdx,
                       static_cast<float>(chalkwalk::dsp::softCeiling(mixed, 0.95)));
    } else {
      const float dryL = buffer.getSample(0, outIdx);
      const float dryR = buffer.getSample(1, outIdx);
      const float outL = (dryL + wetL) * gain;
      const float outR = (dryR + wetR) * gain;
      buffer.setSample(0, outIdx,
                       static_cast<float>(chalkwalk::dsp::softCeiling(outL, 0.95)));
      buffer.setSample(1, outIdx,
                       static_cast<float>(chalkwalk::dsp::softCeiling(outR, 0.95)));
      for (int ch = 2; ch < numChannels; ++ch) {
        const float dry = buffer.getSample(ch, outIdx) * gain;
        buffer.setSample(ch, outIdx,
                         static_cast<float>(chalkwalk::dsp::softCeiling(dry, 0.95)));
      }
    }
  }
}

void BuiltInSynth::saveState(juce::XmlElement *parentXml) const {
  if (parentXml == nullptr) {
    return;
  }
  auto *el = parentXml->createNewChildElement("BuiltInSynth");
  el->setAttribute("enabled", isEnabled());
  el->setAttribute("gain", static_cast<double>(getMasterGain()));
  for (int ch = 0; ch < kNumChannels; ++ch) {
    el->setAttribute("ch" + juce::String(ch), getChannelPresetIndex(ch));
  }
}

void BuiltInSynth::loadState(const juce::XmlElement *parentXml) {
  if (parentXml == nullptr) {
    return;
  }
  const auto *el = parentXml->getChildByName("BuiltInSynth");
  if (el == nullptr) {
    return;
  }
  setEnabled(el->getBoolAttribute("enabled", true));
  setMasterGain(static_cast<float>(el->getDoubleAttribute("gain", 0.7)));
  for (int ch = 0; ch < kNumChannels; ++ch) {
    const juce::String key = "ch" + juce::String(ch);
    if (el->hasAttribute(key)) {
      setChannelPresetIndex(ch, el->getIntAttribute(key, 0));
    }
  }
}
