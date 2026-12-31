#include "PluginEditor.h"

#include "MacroParameter.h"
#include "NodeFactory.h"

ArpsEuclidyaEditor::ArpsEuclidyaEditor(ArpsEuclidyaProcessor &p)
    : AudioProcessorEditor(p),
      audioProcessor(p),
      patchBrowser(p, patchLibrary),
      tuningPanel(p, tuningLibrary),
      midiKeyboard(p.keyboardState,
                   juce::MidiKeyboardComponent::horizontalKeyboard) {
  // Apply custom Neon styling scoped to this editor instance (multi-instance safe)
  setLookAndFeel(&lookAndFeel);

  // Setup Macros
  addAndMakeVisible(macroBar);
  for (int i = 0; i < 32; ++i) {
    auto *wrapper = new MacroControl();
    wrapper->macroIndex = i;
    wrapper->selectedMacroPtr = &selectedMacro;
    wrapper->highlightedMacrosPtr = &highlightedMacros;
    wrapper->macroParamPtr = audioProcessor.macroParams[(size_t)i];
    wrapper->learnMacroIndexPtr = &audioProcessor.learnMacroIndex;
    wrapper->learnedCCPtr = (audioProcessor.macroParams[(size_t)i] != nullptr)
                                ? &audioProcessor.macroParams[(size_t)i]->learnedCC
                                : nullptr;
    wrapper->onClicked = [this](int idx) { setSelectedMacro(idx); };
    wrapper->onToggleBipolar = [this](int idx) {
      audioProcessor.toggleMacroBipolar(idx);
      for (auto *m : macroControls) {
        m->repaint();
      }
    };
    wrapper->onClearMacro = [this, idx = i]() {
      graphCanvas->performMutation([this, idx]() {
        for (const auto &node : audioProcessor.graphEngine.getNodes()) {
          bool changed = false;
          for (auto *param : node->getMacroParams()) {
            auto &b = param->bindings;
            auto before = b.size();
            b.erase(std::remove_if(b.begin(), b.end(),
                                   [idx](const MacroBinding &bnd) {
                                     return bnd.macroIndex == idx;
                                   }),
                    b.end());
            if (b.size() != before) changed = true;
          }
          if (changed) {
            node->parameterChanged();
            if (node->onMappingChanged) node->onMappingChanged();
          }
        }
      });
      graphCanvas->rebuild();
    };
    wrapper->onHoverMacro = [this](int idx) {
      graphCanvas->setHighlightedMacro(idx);
    };
    wrapper->onEnterLearn = [this](int idx) {
      setSelectedMacro(idx);
      audioProcessor.enterMidiLearn(idx);
    };
    wrapper->onClearLearnedCC = [this, idx = i]() {
      audioProcessor.clearLearnedCC(idx);
      macroControls[idx]->repaint();
    };
    wrapper->slider.setColour(juce::Slider::rotarySliderFillColourId,
                              getMacroColour(i));
    macroBar.addAndMakeVisible(wrapper);
    macroControls.add(wrapper);

    juce::String paramId = "macro_" + juce::String(i + 1);
    macroAttachments.add(
        new juce::AudioProcessorValueTreeState::SliderAttachment(
            audioProcessor.apvts, paramId, wrapper->slider));
  }

  // Setup Library
  addAndMakeVisible(libraryPanel);
  libraryPanel.onNodeSelected = [this](const juce::String &nt) {
    addNodeFromLibrary(nt);
  };

  addAndMakeVisible(toggleSidebarButton);
  toggleSidebarButton.setButtonText("<");
  toggleSidebarButton.onClick = [this]() {
    isSidebarExpanded = !isSidebarExpanded;
    toggleSidebarButton.setButtonText(isSidebarExpanded ? "<" : ">");
    resized();
  };

  addAndMakeVisible(patchBrowser);
  addAndMakeVisible(tuningPanel);

  // Standalone Transport & Built-In Synth (only if running as standalone app)
  if (juce::PluginHostType::getPluginLoadedAs() ==
      juce::AudioProcessor::wrapperType_Standalone) {
    transportBar = std::make_unique<TransportBar>(audioProcessor.clockManager);
    addAndMakeVisible(transportBar.get());

    if (auto *synth = audioProcessor.getBuiltInSynth()) {
      synthPanel = std::make_unique<BuiltInSynthPanel>(*synth);
      synthPanel->onHeightChanged = [this]() { resized(); };
      addAndMakeVisible(synthPanel.get());
    }
  }

  // Setup Graph Canvas
  graphCanvas = std::make_unique<GraphCanvas>(audioProcessor.graphEngine,
                                              audioProcessor.apvts,
                                              audioProcessor.graphLock);
  addAndMakeVisible(graphCanvas.get());

  graphCanvas->setSelectedMacroPtr(&selectedMacro);
  graphCanvas->onHoverMacros = [this](std::vector<int> indices) {
    highlightedMacros = std::move(indices);
    for (auto *m : macroControls)
      m->repaint();
  };

  graphCanvas->onRequestMidiLearn = [this](MacroParam *mp) {
    if (mp == nullptr) {
      return;
    }
    const int count = static_cast<int>(mp->bindings.size());
    if (count > 1) {
      juce::AlertWindow::showMessageBoxAsync(
          juce::AlertWindow::InfoIcon, "MIDI Learn",
          "Multiple macros are bound to this control. Use the macro bar directly.",
          "OK");
      return;
    }
    int macroIdx = -1;
    if (count == 1) {
      macroIdx = mp->bindings[0].macroIndex;
    } else {
      for (int i = 0; i < 32; ++i) {
        auto *p = audioProcessor.macroParams[(size_t)i];
        if (p != nullptr && p->learnedCC < 0) {
          macroIdx = i;
          break;
        }
      }
      if (macroIdx < 0) {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::InfoIcon, "MIDI Learn",
            "No free macro slots. Clear a learned CC first.", "OK");
        return;
      }
      // Defer mutation+rebuild: we're called from mouseDown and rebuild()
      // destroys the control that fired this callback.
      juce::Component::SafePointer<ArpsEuclidyaEditor> safeThis(this);
      juce::MessageManager::callAsync([safeThis, mp, macroIdx]() {
        if (safeThis == nullptr || safeThis->graphCanvas == nullptr) {
          return;
        }
        auto *editor = safeThis.getComponent();
        editor->audioProcessor.performGraphMutation([editor, mp, macroIdx]() {
          const juce::ScopedLock sl(editor->audioProcessor.graphLock);
          for (const auto &node : editor->audioProcessor.graphEngine.getNodes()) {
            for (auto *param : node->getMacroParams()) {
              if (param == mp) {
                mp->bindings.push_back({macroIdx, 1.0f});
                node->parameterChanged();
                editor->audioProcessor.graphNeedsRecalculate.store(true);
                return;
              }
            }
          }
        });
        editor->audioProcessor.updateMacroNames();
        editor->graphCanvas->rebuild();
      });
    }
    setSelectedMacro(macroIdx);
    audioProcessor.enterMidiLearn(macroIdx);
  };

  graphCanvas->onCancelMidiLearn = [this]() {
    const int learnIdx = audioProcessor.learnMacroIndex.exchange(-1);
    if (learnIdx >= 0 && learnIdx < 32) {
      macroControls[learnIdx]->repaint();
    }
  };

  graphCanvas->performMutation = [this](std::function<void()> mutation) {
    audioProcessor.performGraphMutation(std::move(mutation));
  };
  graphCanvas->onUndo = [this] { audioProcessor.undoManager.undo(); };
  graphCanvas->onRedo = [this] { audioProcessor.undoManager.redo(); };

  graphCanvas->onNodeDropped = [this](const juce::String &nodeType,
                                      juce::Point<int> screenPos) {
    audioProcessor.performGraphMutation([this, nodeType, screenPos]() {
      auto newNode = NodeFactory::createNode(
          nodeType.toStdString(), audioProcessor.noteExpressionManager,
          audioProcessor.clockManager);
      if (newNode) {
        newNode->onMappingChanged = [this]() { audioProcessor.updateMacroNames(); };
        graphCanvas->addNodeAtPosition(newNode, screenPos);
        if (!graphCanvas->attemptSignalPathInsertion(newNode.get(),
                                                     screenPos)) {
          graphCanvas->attemptProximityConnection(newNode.get(), screenPos);
        }
      }
    });
  };

  graphCanvas->onNodeReplaceRequest = [this](GraphNode *oldNode,
                                             const juce::String &newType) {
    if (oldNode == nullptr) {
      return;
    }

    audioProcessor.performGraphMutation([this, oldNode, newType]() {
      const juce::ScopedLock sl(audioProcessor.graphLock);
      auto newNode = NodeFactory::createNode(
          newType.toStdString(), audioProcessor.noteExpressionManager,
          audioProcessor.clockManager);

      if (newNode) {
        newNode->gridX = oldNode->gridX;
        newNode->gridY = oldNode->gridY;
        newNode->nodeX = oldNode->nodeX;
        newNode->nodeY = oldNode->nodeY;

        audioProcessor.addNodeInternal(newNode);

        // Transfer Inputs
        int inLimit =
            std::min(oldNode->getNumInputPorts(), newNode->getNumInputPorts());
        for (int i = 0; i < inLimit; ++i) {
          for (const auto &n : audioProcessor.graphEngine.getNodes()) {
            for (const auto &[outPort, connVec] : n->getConnections()) {
              for (const auto &conn : connVec) {
                if (conn.targetNode == oldNode && conn.targetInputPort == i) {
                  audioProcessor.graphEngine.addExplicitConnection(
                      n.get(), outPort, newNode.get(), i);
                }
              }
            }
          }
        }

        // Transfer Outputs
        int outLimit = std::min(oldNode->getNumOutputPorts(),
                                newNode->getNumOutputPorts());
        for (int i = 0; i < outLimit; ++i) {
          const auto &conns = oldNode->getConnections();
          if (conns.count(i)) {
            auto copied = conns.at(i);
            for (const auto &conn : copied) {
              audioProcessor.graphEngine.addExplicitConnection(
                  newNode.get(), i, conn.targetNode, conn.targetInputPort);
            }
          }
        }

        audioProcessor.removeNodeInternal(oldNode);
      }
    });
    audioProcessor.updateMacroNames();
    graphCanvas->rebuild();
    if (graphCanvas->onGraphChanged) {
      graphCanvas->onGraphChanged();
    }
  };

  graphCanvas->onNodeCloneRequest = [this](GraphNode *original, int gridX,
                                           int gridY) {
    if (original == nullptr) {
      return;
    }

    audioProcessor.performGraphMutation([this, original, gridX, gridY]() {
      auto newNode = NodeFactory::createNode(
          original->getName(), audioProcessor.noteExpressionManager,
          audioProcessor.clockManager);

      if (newNode) {
        // Clone state from original
        juce::XmlElement xml("Temp");
        original->saveNodeState(&xml);
        newNode->loadNodeState(&xml);

        newNode->gridX = gridX;
        newNode->gridY = gridY;
        newNode->nodeX =
            (float)(gridX * Layout::GridPitch) + Layout::TramlineOffset;
        newNode->nodeY =
            (float)(gridY * Layout::GridPitch) + Layout::TramlineOffset;

        audioProcessor.addNode(newNode);
        graphCanvas->rebuild();
      }
    });

    if (graphCanvas->onGraphChanged) {
      graphCanvas->onGraphChanged();
    }
  };

  if (juce::PluginHostType::getPluginLoadedAs() ==
      juce::AudioProcessor::wrapperType_Standalone) {
    graphCanvas->onTransportToggle = [this]() {
      audioProcessor.clockManager.setPlaying(
          !audioProcessor.clockManager.isStandaloneRunning());
    };
  }

  // Setup MIDI Keyboard and Clear Button
  addAndMakeVisible(midiKeyboard);
  midiKeyboard.setMidiChannel(1);
  midiKeyboard.setColour(juce::MidiKeyboardComponent::keyDownOverlayColourId,
                         ArpsLookAndFeel::getNeonColor());
  midiKeyboard.clearKeyMappings();  // Disable computer keyboard input
  midiKeyboard.setWantsKeyboardFocus(false);

  addAndMakeVisible(clearNotesButton);
  clearNotesButton.setButtonText("Clear Notes");
  clearNotesButton.onClick = [this]() {
    audioProcessor.keyboardState.allNotesOff(0);
    audioProcessor.noteExpressionManager.clearAllNotes();
    audioProcessor.graphNeedsRecalculate.store(true, std::memory_order_release);
  };

  graphCanvas->rebuild();

  setResizable(true, true);
  setResizeLimits(600, 400, 1920, 1200);
  setSize(900, 700);

  startTimerHz(30);
}

