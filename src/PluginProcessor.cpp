#include "PluginProcessor.h"

#include <memory>

#include "AppSettings.h"
#include "MacroParameter.h"
#include "MidiOutNode/MidiOutNode.h"
#include "PluginEditor.h"
#include "QuantizerNode/QuantizerNode.h"
#include <chalkwalk/music/Tuning.h>

namespace FactoryPatches {
extern const char *getNamedResource(const char *name, int &size);
}

juce::AudioProcessor::BusesProperties
ArpsEuclidyaProcessor::makeBusesProperties() {
  if (juce::PluginHostType::getPluginLoadedAs() ==
      juce::AudioProcessor::wrapperType_Standalone) {
    return BusesProperties().withOutput("Output",
                                        juce::AudioChannelSet::stereo(), true);
  }
  return BusesProperties();  // Pure MIDI effect (0 audio buses) in plugin mode
}

ArpsEuclidyaProcessor::ArpsEuclidyaProcessor()
    : AudioProcessor(makeBusesProperties()),
      apvts(*this, nullptr, "Parameters", createParameterLayout()) {
  if (juce::PluginHostType::getPluginLoadedAs() ==
      juce::AudioProcessor::wrapperType_Standalone) {
    builtInSynth = std::make_unique<BuiltInSynth>();
  }
  // Fetch raw parameter pointers and MacroParameter* for RT thread
  for (int i = 0; i < 32; ++i) {
    macros[(size_t)i] =
        apvts.getRawParameterValue("macro_" + juce::String(i + 1));
    macroParams[(size_t)i] = dynamic_cast<MacroParameter *>(
        apvts.getParameter("macro_" + juce::String(i + 1)));
    pendingLearnedMacroValues[(size_t)i].store(-1.0f,
                                               std::memory_order_relaxed);
    apvts.addParameterListener("macro_" + juce::String(i + 1), this);
  }

  // Give the engine access to the macro parameter array for all nodes
  graphEngine.setMacros(&macros);

  // Create graph engine recalculation callback for internal UI sliders
  graphEngine.onGraphDirtied = [this]() { graphNeedsRecalculate = true; };

  // Wire topology changes to force the NoteExpressionManager to become dirty,
  // ensuring current held notes are pushed through new connections instantly
  graphEngine.onTopologyChanged = [this]() {
    noteExpressionManager.forceDirty();
  };

  // Load default Init patch from binary resources
  int size = 0;
  const char *data = FactoryPatches::getNamedResource("Init_euclidya", size);
  if (data != nullptr && size > 0) {
    juce::String xmlString(data, (size_t)size);
    std::unique_ptr<juce::XmlElement> xmlState =
        juce::XmlDocument::parse(xmlString);
    if (xmlState != nullptr && xmlState->hasTagName("ArpsEuclidyaState")) {
      loadFromXml(xmlState.get());
    }
  }

  noteExpressionManager.setIgnoreMpeMasterPressure(
      AppSettings::getInstance().getIgnoreMpeMasterPressure());
  noteExpressionManager.setLegacyMode(
      !AppSettings::getInstance().getMpeEnabled());

  clockManager.setUseInternalTransport(
      juce::PluginHostType::getPluginLoadedAs() ==
      juce::AudioProcessor::wrapperType_Standalone);
}

ArpsEuclidyaProcessor::~ArpsEuclidyaProcessor() {
  for (int i = 0; i < 32; ++i) {
    apvts.removeParameterListener("macro_" + juce::String(i + 1), this);
  }
}

void ArpsEuclidyaProcessor::logMidiEvent(int type, int channel, int d1,
                                         float d2) {
  // Diagnostically log isClapProtocol once
  if (!hasLoggedClapProtocol) {
    // Standard log mechanism doesn't support strings, so we use a special type
    // We'll check this in the UI
  }
  if (midiLogFifo.getFreeSpace() > 0) {
    int start1;
    int size1;
    int start2;
    int size2;
    midiLogFifo.prepareToWrite(1, start1, size1, start2, size2);
    if (size1 > 0) {
      midiLogBuffer[(size_t)start1] = {type, channel, d1, d2,
                                       clockManager.getCumulativePpq()};
    }
    midiLogFifo.finishedWrite(size1 + size2);
  }
}

juce::AudioProcessorValueTreeState::ParameterLayout
ArpsEuclidyaProcessor::createParameterLayout() {
  juce::AudioProcessorValueTreeState::ParameterLayout layout;

  for (int i = 1; i <= 32; ++i) {
    layout.add(std::make_unique<MacroParameter>(i));
  }

  return layout;
}

const juce::String ArpsEuclidyaProcessor::getName() const {
  return "Arps Euclidya";
}

bool ArpsEuclidyaProcessor::acceptsMidi() const { return true; }

bool ArpsEuclidyaProcessor::producesMidi() const { return true; }

bool ArpsEuclidyaProcessor::isMidiEffect() const { return true; }

bool ArpsEuclidyaProcessor::supportsMPE() const { return true; }

double ArpsEuclidyaProcessor::getTailLengthSeconds() const { return 0.0; }

int ArpsEuclidyaProcessor::getNumPrograms() { return 1; }

int ArpsEuclidyaProcessor::getCurrentProgram() { return 0; }

void ArpsEuclidyaProcessor::setCurrentProgram(int index) {
  juce::ignoreUnused(index);
}

const juce::String ArpsEuclidyaProcessor::getProgramName(int index) {
  juce::ignoreUnused(index);
  return {};
}

void ArpsEuclidyaProcessor::changeProgramName(int index,
                                              const juce::String &newName) {
  juce::ignoreUnused(index, newName);
}

//==============================================================================
void ArpsEuclidyaProcessor::prepareToPlay(double sampleRate,
                                          int samplesPerBlock) {
  outboundClapEvents.reserve(512);
  if (builtInSynth != nullptr) {
    builtInSynth->prepareToPlay(sampleRate, samplesPerBlock);
  }
}

void ArpsEuclidyaProcessor::releaseResources() {
  if (builtInSynth != nullptr) {
    builtInSynth->allNotesOff();
  }
  const juce::ScopedLock sl(graphLock);
  for (auto *outNode : graphEngine.getMidiOutNodes()) {
    auto drained = outNode->drainPlayingNotes();
    orphanedPlayingNotes.insert(orphanedPlayingNotes.end(), drained.begin(),
                                drained.end());
  }
  noteExpressionManager.clearAllNotes();
}

