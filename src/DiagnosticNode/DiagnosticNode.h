#pragma once

#include "../GraphNode.h"

class DiagnosticNode : public GraphNode {
 public:
  DiagnosticNode() = default;
  ~DiagnosticNode() override = default;

  std::string getName() const override { return "Diagnostic"; }

  PortType getInputPortType(int /*port*/) const override { return PortType::Agnostic; }
  PortType getOutputPortType(int /*port*/) const override { return PortType::Agnostic; }

  void process() override;

  NodeLayout getLayout() const override;
  std::unique_ptr<juce::Component> createCustomComponent(
      const juce::String &name,
      juce::AudioProcessorValueTreeState *apvts = nullptr) override;

  NoteSequence getLatestSequence() const {
    const juce::SpinLock::ScopedLockType sl(seqLock);
    return latestSequence;
  }

 private:
  mutable juce::SpinLock seqLock;
  NoteSequence latestSequence;
};
