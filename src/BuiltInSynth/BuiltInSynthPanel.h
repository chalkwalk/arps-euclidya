#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>

#include "BuiltInSynth.h"

// Collapsible standalone-only synth strip above the on-screen keyboard.
class BuiltInSynthPanel : public juce::Component, private juce::Timer {
 public:
  explicit BuiltInSynthPanel(BuiltInSynth &synthRef);
  ~BuiltInSynthPanel() override;

  void paint(juce::Graphics &g) override;
  void resized() override;

  int getPreferredHeight() const { return isExpanded ? 78 : 32; }

  std::function<void()> onHeightChanged;

 private:
  void timerCallback() override;
  void refreshCells();
  void refreshDetailReadout();

  BuiltInSynth &synth;
  bool isExpanded = false;
  int selectedChannel = 0;
  bool lastMpeShared = false;

  juce::TextButton expandButton;
  juce::TextButton enableButton;
  juce::Slider volumeSlider;
  juce::Label volumeLabel;

  struct ChannelCell : public juce::Component {
    int channelIndex = 0;
    std::function<void(int ch, int delta)> onCycle;
    juce::String text;
    bool isSelected = false;
    bool isDimmed = false;
    bool isMpePrimary = false;

    void paint(juce::Graphics &g) override;
    void mouseDown(const juce::MouseEvent &e) override;
  };

  std::array<ChannelCell, BuiltInSynth::kNumChannels> channelCells;
  juce::Label detailLabel;

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(BuiltInSynthPanel)
};