bool ArpsEuclidyaProcessor::isBusesLayoutSupported(
    const BusesLayout &layouts) const {
  if (layouts.getMainInputChannelSet() != juce::AudioChannelSet::disabled()) {
    return false;
  }
  if (juce::PluginHostType::getPluginLoadedAs() ==
      juce::AudioProcessor::wrapperType_Standalone) {
    const auto out = layouts.getMainOutputChannelSet();
    return out == juce::AudioChannelSet::stereo() ||
           out == juce::AudioChannelSet::mono() ||
           out == juce::AudioChannelSet::disabled();
  }
  // Plugin mode: pure MIDI effect without audio output
  return layouts.getMainOutputChannelSet() == juce::AudioChannelSet::disabled();
}

void ArpsEuclidyaProcessor::handleNoteOnEvent(const clap_event_note_t *event) {
  keyboardState.noteOn(event->channel + 1, event->key, (float)event->velocity);
  noteExpressionManager.handleNoteOn(event->channel, event->key,
                                     (float)event->velocity, event->note_id);
}

void ArpsEuclidyaProcessor::handleNoteOffEvent(const clap_event_note_t *event) {
  keyboardState.noteOff(event->channel + 1, event->key, (float)event->velocity);
  noteExpressionManager.handleNoteOff(event->channel, event->key,
                                      (float)event->velocity, event->note_id);
}

void ArpsEuclidyaProcessor::handleNoteExpressionEvent(
    const clap_event_note_expression_t *event) {
  NoteExpressionType type;
  switch (event->expression_id) {
    case CLAP_NOTE_EXPRESSION_VOLUME:
      type = NoteExpressionType::Volume;
      break;
    case CLAP_NOTE_EXPRESSION_TUNING:
      type = NoteExpressionType::Tuning;
      break;
    case CLAP_NOTE_EXPRESSION_BRIGHTNESS:
      type = NoteExpressionType::Brightness;
      break;
    case CLAP_NOTE_EXPRESSION_PRESSURE:
      type = NoteExpressionType::Pressure;
      break;
    default:
      return;
  }
  noteExpressionManager.handleNoteExpression(
      event->channel, event->key, type, (float)event->value, event->note_id);
}

void ArpsEuclidyaProcessor::enterMidiLearn(int macroIndex) {
  if (macroIndex >= 0 && macroIndex < 32) {
    learnMacroIndex.store(macroIndex);
  }
}

void ArpsEuclidyaProcessor::clearLearnedCC(int macroIndex) {
  if (macroIndex < 0 || macroIndex >= 32 ||
      macroParams[(size_t)macroIndex] == nullptr) {
    return;
  }
  macroParams[(size_t)macroIndex]->clearLearnedCC();
  macrosDirty.store(true);
}

bool ArpsEuclidyaProcessor::macroHasLearnedCC(int macroIndex) const {
  if (macroIndex < 0 || macroIndex >= 32 ||
      macroParams[(size_t)macroIndex] == nullptr) {
    return false;
  }
  return macroParams[(size_t)macroIndex]->hasLearnedCC();
}

