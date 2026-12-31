#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <atomic>
#include <cmath>
#include <map>
#include <vector>

#include "DataModel.h"
#include "LayoutConstants.h"
#include "NodeLayout.h"

struct MacroBinding {
  int macroIndex = -1;
  float intensity = 1.0f;
};

struct MacroParam {
  juce::String name;
  std::vector<MacroBinding> bindings;
};

class GraphNode {
 public:
  GraphNode() : nodeId(juce::Uuid()) {}
  virtual ~GraphNode() = default;

  juce::Uuid nodeId;
  bool bypassed = false;

  // Port data type. All existing nodes default to Notes.
  // CC and Agnostic will be introduced in later phases.
  enum class PortType { Notes, CC, Agnostic };

  virtual std::string getName() const = 0;

  // UI and Grid Layout (the source of truth for node footprint)
  virtual NodeLayout getLayout() const { return {}; }

  // Port counts — override in subclasses with non-standard port layouts
  virtual int getNumInputPorts() const { return 1; }
  virtual int getNumOutputPorts() const { return 1; }

  // For CC generator nodes: returns the CC# this node will emit, or -1 if N/A.
  // Used by MidiOutNode to pre-populate the CC registry.
  virtual int getDeclaredCCNumber() const { return -1; }

  // Port types — override in nodes that carry CC or are type-agnostic
  virtual PortType getInputPortType(int port) const {
    juce::ignoreUnused(port);
    return PortType::Notes;
  }
  virtual PortType getOutputPortType(int port) const {
    juce::ignoreUnused(port);
    return PortType::Notes;
  }

  // Grid footprint (derived from layout by default, but overridable)
  virtual int getGridWidth() const {
    auto layout = getLayout();
    return (layout.gridWidth > 0) ? layout.gridWidth : 1;
  }
  virtual int getGridHeight() const {
    auto layout = getLayout();
    return (layout.gridHeight > 0) ? layout.gridHeight : 1;
  }

  // Canvas position (persistent grid coordinates)
  int gridX = 0;
  int gridY = 0;

  // Ephemeral unfold state — set by NodeBlock, read by GraphEngine feasibility
  // check.
  bool isUnfoldedRuntime = false;

  // UI world-position cache; authoritative only mid-drag, otherwise derived
  // from gridX/gridY.
  float nodeX = 0.0f;
  float nodeY = 0.0f;

  void syncWorldFromGrid() {
    nodeX = (float)(gridX * Layout::GridPitch) + Layout::TramlineOffset;
    nodeY = (float)(gridY * Layout::GridPitch) + Layout::TramlineOffset;
  }

  virtual void saveNodeState(juce::XmlElement *xml) { juce::ignoreUnused(xml); }
  virtual void loadNodeState(juce::XmlElement *xml) { juce::ignoreUnused(xml); }

  // Base-level save/load for position (called by GraphEngine)
  void saveBaseState(juce::XmlElement *xml) {
    if (xml) {
      xml->setAttribute("gridX", gridX);
      xml->setAttribute("gridY", gridY);
      xml->setAttribute("bypassed", bypassed);
    }
  }
  void loadBaseState(juce::XmlElement *xml) {
    if (xml) {
      if (xml->hasAttribute("gridX")) {
        gridX = xml->getIntAttribute("gridX", 0);
        gridY = xml->getIntAttribute("gridY", 0);
      } else {
        // Legacy float patch conversion: snap to nearest 100px grid
        float x = (float)xml->getDoubleAttribute("nodeX", 0.0);
        float y = (float)xml->getDoubleAttribute("nodeY", 0.0);
        gridX = (int)std::round(x / Layout::GridPitchFloat);
        gridY = (int)std::round(y / Layout::GridPitchFloat);
      }

      syncWorldFromGrid();
      bypassed = xml->getBoolAttribute("bypassed", false);
    }
  }

  void saveMacroBindings(juce::XmlElement *xml) {
    if (!xml)
      return;
    auto *bindingsXml = new juce::XmlElement("Bindings");
    for (auto *param : getMacroParams()) {
      for (const auto &b : param->bindings) {
        auto *bXml = new juce::XmlElement("Bind");
        bXml->setAttribute("param", param->name);
        bXml->setAttribute("macro", b.macroIndex);
        bXml->setAttribute("intensity", b.intensity);
        bindingsXml->addChildElement(bXml);
      }
    }
    if (bindingsXml->getNumChildElements() > 0) {
      xml->addChildElement(bindingsXml);
    } else {
      delete bindingsXml;
    }
  }

  void loadMacroBindings(juce::XmlElement *xml) {
    if (!xml)
      return;
    auto params = getMacroParams();
    auto *bindingsXml = xml->getChildByName("Bindings");
    if (bindingsXml) {
      for (auto *p : params) {
        p->bindings.clear();
      }
      for (auto *bXml : bindingsXml->getChildIterator()) {
        juce::String pName = bXml->getStringAttribute("param");
        int mIdx = bXml->getIntAttribute("macro", -1);
        double inten = bXml->getDoubleAttribute("intensity", 1.0);
        if (mIdx < 0 || mIdx >= 32 || !std::isfinite(inten)) {
          continue;
        }
        float clampedInten = std::clamp(static_cast<float>(inten), -2.0f, 2.0f);
        for (auto *p : params) {
          if (p->name == pName) {
            p->bindings.push_back({mIdx, clampedInten});
            break;
          }
        }
      }
    }
  }

