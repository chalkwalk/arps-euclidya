#include <atomic>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <map>
#include <vector>

#include "AlgorithmicModulatorNode/AlgorithmicModulatorNode.h"
#include "AllNotesNode/AllNotesNode.h"
#include "ChordNNode/ChordNNode.h"
#include "ClockManager.h"
#include "DataModel.h"
#include "GraphEngine.h"
#include "MidiOutNode/MidiOutNode.h"
#include "NoteExpressionManager.h"
#include "QuantizerNode/QuantizerNode.h"
#include "ReverseNode/ReverseNode.h"
#include "RouteNode/RouteNode.h"
#include "SequenceNode/SequenceNode.h"
#include "SplitNode/SplitNode.h"
#include "TransposeNode/TransposeNode.h"
#include "Tuning/TuningTable.h"

namespace {

struct RecordedEvent {
  enum class Kind { NoteOn, NoteOff, Expression, CC };
  Kind kind;
  int blockIndex;
  int sampleOffset;
  int channel;
  int noteNumber;
  int32_t noteID;
  float value;
};

struct RecordingCollector : NoteEventCollector {
  int currentBlock = 0;
  std::vector<RecordedEvent> events;

  void addNoteOn(int channel, int noteNumber, float velocity, int sampleOffset,
                 int32_t noteID = -1) override {
    events.push_back({RecordedEvent::Kind::NoteOn, currentBlock, sampleOffset,
                      channel, noteNumber, noteID, velocity});
  }
  void addNoteOff(int channel, int noteNumber, float velocity, int sampleOffset,
                  int32_t noteID = -1) override {
    events.push_back({RecordedEvent::Kind::NoteOff, currentBlock, sampleOffset,
                      channel, noteNumber, noteID, velocity});
  }
  void addNoteExpression(int channel, int noteNumber, NoteExpressionType /*type*/,
                         float value, int sampleOffset,
                         int32_t noteID = -1) override {
    events.push_back({RecordedEvent::Kind::Expression, currentBlock,
                      sampleOffset, channel, noteNumber, noteID, value});
  }
  void addCC(int channel, int ccNumber, int value, int sampleOffset) override {
    events.push_back({RecordedEvent::Kind::CC, currentBlock, sampleOffset,
                      channel, ccNumber, -1, static_cast<float>(value)});
  }
};

struct FakePlayHead : juce::AudioPlayHead {
  PositionInfo info;
  juce::Optional<PositionInfo> getPosition() const override { return info; }
};

}  // namespace

TEST_CASE("MidiOutNode short gate with humanize emits valid ordered NoteOn/Off",
          "[regression][midiout]") {
  NoteExpressionManager nem;
  ClockManager cm;
  cm.setUseInternalTransport(true);
  cm.setBPM(120.0);

  MidiOutNode out(nem, cm);
  out.syncMode = MidiOutNode::SyncMode::Gestural;
  out.ui_syncMode = 0;
  out.rSteps = 2;
  out.rBeats = 1;  // Alternating beat + rest to test NoteOff during rests
  out.pSteps = 1;
  out.pBeats = 1;
  out.gatePercent = 0.05f;
  out.humTiming = 0.5f;

  HeldNote n;
  n.noteNumber = 60;
  n.velocity = 0.8f;
  n.channel = 1;
  out.setInputSequence(0, {{n}});
  out.process();

  RecordingCollector col;
  std::atomic<int32_t> idCounter{1};
  constexpr int kBlock = 1024;
  constexpr double kSR = 48000.0;

  for (int b = 0; b < 60; ++b) {
    col.currentBlock = b;
    cm.update(nullptr, kBlock, kSR);
    out.generateOutput(col, kBlock, idCounter);
  }

  // Silence any still-sounding note after test ends.
  out.flushAndSilence(col);

  std::map<int32_t, RecordedEvent> noteOns;
  std::map<int32_t, RecordedEvent> noteOffs;
  for (const auto &ev : col.events) {
    REQUIRE(ev.sampleOffset >= 0);
    REQUIRE(ev.sampleOffset < kBlock);
    if (ev.kind == RecordedEvent::Kind::NoteOn) {
      noteOns[ev.noteID] = ev;
    } else if (ev.kind == RecordedEvent::Kind::NoteOff) {
      noteOffs[ev.noteID] = ev;
    }
  }

  REQUIRE(!noteOns.empty());
  for (const auto &[id, onEv] : noteOns) {
    REQUIRE(noteOffs.count(id) == 1u);
    const auto &offEv = noteOffs[id];
    const int64_t onTime =
        static_cast<int64_t>(onEv.blockIndex) * kBlock + onEv.sampleOffset;
    const int64_t offTime =
        static_cast<int64_t>(offEv.blockIndex) * kBlock + offEv.sampleOffset;
    CHECK(offTime >= onTime);
  }
}

