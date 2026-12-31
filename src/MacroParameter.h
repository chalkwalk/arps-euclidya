#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>

// Custom AudioParameterFloat that supports dynamic naming based on macro
// mappings. Always stays automatable (safe for VST3 hosts that cache metadata).
class MacroParameter : public juce::AudioParameterFloat {
 public:
  // macroIndex is 1-based (1–32). Macros 17–32 (UI indices 16–31) default
  // to bipolar so the upper half of the palette works center-zero out of the box.
  MacroParameter(int macroIndex)
      : juce::AudioParameterFloat(
            juce::ParameterID("macro_" + juce::String(macroIndex), 1),
            "Macro " + juce::String(macroIndex), 0.0f, 1.0f, 0.0f),
        index(macroIndex),
        bipolar(macroIndex > 16) {}

  juce::String getName(int maximumStringLength) const override {
    juce::String name;
    {
      const juce::SpinLock::ScopedLockType sl(nameLock);
      if (mappingName.isEmpty()) {
        name = "Macro " + juce::String(index);
      } else {
        name = juce::String(index) + " - " + mappingName;
      }
    }
    return name.substring(0, maximumStringLength);
  }

  void setMappingName(const juce::String &name) {
    const juce::SpinLock::ScopedLockType sl(nameLock);
    mappingName = name;
  }
  void clearMapping() {
    const juce::SpinLock::ScopedLockType sl(nameLock);
    mappingName = "";
  }

  bool isMapped() const {
    const juce::SpinLock::ScopedLockType sl(nameLock);
    return mappingName.isNotEmpty();
  }

  int getMacroIndex() const { return index; }

  void toggleBipolar() { bipolar.store(!bipolar.load(std::memory_order_relaxed), std::memory_order_relaxed); }
  void setBipolar(bool b) { bipolar.store(b, std::memory_order_relaxed); }
  bool isBipolar() const { return bipolar.load(std::memory_order_relaxed); }

  // MIDI learn: CC source for this macro. -1 = none.
  std::atomic<int> learnedCC{-1};
  std::atomic<int> learnedChannel{-1};

  bool hasLearnedCC() const { return learnedCC.load(std::memory_order_relaxed) >= 0; }
  void clearLearnedCC() {
    learnedCC.store(-1, std::memory_order_relaxed);
    learnedChannel.store(-1, std::memory_order_relaxed);
  }

 private:
  int index;
  mutable juce::SpinLock nameLock;
  juce::String mappingName;
  std::atomic<bool> bipolar{false};
};