ArpsEuclidyaEditor::~ArpsEuclidyaEditor() {
  stopTimer();
  setLookAndFeel(nullptr);
}

void ArpsEuclidyaEditor::timerCallback() {
  if (audioProcessor.editorNeedsRebuild.exchange(false,
                                                   std::memory_order_acquire)) {
    rebuildCanvas();
  }
  if (audioProcessor.editorNeedsPatchRefresh.exchange(
          false, std::memory_order_acquire)) {
    patchBrowser.refreshPatchName();
  }

  // Sync any MIDI-learned CC updates back to APVTS / UI knobs on message thread.
  for (int i = 0; i < 32; ++i) {
    const float pendingVal = audioProcessor.pendingLearnedMacroValues[(size_t)i]
                                 .exchange(-1.0f, std::memory_order_relaxed);
    if (pendingVal >= 0.0f && audioProcessor.macroParams[(size_t)i] != nullptr) {
      audioProcessor.macroParams[(size_t)i]->setValueNotifyingHost(pendingVal);
    }
  }

  // Repaint the macro currently in learn mode each tick for the pulsing ring.
  const int learnIdx = audioProcessor.learnMacroIndex.load();
  if (learnIdx >= 0 && learnIdx < 32) {
    macroControls[learnIdx]->repaint();
  }

  if (audioProcessor.macrosDirty.exchange(false)) {
    for (int i = 0; i < 32; ++i) {
      if (audioProcessor.macroParams[(size_t)i] != nullptr) {
        juce::String newName =
            audioProcessor.macroParams[(size_t)i]->getName(100);
        macroControls[i]->label.setText(newName, juce::dontSendNotification);

        bool mapped = audioProcessor.macroParams[(size_t)i]->isMapped();
        if (macroControls[i]->isMapped != mapped) {
          macroControls[i]->isMapped = mapped;
          macroControls[i]->repaint();
        }
      }
    }
  }

  // Check for large sequences and update warning banner
  graphCanvas->checkForLargeSequences();

  // Keep tuning panel name in sync (handles DAW state restore)
  tuningPanel.refreshTuningName();
}