void ArpsEuclidyaProcessor::processBlock(juce::AudioBuffer<float> &buffer,
                                         juce::MidiBuffer &midiMessages) {
  // Ensure no audio passes through; this is a MIDI effect.
  // This also ensures we don't pick up noise or feedback from the host.
  buffer.clear();

  // If we are running in CLAP mode, we prefer direct events for NoteOn/Off.
  // We filter out any redundant MIDI NoteOn/Off messages here...
  if (isClapProtocol) {
    juce::MidiBuffer filteredMessages;
    for (const auto metadata : midiMessages) {
      const auto message = metadata.getMessage();
      if (!message.isNoteOn() && !message.isNoteOff()) {
        filteredMessages.addEvent(message, metadata.samplePosition);
      }
    }
    midiMessages.swapWith(filteredMessages);
  }

  // MIDI learn + CC-to-macro intercept: captures learn and drives learned
  // macros.
  interceptMacroCC(midiMessages);

  const int numSamples = buffer.getNumSamples();

  // Step 2: Update Clock and process incoming MPE/Note states
  clockManager.update(getPlayHead(), buffer.getNumSamples(), getSampleRate());

  if (!hasLoggedParams) {
    logMidiEvent(6, 0, buffer.getNumSamples(), (float)getSampleRate());
    hasLoggedParams = true;
  }

  // Inject UI-generated synthetic notes and extract DAW MIDI to update the
  // on-screen keyboard.
  // CRITICAL: In CLAP mode we drain UI keyboard notes into a separate reusable
  // buffer so they enter NoteExpressionManager without emitting duplicate MIDI.
  if (isClapProtocol) {
    keyboardState.processNextMidiBuffer(midiMessages, 0, numSamples, false);
    uiKeyboardBuffer.clear();
    keyboardState.processNextMidiBuffer(uiKeyboardBuffer, 0, numSamples, true);
    for (const auto metadata : uiKeyboardBuffer) {
      const auto msg = metadata.getMessage();
      if (msg.isNoteOn()) {
        noteExpressionManager.handleNoteOn(msg.getChannel() - 1,
                                           msg.getNoteNumber(),
                                           msg.getFloatVelocity(), -1);
      } else if (msg.isNoteOff()) {
        noteExpressionManager.handleNoteOff(msg.getChannel() - 1,
                                            msg.getNoteNumber(),
                                            msg.getFloatVelocity(), -1);
      }
    }
  } else {
    keyboardState.processNextMidiBuffer(midiMessages, 0, numSamples, true);
  }

  // Log incoming MIDI
  for (const auto metadata : midiMessages) {
    const auto message = metadata.getMessage();
    const int channel = message.getChannel();
    if (message.isNoteOn()) {
      logMidiEvent(10, channel, message.getNoteNumber(), message.getVelocity());
    } else if (message.isNoteOff()) {
      logMidiEvent(11, channel, message.getNoteNumber(), 0.0f);
    } else if (message.isController()) {
      logMidiEvent(12, channel, message.getControllerNumber(),
                   (float)message.getControllerValue());
    } else if (message.isChannelPressure()) {
      logMidiEvent(13, channel, message.getChannelPressureValue(), 0.0f);
    } else if (message.isPitchWheel()) {
      logMidiEvent(14, channel, message.getPitchWheelValue(), 0.0f);
    } else if (message.isAftertouch()) {
      logMidiEvent(15, channel, message.getNoteNumber(),
                   (float)message.getAfterTouchValue());
    }
  }

  if (!isClapProtocol) {
    noteExpressionManager.processMidi(midiMessages);
  } else {
    // In CLAP mode processMidi is not called, so pressure smoothing must be
    // ticked explicitly once per buffer to keep getMpeZ current.
    noteExpressionManager.tickPressureSmoothing();
    if (!hasLoggedClapProtocol) {
      logMidiEvent(25, 0, 0, 0.0f);  // Type 25 = CLAP Detected
      hasLoggedClapProtocol = true;
    }
  }

  bool mpeShared = false;
  {
    const juce::ScopedLock sl(graphLock);

    // Instantaneous graph recalculation
    if (noteExpressionManager.hasChanged()) {
      graphNeedsRecalculate = true;
    }

    if (graphNeedsRecalculate.exchange(false)) {
      // Mark source nodes dirty — they have no upstream connections
      // and need to re-evaluate when external state changes (MIDI,
      // macro sliders, etc.).
      for (const auto &node : graphEngine.getNodes()) {
        if (node->getNumInputPorts() == 0) {
          node->isDirty = true;
        }
      }
      graphEngine.recalculate();
    }

    // Clear input, we are replacing the midi stream with our engine's output
    midiMessages.clear();

    // The output node evaluates the tick and sequence cache to build the new
    // buffer. Find all MidiOutNodes in the graph and let them emit.
    class MidiBufferCollector : public NoteEventCollector {
     public:
      MidiBufferCollector(juce::MidiBuffer &b) : buffer(b) {}
      void addNoteOn(int channel, int noteNumber, float velocity,
                     int sampleOffset, int32_t /*noteID*/) override {
        buffer.addEvent(
            juce::MidiMessage::noteOn(channel + 1, noteNumber, velocity),
            sampleOffset);
      }
      void addNoteOff(int channel, int noteNumber, float velocity,
                      int sampleOffset, int32_t /*noteID*/) override {
        buffer.addEvent(
            juce::MidiMessage::noteOff(channel + 1, noteNumber, velocity),
            sampleOffset);
      }
      void addNoteExpression(int channel, int noteNumber,
                             NoteExpressionType type, float value,
                             int sampleOffset, int32_t /*noteID*/) override {
        int ch1 = std::clamp(channel + 1, 1, 16);
        switch (type) {
          case NoteExpressionType::Pressure:
            buffer.addEvent(
                juce::MidiMessage::aftertouchChange(
                    ch1, noteNumber,
                    juce::roundToInt(std::clamp(value, 0.0f, 1.0f) * 127.0f)),
                sampleOffset);
            break;
          case NoteExpressionType::Brightness:
            buffer.addEvent(
                juce::MidiMessage::controllerEvent(
                    ch1, 74,
                    juce::roundToInt(std::clamp(value, 0.0f, 1.0f) * 127.0f)),
                sampleOffset);
            break;
          case NoteExpressionType::Tuning: {
            // MPE microtuning: Set pitch bend range to ±48 semitones via RPN.
            // value is in semitones relative to 12-TET center.
            buffer.addEvent(juce::MidiMessage::controllerEvent(ch1, 101, 0),
                            sampleOffset);
            buffer.addEvent(juce::MidiMessage::controllerEvent(ch1, 100, 0),
                            sampleOffset);
            buffer.addEvent(juce::MidiMessage::controllerEvent(ch1, 6, 48),
                            sampleOffset);
            buffer.addEvent(juce::MidiMessage::controllerEvent(ch1, 38, 0),
                            sampleOffset);
            // NOTE: We omit RPN deselect (127, 127) here because some synths
            // may reset their internal state if deselected too rapidly.

            int pb = 8192 + juce::roundToInt((value / 48.0f) * 8191.0f);
            pb = juce::jlimit(0, 16383, pb);
            buffer.addEvent(juce::MidiMessage::pitchWheel(ch1, pb),
                            sampleOffset);
            break;
          }
          default:
            break;
        }
      }
      void addCC(int channel, int ccNumber, int value,
                 int sampleOffset) override {
        buffer.addEvent(
            juce::MidiMessage::controllerEvent(channel + 1, ccNumber, value),
            sampleOffset);
      }

     private:
      juce::MidiBuffer &buffer;
    };

    class ClapEventCollector : public NoteEventCollector {
     public:
      ClapEventCollector(std::vector<OutboundClapEvent> &v) : events(v) {}
      void addNoteOn(int channel, int noteNumber, float velocity,
                     int sampleOffset, int32_t noteID) override {
        events.push_back({OutboundClapEvent::Type::NoteOn, channel, noteNumber,
                          velocity, sampleOffset, noteID,
                          NoteExpressionType::Volume});
      }
      void addNoteOff(int channel, int noteNumber, float velocity,
                      int sampleOffset, int32_t noteID) override {
        events.push_back({OutboundClapEvent::Type::NoteOff, channel, noteNumber,
                          velocity, sampleOffset, noteID,
                          NoteExpressionType::Volume});
      }
      void addNoteExpression(int channel, int noteNumber,
                             NoteExpressionType type, float value,
                             int sampleOffset, int32_t noteID) override {
        events.push_back({OutboundClapEvent::Type::NoteExpression, channel,
                          noteNumber, value, sampleOffset, noteID, type});
      }
      void addCC(int channel, int ccNumber, int value,
                 int sampleOffset) override {
        // CC reuses noteNumber field for ccNumber; value stored as float
        events.push_back({OutboundClapEvent::Type::CC, channel, ccNumber,
                          static_cast<float>(value), sampleOffset, -1,
                          NoteExpressionType::Volume});
      }

     private:
      std::vector<OutboundClapEvent> &events;
    };

    outboundClapEvents.clear();
    MidiBufferCollector midiCollector(midiMessages);
    ClapEventCollector clapCollector(outboundClapEvents);
    NoteEventCollector &collector =
        isClapProtocol ? static_cast<NoteEventCollector &>(clapCollector)
                       : static_cast<NoteEventCollector &>(midiCollector);

    // Emit NoteOffs for any notes orphaned by patch load / Undo / node removal.
    if (!orphanedPlayingNotes.empty()) {
      for (const auto &pn : orphanedPlayingNotes) {
        collector.addNoteOff(pn.channel, pn.noteNumber, 0.0f, 0, pn.noteID);
      }
      orphanedPlayingNotes.clear();
    }

    mpeShared = !activeTuning.isIdentity();
    for (const auto &outNode : graphEngine.getMidiOutNodes()) {
      if (outNode->channelMode == 1) {
        mpeShared = true;
      }
      if (outNode->bypassed) {
        outNode->flushAndSilence(collector);
      } else {
        outNode->generateOutput(collector, numSamples, globalNoteIDCounter);
      }
    }
  }

  // Standalone-only built-in synth renders outgoing MIDI into audio buffer.
  if (builtInSynth != nullptr && buffer.getNumChannels() > 0) {
    builtInSynth->renderBlock(buffer, midiMessages, clockManager.getBPM(),
                              mpeShared);
  }

  // Log the *output* MIDI to the UI FIFO using the user's out-of-band edit
  for (const auto metadata : midiMessages) {
    const auto message = metadata.getMessage();
    const int channel = message.getChannel();

    if (message.isNoteOn()) {
      logMidiEvent(4, channel, message.getNoteNumber(), message.getVelocity());
    } else if (message.isNoteOff()) {
      logMidiEvent(5, channel, message.getNoteNumber(), 0.0f);
    } else if (message.isController()) {
      logMidiEvent(2, channel, message.getControllerNumber(),
                   (float)message.getControllerValue());
    } else if (message.isPitchWheel()) {
      logMidiEvent(7, channel, message.getPitchWheelValue(),
                   0.0f);  // Type 7 = Out Arp PB
    }
  }

  // Double check if we should log CLAP status (Type 20 is custom for protocol)
  if (!hasLoggedClapProtocol.exchange(true)) {
    logMidiEvent(20, (isClapProtocol ? 1 : 0), 0, 0.0f);
  }
}