  // Triggered when an upstream connection sets the dirty flag
  virtual void process() = 0;

  virtual std::unique_ptr<juce::Component> createEditorComponent(
      juce::AudioProcessorValueTreeState &apvts) {
    juce::ignoreUnused(apvts);
    return nullptr;
  }

  virtual std::unique_ptr<juce::Component> createCustomComponent(
      const juce::String &name,
      juce::AudioProcessorValueTreeState *apvts = nullptr) {
    juce::ignoreUnused(name, apvts);
    return nullptr;
  }

  // Returns all MacroParam members registered via addMacroParam().
  // Non-virtual: subclasses must call addMacroParam() in their constructors
  // instead of overriding this function. That way the compiler enforces
  // registration and it's impossible to forget a param.
  std::vector<MacroParam *> getMacroParams() { return macroParamList; }

  // Hook called by NodeBlock when a UI control mapped to this node changes
  virtual void parameterChanged() {}

  std::atomic<bool> isDirty{false};
  std::function<void()> onNodeDirtied;
  std::function<void()> onMappingChanged;

  void setInputSequence(int inputPort, const EventSequence &sequence);
  void clearInputSequence(int inputPort);
  const EventSequence &getInputSequence(int inputPort) const;
  const EventSequence &getOutputSequence(int outputPort) const;
  void setOutputSequence(int outputPort, const EventSequence &sequence);

  struct Connection {
    GraphNode *targetNode;
    int targetInputPort;
  };

  void addConnection(int thisOutputPort, GraphNode *targetNode,
                     int targetInputPort);
  void removeConnectionTo(GraphNode *targetNode, int targetInputPort);
  void removeAllConnectionsTo(GraphNode *targetNode);
  const std::map<int, std::vector<Connection>> &getConnections() const {
    return connections;
  }
  void clearConnections();

  // --- Macro Resolution (centralized) ---
  // The macro array is set once by GraphEngine; nodes use the resolve helpers
  // in process() instead of reading the array directly.
  std::array<std::atomic<float> *, 32> macros = {nullptr};

  // Bit i = 1 means macro i is bipolar (center-zero, range contribution is
  // (value-0.5)*2*intensity*range). Updated atomically by the processor when
  // the user toggles a macro's polarity.
  std::atomic<uint32_t> macroBipolarMask{0};

  // --- Macro Resolvers ---

  int resolveMacroInt(const MacroParam &param, int localVal, int minVal,
                      int maxVal) const {
    if (param.bindings.empty())
      return std::clamp(localVal, minVal, maxVal);
    float range = (float)(maxVal - minVal);
    float effective = (float)localVal;
    uint32_t bipolarMask = macroBipolarMask.load(std::memory_order_relaxed);
    for (const auto &binding : param.bindings) {
      if (binding.macroIndex >= 0 && binding.macroIndex < 32 &&
          macros[(size_t)binding.macroIndex] != nullptr) {
        float macroVal = macros[(size_t)binding.macroIndex]->load();
        bool isBipolar = (bipolarMask >> (unsigned)binding.macroIndex) & 1u;
        effective += isBipolar
                         ? (macroVal - 0.5f) * 2.0f * binding.intensity * range
                         : macroVal * binding.intensity * range;
      }
    }
    return std::clamp((int)std::round(effective), minVal, maxVal);
  }

  float resolveMacroFloat(const MacroParam &param, float localVal, float minVal,
                          float maxVal) const {
    if (param.bindings.empty())
      return std::clamp(localVal, minVal, maxVal);
    float range = maxVal - minVal;
    float effective = localVal;
    uint32_t bipolarMask = macroBipolarMask.load(std::memory_order_relaxed);
    for (const auto &binding : param.bindings) {
      if (binding.macroIndex >= 0 && binding.macroIndex < 32 &&
          macros[(size_t)binding.macroIndex] != nullptr) {
        float macroVal = macros[(size_t)binding.macroIndex]->load();
        bool isBipolar = (bipolarMask >> (unsigned)binding.macroIndex) & 1u;
        effective += isBipolar
                         ? (macroVal - 0.5f) * 2.0f * binding.intensity * range
                         : macroVal * binding.intensity * range;
      }
    }
    return std::clamp(effective, minVal, maxVal);
  }

  int resolveMacroOffset(const MacroParam &param, int localVal,
                         int maxVal) const {
    // For offsets, range is essentially [-maxVal, maxVal], so range is maxVal
    // * 2. And minVal is -maxVal, maxVal is maxVal.
    return resolveMacroInt(param, localVal, -maxVal, maxVal);
  }

 protected:
  // Call once per MacroParam member in each subclass constructor.
  void addMacroParam(MacroParam *p) { macroParamList.push_back(p); }

  std::map<int, EventSequence> inputSequences;
  std::map<int, EventSequence> outputSequences;

  std::map<int, std::vector<Connection>> connections;

 private:
  std::vector<MacroParam *> macroParamList;
};
