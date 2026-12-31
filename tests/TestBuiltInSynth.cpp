#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "BuiltInSynth/BuiltInSynth.h"

namespace {

constexpr double kSR = 48000.0;
constexpr int kBlock = 512;

float peakAbs(const juce::AudioBuffer<float> &buf) {
  float peak = 0.0f;
  for (int ch = 0; ch < buf.getNumChannels(); ++ch) {
    const float *data = buf.getReadPointer(ch);
    for (int i = 0; i < buf.getNumSamples(); ++i) {
      REQUIRE(std::isfinite(data[i]));
      peak = std::max(peak, std::abs(data[i]));
    }
  }
  return peak;
}

int countPositiveZeroCrossings(const juce::AudioBuffer<float> &buf) {
  int crossings = 0;
  const float *data = buf.getReadPointer(0);
  for (int i = 1; i < buf.getNumSamples(); ++i) {
    if (data[i - 1] <= 0.0f && data[i] > 0.0f) {
      ++crossings;
    }
  }
  return crossings;
}

}  // namespace

TEST_CASE("BuiltInSynth: all factory presets render validly; Mute is silent",
          "[synth]") {
  for (int p = 0; p < BuiltInSynth::getNumPresets(); ++p) {
    BuiltInSynth synth;
    synth.prepareToPlay(kSR, kBlock);
    synth.setChannelPresetIndex(0, p);

    juce::AudioBuffer<float> buf(2, kBlock);
    juce::MidiBuffer midi;
    midi.addEvent(juce::MidiMessage::noteOn(1, 60, static_cast<uint8_t>(100)),
                  0);

    float maxPeak = 0.0f;
    for (int b = 0; b < 20; ++b) {
      buf.clear();
      synth.renderBlock(buf, b == 0 ? midi : juce::MidiBuffer(), 120.0, false);
      maxPeak = std::max(maxPeak, peakAbs(buf));
    }

    INFO("preset " << p << " (" << BuiltInSynth::getPreset(p).name << ")");
    if (p == BuiltInSynth::getNumPresets() - 1) {
      CHECK(maxPeak == 0.0f);
    } else {
      CHECK(maxPeak > 0.01f);
      CHECK(maxPeak <= 1.0f);
    }
  }
}

TEST_CASE("BuiltInSynth: Ch 1 (Fixed) and Ch 2 (MPE) both sound independently",
          "[synth]") {
  BuiltInSynth synth;
  synth.prepareToPlay(kSR, kBlock);
  synth.setChannelPresetIndex(0, 0);  // Warm Saw
  synth.setChannelPresetIndex(1, 9);  // Mute

  juce::AudioBuffer<float> buf(2, kBlock);
  juce::MidiBuffer ch2Note;
  ch2Note.addEvent(juce::MidiMessage::noteOn(2, 60, static_cast<uint8_t>(100)),
                   0);

  // In Fixed mode, Ch 2 uses its own Mute slot -> silence.
  float fixedPeak = 0.0f;
  for (int b = 0; b < 10; ++b) {
    buf.clear();
    synth.renderBlock(buf, b == 0 ? ch2Note : juce::MidiBuffer(), 120.0, false);
    fixedPeak = std::max(fixedPeak, peakAbs(buf));
  }
  CHECK(fixedPeak == 0.0f);

  // In MPE shared-slot mode, Ch 2 shares slot 0 (Warm Saw) -> audible.
  synth.allNotesOff();
  float sharedPeak = 0.0f;
  for (int b = 0; b < 10; ++b) {
    buf.clear();
    synth.renderBlock(buf, b == 0 ? ch2Note : juce::MidiBuffer(), 120.0, true);
    sharedPeak = std::max(sharedPeak, peakAbs(buf));
  }
  CHECK(sharedPeak > 0.01f);
}

TEST_CASE("BuiltInSynth: ±48 semitone pitch bend tracks +12 semitones",
          "[synth][mpe]") {
  auto measureCrossings = [](int pitchWheelValue) {
    BuiltInSynth synth;
    synth.prepareToPlay(kSR, kBlock);
    synth.setChannelPresetIndex(0, 2);  // Square Lead

    juce::AudioBuffer<float> buf(2, kBlock);
    juce::MidiBuffer midi;
    midi.addEvent(juce::MidiMessage::pitchWheel(2, pitchWheelValue), 0);
    midi.addEvent(juce::MidiMessage::noteOn(2, 60, static_cast<uint8_t>(100)),
                  0);

    int total = 0;
    for (int b = 0; b < 24; ++b) {
      buf.clear();
      synth.renderBlock(buf, b == 0 ? midi : juce::MidiBuffer(), 120.0, true);
      if (b >= 6) {
        total += countPositiveZeroCrossings(buf);
      }
    }
    return total;
  };

  const int baseCrossings = measureCrossings(8192);
  // +12 semitones out of ±48 semitone range = +0.25 * 8191
  const int octaveUpWheel = 8192 + static_cast<int>(std::lround(0.25 * 8191.0));
  const int upCrossings = measureCrossings(octaveUpWheel);

  REQUIRE(baseCrossings > 20);
  const float ratio =
      static_cast<float>(upCrossings) / static_cast<float>(baseCrossings);
  CHECK(ratio > 1.85f);
  CHECK(ratio < 2.15f);
}

TEST_CASE("BuiltInSynth: 16 simultaneous voices stay bounded by softCeiling",
          "[synth]") {
  BuiltInSynth synth;
  synth.prepareToPlay(kSR, kBlock);
  synth.setMasterGain(1.2f);
  synth.setChannelPresetIndex(0, 0);

  juce::AudioBuffer<float> buf(2, kBlock);
  juce::MidiBuffer midi;
  for (int i = 0; i < 16; ++i) {
    midi.addEvent(
        juce::MidiMessage::noteOn(1, 48 + i, static_cast<uint8_t>(127)), 0);
  }

  float maxPeak = 0.0f;
  for (int b = 0; b < 20; ++b) {
    buf.clear();
    synth.renderBlock(buf, b == 0 ? midi : juce::MidiBuffer(), 120.0, false);
    maxPeak = std::max(maxPeak, peakAbs(buf));
  }
  CHECK(maxPeak > 0.5f);
  CHECK(maxPeak <= 0.96f);
}

TEST_CASE("BuiltInSynth: disabled outputs exact silence and XML round-trips",
          "[synth]") {
  BuiltInSynth synth;
  synth.prepareToPlay(kSR, kBlock);
  synth.setEnabled(false);
  synth.setMasterGain(0.42f);
  synth.setChannelPresetIndex(3, 6);

  juce::AudioBuffer<float> buf(2, kBlock);
  buf.clear();
  juce::MidiBuffer midi;
  midi.addEvent(juce::MidiMessage::noteOn(1, 60, static_cast<uint8_t>(127)), 0);
  synth.renderBlock(buf, midi, 120.0, false);
  CHECK(peakAbs(buf) == 0.0f);

  juce::XmlElement root("State");
  synth.saveState(&root);

  BuiltInSynth restored;
  restored.loadState(&root);
  CHECK_FALSE(restored.isEnabled());
  CHECK(restored.getChannelPresetIndex(3) == 6);
  CHECK(std::abs(restored.getMasterGain() - 0.42f) < 0.001f);
}