bool ArpsEuclidyaProcessor::hasEditor() const { return true; }

juce::AudioProcessorEditor *ArpsEuclidyaProcessor::createEditor() {
  return new ArpsEuclidyaEditor(*this);
}

uint32_t ArpsEuclidyaProcessor::computeBipolarMask() const {
  uint32_t mask = 0;
  for (int i = 0; i < 32; ++i) {
    if (macroParams[(size_t)i] != nullptr &&
        macroParams[(size_t)i]->isBipolar())
      mask |= (1u << (unsigned)i);
  }
  return mask;
}

void ArpsEuclidyaProcessor::writeStateToXml(juce::XmlElement &root,
                                            const StateWriteOptions &opts) {
  root.setAttribute("version", CURRENT_PATCH_VERSION);

  if (juce::PluginHostType::getPluginLoadedAs() ==
      juce::AudioProcessor::wrapperType_Standalone) {
    root.setAttribute("standaloneBPM", clockManager.getBPM());
    root.setAttribute("standaloneLoopEnabled", clockManager.isLoopEnabled());
    root.setAttribute("standaloneLoopStart", clockManager.getLoopStartPpq());
    root.setAttribute("standaloneLoopEnd", clockManager.getLoopEndPpq());
    if (builtInSynth != nullptr) {
      builtInSynth->saveState(&root);
    }
  }

  // APVTS macro values
  auto state = apvts.copyState();
  std::unique_ptr<juce::XmlElement> apvtsXml(state.createXml());
  if (apvtsXml != nullptr) {
    auto *wrapper = root.createNewChildElement("APVTS");
    wrapper->addChildElement(apvtsXml.release());
  }

  root.setAttribute("macroBipolarMask", (int)computeBipolarMask());
  saveMacroLearnedCC(root);

  auto *graphXml = root.createNewChildElement("Graph");
  {
    const juce::ScopedLock sl(graphLock);
    graphEngine.saveState(graphXml);
  }

  auto *tuningXml = root.createNewChildElement("Tuning");
  tuningXml->setAttribute("scl", activeSclRelPath);
  tuningXml->setAttribute("kbm", activeKbmRelPath);

  if (!opts.defaultPatchName.isEmpty() && currentPatchMetadata.name.isEmpty())
    currentPatchMetadata.name = opts.defaultPatchName;
  if (currentPatchMetadata.author.isEmpty())
    currentPatchMetadata.author = AppSettings::getInstance().getDefaultAuthor();
  if (currentPatchMetadata.created.isEmpty())
    currentPatchMetadata.created = juce::Time::getCurrentTime().toISO8601(true);
  if (opts.updateMetadataTimestamps)
    currentPatchMetadata.modified =
        juce::Time::getCurrentTime().toISO8601(true);

  auto *metaXml = root.createNewChildElement("Metadata");
  metaXml->setAttribute("name", currentPatchMetadata.name);
  metaXml->setAttribute("author", currentPatchMetadata.author);
  metaXml->setAttribute("description", currentPatchMetadata.description);
  metaXml->setAttribute("tags", currentPatchMetadata.tags);
  metaXml->setAttribute("category", currentPatchMetadata.category);
  metaXml->setAttribute("created", currentPatchMetadata.created);
  metaXml->setAttribute("modified", currentPatchMetadata.modified);
}

//==============================================================================
void ArpsEuclidyaProcessor::getStateInformation(juce::MemoryBlock &destData) {
  juce::XmlElement xmlRoot("ArpsEuclidyaState");
  writeStateToXml(xmlRoot, {});
  copyXmlToBinary(xmlRoot, destData);
}

void ArpsEuclidyaProcessor::setStateInformation(const void *data,
                                                int sizeInBytes) {
  std::unique_ptr<juce::XmlElement> xmlState(
      getXmlFromBinary(data, sizeInBytes));

  if (xmlState != nullptr && xmlState->hasTagName("ArpsEuclidyaState")) {
    loadFromXml(xmlState.get());
  }
}

// ─────────────────────────────────────────────────────────────────────────────
// Microtonality
// ─────────────────────────────────────────────────────────────────────────────

void ArpsEuclidyaProcessor::pushTuningToNodes() {
  const TuningTable *ptr = activeTuning.isIdentity() ? nullptr : &activeTuning;
  for (auto *node : graphEngine.getMidiOutNodes()) {
    node->setActiveTuning(ptr);
  }
  for (auto *node : graphEngine.getQuantizerNodes()) {
    node->setActiveTuning(ptr);
  }
}

void ArpsEuclidyaProcessor::setActiveTuning(const juce::File &sclFile,
                                            const juce::File &kbmFile,
                                            bool rebuildUI) {
  // Reading the bytes is our job: chalkwalk-music parses TEXT, so that it
  // needs no file API and can be tested without a filesystem.
  TuningTable parsed = chalkwalk::music::parseTuning(
      sclFile.loadFileAsString().toStdString(),
      kbmFile.existsAsFile() ? kbmFile.loadFileAsString().toStdString()
                             : std::string{},
      sclFile.getFileNameWithoutExtension().toStdString());

  // Store relative paths for serialization
  juce::File tuningDir =
      AppSettings::getInstance().getResolvedTuningLibraryDir();
  juce::String sclRel = sclFile.getRelativePathFrom(tuningDir);
  juce::String kbmRel = kbmFile.existsAsFile()
                            ? kbmFile.getRelativePathFrom(tuningDir)
                            : juce::String();

  {
    const juce::ScopedLock sl(graphLock);
    activeTuning = std::move(parsed);
    activeSclRelPath = std::move(sclRel);
    activeKbmRelPath = std::move(kbmRel);
    pushTuningToNodes();
  }
  if (rebuildUI) {
    editorNeedsRebuild.store(true, std::memory_order_release);
  }
}