TEST_CASE("MidiOutNode Deterministic mode handles negative pre-roll PPQ",
          "[regression][midiout]") {
  NoteExpressionManager nem;
  ClockManager cm;
  cm.setUseInternalTransport(false);

  MidiOutNode out(nem, cm);
  out.syncMode = MidiOutNode::SyncMode::Deterministic;
  out.ui_syncMode = 2;
  out.rSteps = 4;
  out.rBeats = 3;
  out.pSteps = 4;
  out.pBeats = 3;

  HeldNote n;
  n.noteNumber = 64;
  n.velocity = 0.8f;
  n.channel = 1;
  out.setInputSequence(0, {{n}});
  out.process();

  FakePlayHead ph;
  RecordingCollector col;
  std::atomic<int32_t> idCounter{1};
  constexpr int kBlock = 512;
  constexpr double kSR = 48000.0;

  for (int i = 0; i < 100; ++i) {
    ph.info.setIsPlaying(true);
    ph.info.setBpm(120.0);
    ph.info.setPpqPosition(-4.0 + static_cast<double>(i) * 0.05);
    col.currentBlock = i;
    cm.update(&ph, kBlock, kSR);
    out.generateOutput(col, kBlock, idCounter);
  }

  CHECK(out.getRhythmIndex() >= 0);
  CHECK(out.getPatternIndex() >= 0);
  bool sawNoteOn = false;
  for (const auto &ev : col.events) {
    if (ev.kind == RecordedEvent::Kind::NoteOn) sawNoteOn = true;
  }
  CHECK(sawNoteOn);
}

TEST_CASE("MidiOutNode normalizes MPE X pitch bend for MpeCondition",
          "[regression][mpe]") {
  NoteExpressionManager nem;
  ClockManager cm;
  cm.setUseInternalTransport(true);
  cm.setBPM(120.0);

  // Incoming CLAP note with downward pitch bend (-24 semitones -> signed -0.5 -> norm 0.25)
  nem.handleNoteOn(0, 60, 0.8f, 42);
  nem.handleNoteExpression(0, 60, NoteExpressionType::Tuning, -24.0f, 42);
  CHECK(nem.getMpeX(1, 60, 42) == Catch::Approx(-0.5f).margin(0.01f));

  HeldNote lowBranch;
  lowBranch.noteNumber = 60;
  lowBranch.velocity = 0.8f;
  lowBranch.channel = 1;
  lowBranch.sourceNoteNumber = 60;
  lowBranch.sourceChannel = 1;
  lowBranch.sourceNoteID = 42;
  lowBranch.mpeCondition.intersectX(0.0f, 0.5f);  // expects normalized X in [0, 0.5)

  MidiOutNode out(nem, cm);
  out.syncMode = MidiOutNode::SyncMode::Gestural;
  out.ui_syncMode = 0;
  out.setInputSequence(0, {{lowBranch}});
  out.process();

  RecordingCollector col;
  std::atomic<int32_t> idCounter{1};
  cm.update(nullptr, 512, 48000.0);
  out.generateOutput(col, 512, idCounter);

  bool fired = false;
  for (const auto &ev : col.events) {
    if (ev.kind == RecordedEvent::Kind::NoteOn && ev.noteNumber == 60) {
      fired = true;
    }
  }
  CHECK(fired);
}