void ArpsEuclidyaEditor::paint(juce::Graphics &g) {
  g.setColour(ArpsLookAndFeel::getBackgroundCharcoal());
  if (isSidebarExpanded) {
    g.fillRect(libraryPanel.getBounds());
  }
  g.fillRect(macroBar.getBounds());
  g.fillRect(patchBrowser.getBounds());
  g.fillRect(tuningPanel.getBounds());
}

void ArpsEuclidyaEditor::resized() {
  auto bounds = getLocalBounds();

  // Top bar: patch browser (left) + tuning panel (right 220px).
  // Height follows whichever panel is tallest (they expand independently).
  int topHeight = std::max(patchBrowser.getPreferredHeight(),
                           tuningPanel.getPreferredHeight());
  auto topStrip = bounds.removeFromTop(topHeight);

  auto tuningBounds = topStrip.removeFromRight(220);
  patchBrowser.setBounds(topStrip);
  tuningPanel.setBounds(tuningBounds);

  // Standalone Transport Bar (only layout if present)
  if (transportBar != nullptr) {
    auto transportBounds = bounds.removeFromTop(40);
    transportBar->setBounds(transportBounds);
  }

  // Macro bar below patch panel
  auto macroBounds = bounds.removeFromTop(80);
  macroBar.setBounds(macroBounds);

  int sliderWidth = macroBounds.getWidth() / 16;
  int sliderHeight = 40;

  for (int i = 0; i < 32; ++i) {
    int row = i / 16;
    int col = i % 16;
    macroControls[i]->setBounds(col * sliderWidth, row * sliderHeight,
                                sliderWidth, sliderHeight);
  }

  // Bottom Keyboard bar
  auto bottomBounds = bounds.removeFromBottom(80);

  auto clearBtnBounds = bottomBounds.removeFromLeft(120).reduced(10, 20);
  clearNotesButton.setBounds(clearBtnBounds);

  midiKeyboard.setBounds(bottomBounds.reduced(4));

  // Standalone Built-in Synth strip above the keyboard
  if (synthPanel != nullptr) {
    auto synthBounds = bounds.removeFromBottom(synthPanel->getPreferredHeight());
    synthPanel->setBounds(synthBounds);
  }

  // Left Library
  int sidebarWidth = isSidebarExpanded ? 180 : 0;

  auto libraryBounds = bounds.removeFromLeft(sidebarWidth);
  libraryPanel.setBounds(libraryBounds);

  auto toggleBounds = bounds.removeFromLeft(20);
  toggleSidebarButton.setBounds(toggleBounds);

  // Main Graph Canvas
  if (graphCanvas != nullptr) {
    graphCanvas->setBounds(bounds);
  }
}

void ArpsEuclidyaEditor::addNodeFromLibrary(const juce::String &nodeType) {
  auto newNode = NodeFactory::createNode(nodeType.toStdString(),
                                         audioProcessor.noteExpressionManager,
                                         audioProcessor.clockManager);
  if (newNode) {
    graphCanvas->addNodeAtDefaultPosition(newNode);
  }
}

void ArpsEuclidyaEditor::rebuildCanvas() {
  if (graphCanvas != nullptr) {
    graphCanvas->rebuild();
  }
}

void ArpsEuclidyaEditor::setSelectedMacro(int index) {
  // Toggle: clicking the already-selected macro deselects it
  selectedMacro = (selectedMacro == index) ? -1 : index;

  for (auto *ctrl : macroControls)
    ctrl->repaint();

  if (graphCanvas != nullptr)
    graphCanvas->repaint();
}