void ArpsEuclidyaProcessor::clearActiveTuning() {
  {
    const juce::ScopedLock sl(graphLock);
    activeTuning = TuningTable{};
    activeSclRelPath.clear();
    activeKbmRelPath.clear();
    pushTuningToNodes();
  }
  editorNeedsRebuild.store(true, std::memory_order_release);
}

bool ArpsEuclidyaProcessor::savePatch(const juce::File &file) {
  juce::XmlElement xmlRoot("ArpsEuclidyaState");
  StateWriteOptions opts;
  opts.defaultPatchName = file.getFileNameWithoutExtension();
  writeStateToXml(xmlRoot, opts);
  return xmlRoot.writeTo(file);
}

bool ArpsEuclidyaProcessor::loadPatch(const juce::File &file) {
  auto xmlState = juce::XmlDocument::parse(file);

  if (xmlState != nullptr && xmlState->hasTagName("ArpsEuclidyaState")) {
    loadFromXml(xmlState.get());
    return true;
  }
  return false;
}

void ArpsEuclidyaProcessor::loadFromXml(juce::XmlElement *xmlState) {
  int version = xmlState->getIntAttribute("version", 0);

  if (version > CURRENT_PATCH_VERSION) {
    return;
  }

  if (version < CURRENT_PATCH_VERSION) {
    upgradePatch(xmlState, version);
  }

  if (xmlState->hasAttribute("standaloneBPM") &&
      juce::PluginHostType::getPluginLoadedAs() ==
          juce::AudioProcessor::wrapperType_Standalone) {
    clockManager.setBPM(xmlState->getDoubleAttribute("standaloneBPM"));
    const bool loopEnabled =
        xmlState->getBoolAttribute("standaloneLoopEnabled", false);
    const double loopStart =
        xmlState->getDoubleAttribute("standaloneLoopStart", 0.0);
    const double loopEnd =
        xmlState->getDoubleAttribute("standaloneLoopEnd", 16.0);
    if (loopEnd > loopStart)
      clockManager.setLoopRange(loopStart, loopEnd);
    clockManager.setLoopEnabled(loopEnabled);
    if (builtInSynth != nullptr) {
      builtInSynth->loadState(xmlState);
    }
  }

  // Restore APVTS Macros
  auto *apvtsWrapper = xmlState->getChildByName("APVTS");
  if (apvtsWrapper != nullptr && apvtsWrapper->getNumChildElements() > 0) {
    auto *apvtsXml = apvtsWrapper->getChildElement(0);
    if (apvtsXml->hasTagName(apvts.state.getType())) {
      apvts.replaceState(juce::ValueTree::fromXml(*apvtsXml));
    }
  }

  // Restore learned CC bindings.
  loadMacroLearnedCC(*xmlState);

  // Restore bipolar flags (only if the patch explicitly saved them; otherwise
  // keep the constructor defaults so old patches stay all-unipolar).
  if (xmlState->hasAttribute("macroBipolarMask")) {
    auto bipolarMask =
        (uint32_t)xmlState->getIntAttribute("macroBipolarMask", 0);
    for (int i = 0; i < 32; ++i) {
      if (macroParams[(size_t)i] != nullptr)
        macroParams[(size_t)i]->setBipolar((bipolarMask >> i) & 1u);
    }
  }

  // Restore Tuning first so nodes load with the correct tuning active
  restoreTuningFromXml(xmlState);

  // Restore Graph State (never call updateHostDisplay or rebuildCanvas under graphLock)
  auto *graphXml = xmlState->getChildByName("Graph");
  if (graphXml != nullptr) {
    {
      const juce::ScopedLock sl(graphLock);
      // Harvest any sounding notes before graphEngine.loadState clears nodes.
      for (auto *outNode : graphEngine.getMidiOutNodes()) {
        auto drained = outNode->drainPlayingNotes();
        orphanedPlayingNotes.insert(orphanedPlayingNotes.end(), drained.begin(),
                                    drained.end());
      }

      graphEngine.loadState(graphXml, noteExpressionManager, clockManager,
                            macros);

      // Propagate current bipolar flags to all loaded nodes
      uint32_t bipolarMask = computeBipolarMask();
      for (const auto &node : graphEngine.getNodes()) {
        node->macroBipolarMask.store(bipolarMask, std::memory_order_relaxed);
        node->onMappingChanged = [this]() { updateMacroNames(); };
      }

      // Push tuning to freshly loaded nodes (QuantizerNode preserves inline custom masks)
      pushTuningToNodes();
    }

    updateMacroNames();
    editorNeedsRebuild.store(true, std::memory_order_release);
    editorNeedsPatchRefresh.store(true, std::memory_order_release);
  }

  // Restore Metadata
  auto *metaXml = xmlState->getChildByName("Metadata");
  if (metaXml != nullptr) {
    currentPatchMetadata.name = metaXml->getStringAttribute("name");
    currentPatchMetadata.author = metaXml->getStringAttribute("author");
    currentPatchMetadata.description =
        metaXml->getStringAttribute("description");
    currentPatchMetadata.tags = metaXml->getStringAttribute("tags");
    currentPatchMetadata.category = metaXml->getStringAttribute("category");
    currentPatchMetadata.created = metaXml->getStringAttribute("created");
    currentPatchMetadata.modified = metaXml->getStringAttribute("modified");
  } else {
    currentPatchMetadata = PatchMetadata();
  }
}

void ArpsEuclidyaProcessor::restoreTuningFromXml(juce::XmlElement *xmlState) {
  clearActiveTuning();
  auto *tuningXml = xmlState->getChildByName("Tuning");
  if (tuningXml == nullptr) {
    return;
  }

  juce::String sclRel = tuningXml->getStringAttribute("scl");
  juce::String kbmRel = tuningXml->getStringAttribute("kbm");
  if (sclRel.isEmpty()) {
    return;
  }

  juce::File tuningDir =
      AppSettings::getInstance().getResolvedTuningLibraryDir();
  juce::File sclFile = tuningDir.getChildFile(sclRel);
  juce::File kbmFile =
      kbmRel.isNotEmpty() ? tuningDir.getChildFile(kbmRel) : juce::File{};
  if (sclFile.existsAsFile()) {
    setActiveTuning(sclFile, kbmFile, /*rebuildUI=*/false);
  } else {
    DBG("PluginProcessor: tuning file not found: " + sclFile.getFullPathName());
  }
}