TEST_CASE("NoteExpressionManager handles CLAP tuning and MIDI poly aftertouch",
          "[regression][mpe]") {
  NoteExpressionManager nem;

  // CLAP Tuning: 0 semitones -> 0.0f, +12 semitones -> +0.25f, -24 semitones -> -0.5f
  nem.handleNoteOn(0, 60, 0.8f, 100);
  nem.handleNoteExpression(0, 60, NoteExpressionType::Tuning, 0.0f, 100);
  CHECK(nem.getMpeX(1, 60, 100) == Catch::Approx(0.0f).margin(0.002f));
  nem.handleNoteExpression(0, 60, NoteExpressionType::Tuning, 12.0f, 100);
  CHECK(nem.getMpeX(1, 60, 100) == Catch::Approx(0.25f).margin(0.002f));
  nem.handleNoteExpression(0, 60, NoteExpressionType::Tuning, -24.0f, 100);
  CHECK(nem.getMpeX(1, 60, 100) == Catch::Approx(-0.5f).margin(0.002f));

  // Polyphonic aftertouch in legacy mode
  NoteExpressionManager legacy;
  legacy.setLegacyMode(true);
  juce::MidiBuffer buf;
  buf.addEvent(juce::MidiMessage::noteOn(1, 64, static_cast<uint8_t>(100)), 0);
  buf.addEvent(juce::MidiMessage::aftertouchChange(1, 64, 127), 1);
  legacy.processMidi(buf);
  CHECK(legacy.getMpeZ(1, 64, -1) > 0.1f);
}

TEST_CASE("QuantizerNode supports 53-TET masks, empty snap mask, and custom scale reload",
          "[regression][quantizer]") {
  QuantizerNode q;
  q.stepsPerOctave.store(53);
  const uint64_t mask53 = (1ULL << 0) | (1ULL << 35) | (1ULL << 50);
  q.stepMaskBits.store(mask53);
  q.mode = 0;  // Filter
  q.restOnDrop = 0;

  HeldNote n35, n36, n50;
  n35.noteNumber = 35;
  n36.noteNumber = 36;
  n50.noteNumber = 50;
  q.setInputSequence(0, {{n35}, {n36}, {n50}});
  q.process();
  REQUIRE(q.getOutputSequence(0).size() == 2u);
  CHECK(asNote(q.getOutputSequence(0)[0][0])->noteNumber == 35);
  CHECK(asNote(q.getOutputSequence(0)[1][0])->noteNumber == 50);

  // Empty mask in Snap mode must drop notes (emit rest when restOnDrop=1).
  q.stepsPerOctave.store(12);
  q.stepMaskBits.store(0ULL);
  q.mode = 1;  // Snap
  q.restOnDrop = 1;
  HeldNote n60;
  n60.noteNumber = 60;
  q.setInputSequence(0, {{n60}});
  q.process();
  REQUIRE(q.getOutputSequence(0).size() == 1u);
  CHECK(q.getOutputSequence(0)[0].empty());

  // Custom scale survives save/load and setActiveTuning with matching step count.
  q.selectedScaleName = "Custom";
  q.stepsPerOctave.store(12);
  q.stepMaskBits.store((1ULL << 0) | (1ULL << 5) | (1ULL << 7));
  juce::XmlElement xml("Quantizer");
  q.saveNodeState(&xml);

  QuantizerNode loaded;
  loaded.loadNodeState(&xml);
  loaded.setActiveTuning(nullptr);
  CHECK(loaded.selectedScaleName == "Custom");
  CHECK(loaded.stepMaskBits.load() == ((1ULL << 0) | (1ULL << 5) | (1ULL << 7)));
}

TEST_CASE("AllNotesNode velocity is normalized [0, 1]", "[regression][node]") {
  AllNotesNode n;
  n.process();
  const auto &out = n.getOutputSequence(0);
  REQUIRE(!out.empty());
  for (const auto &step : out) {
    for (const auto &ev : step) {
      const auto *note = asNote(ev);
      REQUIRE(note != nullptr);
      CHECK(note->velocity > 0.0f);
      CHECK(note->velocity <= 1.0f);
    }
  }
}

TEST_CASE("ChordNNode caps combinatorial output length", "[regression][node]") {
  NoteSequence in;
  for (int p = 36; p < 60; ++p) {  // 24 unique notes
    HeldNote n;
    n.noteNumber = p;
    n.velocity = 0.8f;
    in.push_back({n});
  }
  ChordNNode c;
  c.nValue = 12;  // C(24, 12) = 2,704,156 without cap
  c.setInputSequence(0, in);
  c.process();
  CHECK(c.getOutputSequence(0).size() <= 4096u);
}

