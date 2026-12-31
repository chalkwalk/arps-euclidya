#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

#include <chalkwalk/dsp/OnePole.h>

#include <array>
#include <atomic>
#include <vector>

enum class SynthWaveform : int {
  Saw = 0,
  Square = 1,
  Triangle = 2,
  Noise = 3
};

struct SynthPreset {
  const char *name;
  const char *abbr;  // 3 chars for collapsed channel cell
  SynthWaveform waveform;
  float subMix;         // 0..1 (-1 octave sub-oscillator blend)
  float cutoffHz;       // base LPF cutoff (Hz)
  float resonance;      // Svf Q (>= 0.5)
  float attackSec;      // ADSR attack (s)
  float decaySec;       // ADSR decay (s)
  float sustain;        // ADSR sustain (0..1)
  float releaseSec;     // ADSR release (s)
  float delaySend;      // 0..1 send level into stereo tempo-sync delay
  float delayFeedback;  // 0..0.9 feedback
  float delayDivPpq;    // delay time in quarter-note beats
  float gain;           // per-preset output trim
};

// Standalone-only minimal MPE synthesizer post-processor (Issue #41).
// Lives completely outside GraphEngine / GraphNode so plugin builds carry
// zero runtime or bus overhead.
class BuiltInSynth {
 public:
  static constexpr int kNumChannels = 16;
  static constexpr int kNumVoices = 16;
  static constexpr int kNumPresets = 10;

  BuiltInSynth();
  ~BuiltInSynth() = default;

  void prepareToPlay(double sampleRate, int maxBlockSize);
  void allNotesOff();

  // Renders outgoing MIDI into `buffer` (adds synth audio; caller ensures
  // `buffer` starts cleared). Uses `bpm` for tempo-sync'd send delay and
  // `shareSlotForMpe` to route all member channels through slot 0.
  void renderBlock(juce::AudioBuffer<float> &buffer,
                   const juce::MidiBuffer &midiMessages, double bpm,
                   bool shareSlotForMpe);

  static const SynthPreset &getPreset(int presetIndex);
  static constexpr int getNumPresets() { return kNumPresets; }
  static const char *getWaveformName(SynthWaveform wf);

  int getChannelPresetIndex(int channelZeroBased) const;
  void setChannelPresetIndex(int channelZeroBased, int presetIndex);
  void cycleChannelPreset(int channelZeroBased, int delta = 1);

  bool isEnabled() const { return enabled.load(std::memory_order_relaxed); }
  void setEnabled(bool shouldEnable) {
    enabled.store(shouldEnable, std::memory_order_relaxed);
  }

  float getMasterGain() const {
    return masterGain.load(std::memory_order_relaxed);
  }
  void setMasterGain(float gain) {
    masterGain.store(std::clamp(gain, 0.0f, 1.5f), std::memory_order_relaxed);
  }

  bool isMpeSharedSlot() const {
    return mpeSharedSlot.load(std::memory_order_relaxed);
  }

  // Persistence helpers (Standalone state XML)
  void saveState(juce::XmlElement *parentXml) const;
  void loadState(const juce::XmlElement *parentXml);

  // Internal hook called by BuiltInSynthVoice during renderNextBlock.
  const SynthPreset &getActivePresetForChannel(int midiChannelOneBased) const;
  float *getDelaySendBuffer() { return delaySendBuffer.data(); }
  int getDelaySendBufferSize() const {
    return static_cast<int>(delaySendBuffer.size());
  }

 private:
  void renderChunk(juce::AudioBuffer<float> &buffer,
                   const juce::MidiBuffer &midiMessages, int startSample,
                   int numSamples, double bpm);

  juce::MPESynthesiser synth;
  std::array<std::atomic<int>, kNumChannels> channelPresets;
  std::atomic<bool> mpeSharedSlot{false};
  std::atomic<bool> enabled{true};
  std::atomic<float> masterGain{0.7f};

  double currentSampleRate = 48000.0;
  int preparedMaxBlockSize = 512;

  // Pre-allocated send buffer + stereo tempo-sync'd delay lines
  std::vector<float> delaySendBuffer;
  std::vector<float> delayLineL;
  std::vector<float> delayLineR;
  int delayWritePos = 0;
  float smoothedDelaySamplesL = 12000.0f;
  float smoothedDelaySamplesR = 9000.0f;
  chalkwalk::dsp::OnePole delayDampL;
  chalkwalk::dsp::OnePole delayDampR;
  juce::MidiBuffer chunkMidiScratch;

  // Active delay parameters captured from the most recently triggered preset
  std::atomic<float> activeDelayFeedback{0.35f};
  std::atomic<float> activeDelayDivPpq{0.75f};

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(BuiltInSynth)
};