void ArpsEuclidyaProcessor::upgradePatch(juce::XmlElement *xml,
                                         int fromVersion) {
  // Incremental upgrades
  for (int v = fromVersion; v < CURRENT_PATCH_VERSION; ++v) {
    if (v == 1) {
      // Example migration for v1 to v2
      // v1 patches have no metadata. We just let loadFromXml fill an empty
      // PatchMetadata. But we update the version attribute.
    }
  }
  xml->setAttribute("version", CURRENT_PATCH_VERSION);
}

ArpsEuclidyaEditor *ArpsEuclidyaProcessor::getEditor() {
  return dynamic_cast<ArpsEuclidyaEditor *>(getActiveEditor());
}

class GraphStateUndoAction : public juce::UndoableAction {
 public:
  GraphStateUndoAction(ArpsEuclidyaProcessor &p,
                       std::unique_ptr<juce::XmlElement> before,
                       std::unique_ptr<juce::XmlElement> after)
      : processor(p),
        stateBefore(std::move(before)),
        stateAfter(std::move(after)) {}

  bool perform() override {
    if (isFirstPerform) {
      isFirstPerform = false;
      return true;
    }
    if (stateAfter != nullptr) {
      processor.loadFromXml(stateAfter.get());
      return true;
    }
    return false;
  }

  bool undo() override {
    if (stateBefore != nullptr) {
      processor.loadFromXml(stateBefore.get());
      return true;
    }
    return false;
  }

  int getSizeInUnits() override { return 10; }

 private:
  ArpsEuclidyaProcessor &processor;
  std::unique_ptr<juce::XmlElement> stateBefore;
  std::unique_ptr<juce::XmlElement> stateAfter;
  bool isFirstPerform = true;
};

void ArpsEuclidyaProcessor::performGraphMutation(
    std::function<void()> mutation) {
  auto before = captureState();
  mutation();
  auto after = captureState();
  undoManager.perform(
      new GraphStateUndoAction(*this, std::move(before), std::move(after)));
}

std::unique_ptr<juce::XmlElement> ArpsEuclidyaProcessor::captureState() {
  auto xmlRoot = std::make_unique<juce::XmlElement>("ArpsEuclidyaState");
  StateWriteOptions opts;
  opts.updateMetadataTimestamps = false;
  writeStateToXml(*xmlRoot, opts);
  return xmlRoot;
}

void ArpsEuclidyaProcessor::addNodeInternal(
    const std::shared_ptr<GraphNode> &node) {
  node->onMappingChanged = [this]() { updateMacroNames(); };
  node->macroBipolarMask.store(computeBipolarMask(), std::memory_order_relaxed);
  graphEngine.addNode(node);

  const TuningTable *ptr = activeTuning.isIdentity() ? nullptr : &activeTuning;
  if (auto *qn = dynamic_cast<QuantizerNode *>(node.get())) {
    qn->setActiveTuning(ptr);
  } else if (auto *mo = dynamic_cast<MidiOutNode *>(node.get())) {
    mo->setActiveTuning(ptr);
  }
}

void ArpsEuclidyaProcessor::removeNodeInternal(GraphNode *node) {
  if (auto *mo = dynamic_cast<MidiOutNode *>(node)) {
    auto drained = mo->drainPlayingNotes();
    orphanedPlayingNotes.insert(orphanedPlayingNotes.end(), drained.begin(),
                                drained.end());
  }
  graphEngine.removeNode(node);
}

void ArpsEuclidyaProcessor::addNode(const std::shared_ptr<GraphNode> &node) {
  performGraphMutation([this, node]() {
    const juce::ScopedLock sl(graphLock);
    addNodeInternal(node);
  });
  updateMacroNames();
}

void ArpsEuclidyaProcessor::toggleMacroBipolar(int index) {
  if (index < 0 || index >= 32 || macroParams[(size_t)index] == nullptr)
    return;
  macroParams[(size_t)index]->toggleBipolar();
  bool isBipolar = macroParams[(size_t)index]->isBipolar();
  uint32_t bit = 1u << index;

  {
    const juce::ScopedLock sl(graphLock);
    for (const auto &node : graphEngine.getNodes()) {
      if (isBipolar)
        node->macroBipolarMask.fetch_or(bit, std::memory_order_relaxed);
      else
        node->macroBipolarMask.fetch_and(~bit, std::memory_order_relaxed);
    }
  }
  macrosDirty.store(true);
  graphNeedsRecalculate.store(true, std::memory_order_release);
}

bool ArpsEuclidyaProcessor::getMacroBipolar(int index) const {
  if (index < 0 || index >= 32 || macroParams[(size_t)index] == nullptr)
    return false;
  return macroParams[(size_t)index]->isBipolar();
}

void ArpsEuclidyaProcessor::removeNode(GraphNode *node) {
  performGraphMutation([this, node]() {
    const juce::ScopedLock sl(graphLock);
    removeNodeInternal(node);
  });
  updateMacroNames();
}

void ArpsEuclidyaProcessor::updateMacroNames() {
  // Count how many parameters map to each macro index (0-31) under lock,
  // then release graphLock before calling updateHostDisplay().
  std::array<int, 32> mappingCount = {};
  std::array<juce::String, 32> mappingNames;

  {
    const juce::ScopedLock sl(graphLock);
    const auto &nodes = graphEngine.getNodes();
    for (const auto &node : nodes) {
      for (auto *param : node->getMacroParams()) {
        for (const auto &binding : param->bindings) {
          int idx = binding.macroIndex;
          if (idx >= 0 && idx < 32) {
            mappingCount[(size_t)idx]++;
            if (mappingCount[(size_t)idx] == 1) {
              mappingNames[(size_t)idx] = param->name;
            }
          }
        }
      }
    }
  }

  bool namesChanged = false;

  // Update each MacroParameter's display name
  for (size_t i = 0; i < 32; ++i) {
    if (macroParams[i] == nullptr) {
      continue;
    }

    juce::String oldName = macroParams[i]->getName(1024);

    if (mappingCount[i] == 0) {
      macroParams[i]->clearMapping();
    } else if (mappingCount[i] == 1) {
      macroParams[i]->setMappingName(mappingNames[i]);
    } else {
      macroParams[i]->setMappingName("MULTIPLE");
    }

    // Check if the resulting name is different
    if (macroParams[i]->getName(1024) != oldName) {
      namesChanged = true;
    }
  }
  macrosDirty = true;

  if (namesChanged) {
    // Notify the DAW host to rescan parameter metadata (CLAP/VST3 support)
    auto details =
        juce::AudioProcessorListener::ChangeDetails().withParameterInfoChanged(
            true);
    updateHostDisplay(details);
  }
}