TEST_CASE("SequenceNode loadNodeState bounds-checks legacy baseNote",
          "[regression][node]") {
  juce::String grid128(std::string(128, '1'));
  for (int badBase : {-50, 125, 200}) {
    juce::XmlElement xml("Sequence");
    xml.setAttribute("grid", grid128);
    xml.setAttribute("baseNote", badBase);
    SequenceNode s;
    s.loadNodeState(&xml);
    s.process();
    SUCCEED();
  }
}

TEST_CASE("GraphEngine bypass, removeNode, addExplicitConnection, and port checks",
          "[regression][engine]") {
  // Bypass clears multi-output port 1 and generator port 0.
  GraphEngine e;
  auto gen = std::make_shared<AllNotesNode>();
  auto split = std::make_shared<SplitNode>();
  e.addNode(gen);
  e.addNode(split);
  REQUIRE(e.addExplicitConnection(gen.get(), 0, split.get(), 0));
  gen->isDirty.store(true);
  e.recalculate();
  REQUIRE(!gen->getOutputSequence(0).empty());
  REQUIRE(!split->getOutputSequence(1).empty());

  split->bypassed = true;
  split->isDirty.store(true);
  e.recalculate();
  CHECK(split->getOutputSequence(1).empty());

  gen->bypassed = true;
  gen->isDirty.store(true);
  e.recalculate();
  CHECK(gen->getOutputSequence(0).empty());

  // removeNode dirties downstream and clears output after recalculate.
  GraphEngine e2;
  auto src = std::make_shared<TransposeNode>();
  auto dst = std::make_shared<ReverseNode>();
  e2.addNode(src);
  e2.addNode(dst);
  HeldNote n;
  n.noteNumber = 60;
  src->setInputSequence(0, {{n}});
  src->isDirty.store(true);
  e2.recalculate();
  // addExplicitConnection must propagate immediately even when src wasn't dirty.
  REQUIRE(e2.addExplicitConnection(src.get(), 0, dst.get(), 0));
  CHECK(!dst->getOutputSequence(0).empty());
  e2.removeNode(src.get());
  CHECK(dst->getOutputSequence(0).empty());

  // Transitive Agnostic check: Notes -> Route -> MidiOut CC port 1 rejected.
  NoteExpressionManager nem;
  ClockManager cm;
  GraphEngine e3;
  auto trp = std::make_shared<TransposeNode>();
  auto route = std::make_shared<RouteNode>();
  auto mout = std::make_shared<MidiOutNode>(nem, cm);
  e3.addNode(trp);
  e3.addNode(route);
  e3.addNode(mout);
  REQUIRE(e3.addExplicitConnection(trp.get(), 0, route.get(), 0));
  CHECK_FALSE(e3.addExplicitConnection(route.get(), 0, mout.get(), 1));

  // loadState rejects cyclic XML connections.
  juce::XmlElement cyclic("Graph");
  auto *nodesXml = cyclic.createNewChildElement("Nodes");
  auto *n1 = nodesXml->createNewChildElement("Node");
  n1->setAttribute("type", "Transpose");
  n1->setAttribute("uuid", "11111111111111111111111111111111");
  auto *n2 = nodesXml->createNewChildElement("Node");
  n2->setAttribute("type", "Transpose");
  n2->setAttribute("uuid", "22222222222222222222222222222222");
  auto *connsXml = cyclic.createNewChildElement("Connections");
  auto *c1 = connsXml->createNewChildElement("Connection");
  c1->setAttribute("sourceUuid", "11111111111111111111111111111111");
  c1->setAttribute("sourcePort", 0);
  c1->setAttribute("targetUuid", "22222222222222222222222222222222");
  c1->setAttribute("targetPort", 0);
  auto *c2 = connsXml->createNewChildElement("Connection");
  c2->setAttribute("sourceUuid", "22222222222222222222222222222222");
  c2->setAttribute("sourcePort", 0);
  c2->setAttribute("targetUuid", "11111111111111111111111111111111");
  c2->setAttribute("targetPort", 0);

  std::array<std::atomic<float> *, 32> macros{};
  macros.fill(nullptr);
  GraphEngine e4;
  e4.loadState(&cyclic, nem, cm, macros);
  REQUIRE(e4.getNodes().size() == 2u);
  const bool bothDirections =
      e4.wouldCreateCycle(e4.getNodes()[0].get(), e4.getNodes()[1].get()) &&
      e4.wouldCreateCycle(e4.getNodes()[1].get(), e4.getNodes()[0].get());
  CHECK_FALSE(bothDirections);
}
