#include "BuiltInSynthPanel.h"

#include "../ArpsLookAndFeel.h"

void BuiltInSynthPanel::ChannelCell::paint(juce::Graphics &g) {
  const auto bounds = getLocalBounds().toFloat().reduced(1.0f);
  const auto neon = ArpsLookAndFeel::getNeonColor();

  juce::Colour bg = isDimmed ? juce::Colour(0xff19191f)
                             : juce::Colour(0xff232530);
  if (isMpePrimary) {
    bg = neon.withAlpha(0.18f);
  }
  g.setColour(bg);
  g.fillRoundedRectangle(bounds, 3.0f);

  if (isSelected) {
    g.setColour(neon);
    g.drawRoundedRectangle(bounds, 3.0f, 1.5f);
  } else if (isMpePrimary) {
    g.setColour(neon.withAlpha(0.65f));
    g.drawRoundedRectangle(bounds, 3.0f, 1.0f);
  } else {
    g.setColour(juce::Colour(0xff3a3d4d));
    g.drawRoundedRectangle(bounds, 3.0f, 1.0f);
  }

  g.setColour(isDimmed ? juce::Colour(0xff555866)
                       : (isMpePrimary ? neon.brighter(0.3f)
                                       : juce::Colour(0xffd0d4e0)));
  g.setFont(juce::FontOptions(9.5f, isMpePrimary ? juce::Font::bold
                                                 : juce::Font::plain));
  g.drawText(text, bounds.toNearestInt(), juce::Justification::centred, false);
}

void BuiltInSynthPanel::ChannelCell::mouseDown(const juce::MouseEvent &e) {
  if (onCycle) {
    const int delta = e.mods.isPopupMenu() ? -1 : 1;
    onCycle(channelIndex, delta);
  }
}

BuiltInSynthPanel::BuiltInSynthPanel(BuiltInSynth &synthRef) : synth(synthRef) {
  addAndMakeVisible(expandButton);
  expandButton.setButtonText(juce::String::fromUTF8("\xe2\x96\xb8 Synth"));
  expandButton.onClick = [this]() {
    isExpanded = !isExpanded;
    expandButton.setButtonText(isExpanded
                                   ? juce::String::fromUTF8("\xe2\x96\xbe Synth")
                                   : juce::String::fromUTF8("\xe2\x96\xb8 Synth"));
    detailLabel.setVisible(isExpanded);
    refreshDetailReadout();
    if (onHeightChanged) {
      onHeightChanged();
    }
    repaint();
  };

  addAndMakeVisible(enableButton);
  enableButton.setClickingTogglesState(true);
  enableButton.setToggleState(synth.isEnabled(), juce::dontSendNotification);
  enableButton.setButtonText(synth.isEnabled() ? "On" : "Off");
  enableButton.setColour(juce::TextButton::buttonOnColourId,
                         ArpsLookAndFeel::getNeonColor().withAlpha(0.35f));
  enableButton.onClick = [this]() {
    const bool on = enableButton.getToggleState();
    synth.setEnabled(on);
    enableButton.setButtonText(on ? "On" : "Off");
    if (!on) {
      synth.allNotesOff();
    }
  };

  addAndMakeVisible(volumeLabel);
  volumeLabel.setText("Vol", juce::dontSendNotification);
  volumeLabel.setFont(juce::FontOptions(10.0f));
  volumeLabel.setColour(juce::Label::textColourId, juce::Colour(0xff9aa0b0));
  volumeLabel.setJustificationType(juce::Justification::centredRight);

  addAndMakeVisible(volumeSlider);
  volumeSlider.setSliderStyle(juce::Slider::LinearHorizontal);
  volumeSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
  volumeSlider.setRange(0.0, 1.2, 0.01);
  volumeSlider.setValue(static_cast<double>(synth.getMasterGain()),
                        juce::dontSendNotification);
  volumeSlider.onValueChange = [this]() {
    synth.setMasterGain(static_cast<float>(volumeSlider.getValue()));
  };

  for (int i = 0; i < BuiltInSynth::kNumChannels; ++i) {
    auto &cell = channelCells[static_cast<size_t>(i)];
    cell.channelIndex = i;
    cell.onCycle = [this](int ch, int delta) {
      const int target = synth.isMpeSharedSlot() ? 0 : ch;
      selectedChannel = target;
      synth.cycleChannelPreset(target, delta);
      refreshCells();
      refreshDetailReadout();
    };
    addAndMakeVisible(cell);
  }

  addChildComponent(detailLabel);
  detailLabel.setFont(juce::FontOptions(10.5f));
  detailLabel.setColour(juce::Label::textColourId, juce::Colour(0xffc6cbd8));
  detailLabel.setJustificationType(juce::Justification::centredLeft);

  lastMpeShared = synth.isMpeSharedSlot();
  refreshCells();
  refreshDetailReadout();
  startTimerHz(5);
}