void ArpsEuclidyaProcessor::parameterChanged(const juce::String &parameterID,
                                             float newValue) {
  juce::ignoreUnused(parameterID, newValue);
  graphNeedsRecalculate = true;
}

bool ArpsEuclidyaProcessor::supportsNoteExpressions() { return true; }

bool ArpsEuclidyaProcessor::supportsNoteDialectClap(bool isInput) {
  juce::ignoreUnused(isInput);
  return true;
}

bool ArpsEuclidyaProcessor::prefersNoteDialectClap(bool isInput) {
  juce::ignoreUnused(isInput);
  return true;
}

bool ArpsEuclidyaProcessor::supportsDirectEvent(uint16_t space_id,
                                                uint16_t type) {
  if (space_id == CLAP_CORE_EVENT_SPACE_ID) {
    switch (type) {
      case CLAP_EVENT_NOTE_ON:
      case CLAP_EVENT_NOTE_OFF:
      case CLAP_EVENT_NOTE_EXPRESSION:
      case CLAP_EVENT_MIDI:
      case CLAP_EVENT_MIDI_SYSEX:
        return true;
      default:
        break;
    }
  }
  return false;
}

void ArpsEuclidyaProcessor::handleDirectEvent(const clap_event_header_t *event,
                                              int sampleOffset) {
  if (!isClapProtocol.exchange(true)) {
    // Log immediately when protocol is detected
    logMidiEvent(25, 1, 0, 0.0f);
  }
  juce::ignoreUnused(sampleOffset);
  if (event->space_id == CLAP_CORE_EVENT_SPACE_ID) {
    switch (event->type) {
      case CLAP_EVENT_NOTE_ON: {
        handleNoteOnEvent(reinterpret_cast<const clap_event_note_t *>(event));
        break;
      }
      case CLAP_EVENT_NOTE_OFF: {
        handleNoteOffEvent(reinterpret_cast<const clap_event_note_t *>(event));
        break;
      }
      case CLAP_EVENT_NOTE_EXPRESSION: {
        handleNoteExpressionEvent(
            reinterpret_cast<const clap_event_note_expression_t *>(event));
        break;
      }
      case CLAP_EVENT_PARAM_VALUE: {
        const auto *v =
            reinterpret_cast<const clap_event_param_value_t *>(event);
        const auto &params = getParameters();
        const int index = static_cast<int>(v->param_id);
        if (index >= 0 && index < params.size()) {
          params[index]->setValueNotifyingHost(static_cast<float>(v->value));
        }
        break;
      }
      case CLAP_EVENT_MIDI: {
        const auto *midiEvent =
            reinterpret_cast<const clap_event_midi_t *>(event);
        juce::MidiMessage msg(midiEvent->data[0], midiEvent->data[1],
                              midiEvent->data[2]);
        if (!interceptMacroCCMessage(msg)) {
          noteExpressionManager.handleMidiMessage(msg);
        }
        break;
      }
      case CLAP_EVENT_MIDI_SYSEX: {
        break;
      }
      default:
        break;
    }
  }
}

void ArpsEuclidyaProcessor::addOutboundEventsToQueue(
    const clap_output_events *out_events, const juce::MidiBuffer &midiBuffer,
    int sampleOffset) {
  if (!out_events || !out_events->try_push)
    return;

  if (!isClapProtocol.exchange(true)) {
    // Protocol detected via outbound queue call
    logMidiEvent(25, 2, 0, 0.0f);
  }

  // 1. Push native CLAP events collected during processBlock.
  // Sort so that at equal timestamps: NoteOff < NoteOn < NoteExpression.
  // For MIDI the MidiBuffer handles ordering (pitch bend before NoteOn).
  // For CLAP, hosts match expressions to notes by note_id — the NoteOn must
  // be processed before the expression so the host knows the note exists.
  std::stable_sort(outboundClapEvents.begin(), outboundClapEvents.end(),
                   [](const OutboundClapEvent &a, const OutboundClapEvent &b) {
                     if (a.sampleOffset != b.sampleOffset)
                       return a.sampleOffset < b.sampleOffset;
                     auto priority = [](const OutboundClapEvent &e) -> int {
                       if (e.type == OutboundClapEvent::Type::NoteOff)
                         return 0;
                       if (e.type == OutboundClapEvent::Type::NoteOn)
                         return 1;
                       return 2;  // NoteExpression, CC
                     };
                     return priority(a) < priority(b);
                   });

  for (const auto &evt : outboundClapEvents) {
    if (evt.type == OutboundClapEvent::Type::NoteOn) {
      clap_event_note clapEvt{};
      clapEvt.header.size = sizeof(clap_event_note);
      clapEvt.header.type = CLAP_EVENT_NOTE_ON;
      clapEvt.header.time =
          static_cast<uint32_t>(evt.sampleOffset + sampleOffset);
      clapEvt.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
      clapEvt.header.flags = 0;
      clapEvt.port_index = 0;
      clapEvt.channel = (int16_t)evt.channel;
      clapEvt.key = (int16_t)evt.noteNumber;
      clapEvt.velocity = (double)evt.value;
      clapEvt.note_id = evt.noteID;
      logMidiEvent(20, evt.channel, evt.noteNumber, evt.value);
      out_events->try_push(out_events, &clapEvt.header);
    } else if (evt.type == OutboundClapEvent::Type::NoteOff) {
      clap_event_note clapEvt{};
      clapEvt.header.size = sizeof(clap_event_note);
      clapEvt.header.type = CLAP_EVENT_NOTE_OFF;
      clapEvt.header.time =
          static_cast<uint32_t>(evt.sampleOffset + sampleOffset);
      clapEvt.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
      clapEvt.header.flags = 0;
      clapEvt.port_index = 0;
      clapEvt.channel = (int16_t)evt.channel;
      clapEvt.key = (int16_t)evt.noteNumber;
      clapEvt.velocity = (double)evt.value;
      clapEvt.note_id = evt.noteID;
      logMidiEvent(21, evt.channel, evt.noteNumber, 0.0f);
      out_events->try_push(out_events, &clapEvt.header);
    } else if (evt.type == OutboundClapEvent::Type::NoteExpression) {
      clap_event_note_expression clapEvt{};
      clapEvt.header.size = sizeof(clap_event_note_expression);
      clapEvt.header.type = CLAP_EVENT_NOTE_EXPRESSION;
      clapEvt.header.time =
          static_cast<uint32_t>(evt.sampleOffset + sampleOffset);
      clapEvt.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
      clapEvt.header.flags = 0;
      clapEvt.port_index = 0;
      clapEvt.channel = (int16_t)evt.channel;
      clapEvt.key = (int16_t)evt.noteNumber;
      clapEvt.note_id = evt.noteID;
      clapEvt.value = (double)evt.value;

      switch (evt.expressionType) {
        case NoteExpressionType::Volume:
          clapEvt.expression_id = CLAP_NOTE_EXPRESSION_VOLUME;
          break;
        case NoteExpressionType::Pressure:
          clapEvt.expression_id = CLAP_NOTE_EXPRESSION_PRESSURE;
          break;
        case NoteExpressionType::Tuning:
          clapEvt.expression_id = CLAP_NOTE_EXPRESSION_TUNING;
          // Log: d1 = noteNumber, d2 = tuning value in semitones
          logMidiEvent(22, evt.channel, evt.noteNumber, evt.value);
          break;
        case NoteExpressionType::Brightness:
          clapEvt.expression_id = CLAP_NOTE_EXPRESSION_BRIGHTNESS;
          break;
      }
      out_events->try_push(out_events, &clapEvt.header);
    } else if (evt.type == OutboundClapEvent::Type::CC) {
      clap_event_midi clapEvt{};
      clapEvt.header.size = sizeof(clap_event_midi);
      clapEvt.header.type = CLAP_EVENT_MIDI;
      clapEvt.header.time =
          static_cast<uint32_t>(evt.sampleOffset + sampleOffset);
      clapEvt.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
      clapEvt.header.flags = 0;
      clapEvt.port_index = 0;
      // 3-byte MIDI CC: status byte, CC number, value
      clapEvt.data[0] = static_cast<uint8_t>(0xB0 | (evt.channel & 0x0F));
      clapEvt.data[1] = static_cast<uint8_t>(evt.noteNumber & 0x7F);
      clapEvt.data[2] = static_cast<uint8_t>((int)evt.value & 0x7F);
      out_events->try_push(out_events, &clapEvt.header);
    }
  }

  // 2. Interleave any remaining MIDI events from the buffer into the CLAP
  // output queue
  for (auto meta : midiBuffer) {
    auto msg = meta.getMessage();
    if (msg.getRawDataSize() <= 3) {
      clap_event_midi evt{};
      evt.header.size = sizeof(clap_event_midi);
      evt.header.type = CLAP_EVENT_MIDI;
      evt.header.time =
          static_cast<uint32_t>(meta.samplePosition + sampleOffset);
      evt.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
      evt.header.flags = 0;
      evt.port_index = 0;
      std::memcpy(&evt.data, msg.getRawData(), (size_t)msg.getRawDataSize());
      out_events->try_push(out_events,
                           reinterpret_cast<const clap_event_header *>(&evt));
    }
  }
}