BuiltInSynthPanel::~BuiltInSynthPanel() { stopTimer(); }

void BuiltInSynthPanel::timerCallback() {
  const bool shared = synth.isMpeSharedSlot();
  if (shared != lastMpeShared) {
    lastMpeShared = shared;
    if (shared) {
      selectedChannel = 0;
    }
    refreshCells();
    refreshDetailReadout();
  }
}

void BuiltInSynthPanel::refreshCells() {
  const bool shared = synth.isMpeSharedSlot();
  for (int i = 0; i < BuiltInSynth::kNumChannels; ++i) {
    auto &cell = channelCells[static_cast<size_t>(i)];
    const auto &preset = synth.getPreset(synth.getChannelPresetIndex(i));
    if (shared && i == 0) {
      cell.text = "MPE:" + juce::String(preset.abbr);
      cell.isMpePrimary = true;
      cell.isDimmed = false;
      cell.isSelected = true;
    } else if (shared) {
      cell.text = juce::String(i + 1) + ":--";
      cell.isMpePrimary = false;
      cell.isDimmed = true;
      cell.isSelected = false;
    } else {
      cell.text = juce::String(i + 1) + ":" + juce::String(preset.abbr);
      cell.isMpePrimary = false;
      cell.isDimmed = false;
      cell.isSelected = (i == selectedChannel);
    }
    cell.repaint();
  }
}

void BuiltInSynthPanel::refreshDetailReadout() {
  const bool shared = synth.isMpeSharedSlot();
  const int slot = shared ? 0 : selectedChannel;
  const auto &p = synth.getPreset(synth.getChannelPresetIndex(slot));

  juce::String chLabel = shared ? "MPE Shared (Slot 1)"
                                : ("Ch " + juce::String(slot + 1));
  juce::String text;
  text << chLabel << "  —  " << p.name
       << "   |   Wave: " << BuiltInSynth::getWaveformName(p.waveform)
       << "   |   Sub: " << juce::roundToInt(p.subMix * 100.0f) << "%"
       << "   |   Cutoff: " << juce::roundToInt(p.cutoffHz) << " Hz"
       << "   |   Q: " << juce::String(p.resonance, 1)
       << "   |   ADSR: " << juce::roundToInt(p.attackSec * 1000.0f) << "/"
       << juce::roundToInt(p.decaySec * 1000.0f) << "/"
       << juce::roundToInt(p.sustain * 100.0f) << "%/"
       << juce::roundToInt(p.releaseSec * 1000.0f) << " ms"
       << "   |   Delay: " << juce::roundToInt(p.delaySend * 100.0f) << "% ("
       << juce::String(p.delayDivPpq, 2) << " beat)";
  detailLabel.setText(text, juce::dontSendNotification);
}

void BuiltInSynthPanel::paint(juce::Graphics &g) {
  g.fillAll(juce::Colour(0xff14161e));
  g.setColour(juce::Colour(0xff2c3040));
  g.drawHorizontalLine(0, 0.0f, static_cast<float>(getWidth()));
  if (isExpanded) {
    g.drawHorizontalLine(32, 0.0f, static_cast<float>(getWidth()));
  }
}

void BuiltInSynthPanel::resized() {
  auto bounds = getLocalBounds();
  auto topRow = bounds.removeFromTop(32).reduced(4, 4);

  expandButton.setBounds(topRow.removeFromLeft(66));
  topRow.removeFromLeft(4);
  enableButton.setBounds(topRow.removeFromLeft(34));
  topRow.removeFromLeft(6);
  volumeLabel.setBounds(topRow.removeFromLeft(22));
  volumeSlider.setBounds(topRow.removeFromLeft(68));
  topRow.removeFromLeft(8);

  const int cellWidth =
      std::max(20, topRow.getWidth() / BuiltInSynth::kNumChannels);
  for (int i = 0; i < BuiltInSynth::kNumChannels; ++i) {
    auto r = (i == BuiltInSynth::kNumChannels - 1)
                 ? topRow
                 : topRow.removeFromLeft(cellWidth);
    channelCells[static_cast<size_t>(i)].setBounds(r);
  }

  if (isExpanded) {
    detailLabel.setBounds(bounds.reduced(10, 4));
  }
}