bool ArpsEuclidyaProcessor::interceptMacroCCMessage(
    const juce::MidiMessage &msg) {
  if (!msg.isController()) {
    return false;
  }

  const int ccNum = msg.getControllerNumber();
  const int ccCh = msg.getChannel();
  const int learnIdx = learnMacroIndex.load();
  bool consumed = false;

  // MIDI learn: capture this CC to the armed macro.
  if (learnIdx >= 0 && macroParams[(size_t)learnIdx] != nullptr) {
    macroParams[(size_t)learnIdx]->learnedCC.store(ccNum,
                                                   std::memory_order_relaxed);
    macroParams[(size_t)learnIdx]->learnedChannel.store(
        ccCh, std::memory_order_relaxed);
    learnMacroIndex.store(-1);
    macrosDirty.store(true);
    consumed = true;
  }

  // CC-to-macro routing: drive ALL macros bound to this CC+channel.
  for (int i = 0; i < 32; ++i) {
    auto *mp = macroParams[(size_t)i];
    if (mp != nullptr &&
        mp->learnedCC.load(std::memory_order_relaxed) == ccNum &&
        mp->learnedChannel.load(std::memory_order_relaxed) == ccCh) {
      const float norm = static_cast<float>(msg.getControllerValue()) / 127.0f;
      macros[(size_t)i]->store(norm, std::memory_order_relaxed);
      pendingLearnedMacroValues[(size_t)i].store(norm,
                                                 std::memory_order_relaxed);
      graphNeedsRecalculate.store(true, std::memory_order_release);
      consumed = true;
    }
  }

  return consumed;
}

void ArpsEuclidyaProcessor::interceptMacroCC(juce::MidiBuffer &midiMessages) {
  juce::MidiBuffer passthrough;

  for (const auto metadata : midiMessages) {
    const auto msg = metadata.getMessage();
    if (!interceptMacroCCMessage(msg)) {
      passthrough.addEvent(msg, metadata.samplePosition);
    }
  }

  midiMessages.swapWith(passthrough);
}

void ArpsEuclidyaProcessor::saveMacroLearnedCC(
    juce::XmlElement &xmlRoot) const {
  auto *el = xmlRoot.createNewChildElement("MacroLearnedCC");
  for (int i = 0; i < 32; ++i) {
    const auto *mp = macroParams[(size_t)i];
    if (mp != nullptr && mp->hasLearnedCC()) {
      el->setAttribute("cc" + juce::String(i),
                       mp->learnedCC.load(std::memory_order_relaxed));
      el->setAttribute("ch" + juce::String(i),
                       mp->learnedChannel.load(std::memory_order_relaxed));
    }
  }
}

void ArpsEuclidyaProcessor::loadMacroLearnedCC(
    const juce::XmlElement &xmlRoot) {
  // Clear all first so a patch with no MacroLearnedCC element starts clean.
  for (int i = 0; i < 32; ++i) {
    if (macroParams[(size_t)i] != nullptr) {
      macroParams[(size_t)i]->clearLearnedCC();
    }
  }
  const auto *el = xmlRoot.getChildByName("MacroLearnedCC");
  if (el == nullptr) {
    return;
  }
  for (int i = 0; i < 32; ++i) {
    juce::String ccKey = "cc" + juce::String(i);
    if (el->hasAttribute(ccKey)) {
      const int cc = el->getIntAttribute(ccKey, -1);
      const int ch = el->getIntAttribute("ch" + juce::String(i), 1);
      if (macroParams[(size_t)i] != nullptr && cc >= 0) {
        macroParams[(size_t)i]->learnedCC.store(cc, std::memory_order_relaxed);
        macroParams[(size_t)i]->learnedChannel.store(ch,
                                                     std::memory_order_relaxed);
      }
    }
  }
}

// This creates new instances of the plugin
juce::AudioProcessor *JUCE_CALLTYPE createPluginFilter() {
  return new ArpsEuclidyaProcessor();
}
