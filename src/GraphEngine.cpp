#include "GraphEngine.h"

#include <algorithm>
#include <queue>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include "MidiOutNode/MidiOutNode.h"
#include "QuantizerNode/QuantizerNode.h"

namespace {
bool gridRectsOverlap(int x1, int y1, int w1, int h1, int x2, int y2, int w2,
                      int h2) {
  return (x1 < x2 + w2) && (x1 + w1 > x2) && (y1 < y2 + h2) && (y1 + h1 > y2);
}
}  // namespace

void GraphEngine::wireNodeCallbacks(const std::shared_ptr<GraphNode> &node) {
  if (onGraphDirtied) {
    auto callback = onGraphDirtied;
    GraphNode *rawPtr = node.get();
    node->onNodeDirtied = [rawPtr, callback]() {
      rawPtr->isDirty = true;
      callback();
    };
  }
}

void GraphEngine::addNode(const std::shared_ptr<GraphNode> &node) {
  if (macrosPtr != nullptr) {
    node->macros = *macrosPtr;
  }
  wireNodeCallbacks(node);
  nodes.push_back(node);
}

std::vector<MidiOutNode *> GraphEngine::getMidiOutNodes() const {
  return getNodesOfType<MidiOutNode>();
}

std::vector<QuantizerNode *> GraphEngine::getQuantizerNodes() const {
  return getNodesOfType<QuantizerNode>();
}

void GraphEngine::removeNode(GraphNode *node) {
  // First, remove all connections involving this node
  for (auto &n : nodes) {
    if (n.get() == node) {
      // Before clearing our own connections, tell the targets to clear their
      // cached inputs from us and re-evaluate downstream.
      for (const auto &[outPort, connVec] : n->getConnections()) {
        for (const auto &conn : connVec) {
          conn.targetNode->clearInputSequence(conn.targetInputPort);
          conn.targetNode->isDirty.store(true);
        }
      }
      n->clearConnections();
    } else {
      // Remove connections that point to the deleted node
      n->removeAllConnectionsTo(node);
    }
  }

  // Remove the node itself
  auto it = std::remove_if(
      nodes.begin(), nodes.end(),
      [node](const std::shared_ptr<GraphNode> &n) { return n.get() == node; });
  if (it != nodes.end()) {
    nodes.erase(it, nodes.end());
  }

  if (onTopologyChanged) {
    onTopologyChanged();
  }
  recalculate();
}

bool GraphEngine::isAreaOccupied(int gridX, int gridY, int gridW, int gridH,
                                 GraphNode *ignoreNode) const {
  for (const auto &node : nodes) {
    if (node.get() == ignoreNode) {
      continue;
    }

    if (gridRectsOverlap(gridX, gridY, gridW, gridH, node->gridX, node->gridY,
                         node->getGridWidth(), node->getGridHeight())) {
      return true;
    }
  }
  return false;
}

bool GraphEngine::isAreaOccupied(
    int gridX, int gridY, int gridW, int gridH,
    const std::unordered_set<GraphNode *> &ignoreSet) const {
  for (const auto &node : nodes) {
    if (ignoreSet.count(node.get()) > 0) {
      continue;
    }
    if (gridRectsOverlap(gridX, gridY, gridW, gridH, node->gridX, node->gridY,
                         node->getGridWidth(), node->getGridHeight())) {
      return true;
    }
  }
  return false;
}

bool GraphEngine::isUnfoldFootprintClear(const GraphNode *node) const {
  auto e = node->getLayout().unfoldExtents;
  int x = node->gridX - e.left;
  int y = node->gridY - e.up;
  int w = node->getGridWidth() + e.left + e.right;
  int h = node->getGridHeight() + e.up + e.down;
  for (const auto &other : nodes) {
    if (other.get() == node || !other->isUnfoldedRuntime) {
      continue;
    }
    if (gridRectsOverlap(x, y, w, h, other->gridX, other->gridY,
                         other->getGridWidth(), other->getGridHeight())) {
      return false;
    }
  }
  return true;
}

juce::Point<int> GraphEngine::findClosestFreeSpot(
    int startX, int startY, int gridW, int gridH, GraphNode *ignoreNode,
    juce::Point<int> preferredPoint) const {
  if (!isAreaOccupied(startX, startY, gridW, gridH, ignoreNode)) {
    return {startX, startY};
  }

  auto getDistSq = [](int x1, int y1, int x2, int y2) {
    long long dx = x1 - x2;
    long long dy = y1 - y2;
    return dx * dx + dy * dy;
  };

  // Expanding square ring search
  for (int radius = 1; radius < 50; ++radius) {
    std::vector<juce::Point<int>> candidates;

    // Helper to check and add candidate
    auto addIfFree = [&](int x, int y) {
      if (!isAreaOccupied(x, y, gridW, gridH, ignoreNode)) {
        candidates.push_back({x, y});
      }
    };

    // Top and Bottom rows
    for (int x = startX - radius; x <= startX + radius; ++x) {
      addIfFree(x, startY - radius);
      addIfFree(x, startY + radius);
    }
    // Left and Right columns (excluding corners)
    for (int y = startY - radius + 1; y < startY + radius; ++y) {
      addIfFree(startX - radius, y);
      addIfFree(startX + radius, y);
    }

    if (!candidates.empty()) {
      // Sort candidates by distance to target point, then by distance to
      // preferred point
      std::sort(candidates.begin(), candidates.end(),
                [&](const juce::Point<int> &a, const juce::Point<int> &b) {
                  auto dTargetA = getDistSq(a.x, a.y, startX, startY);
                  auto dTargetB = getDistSq(b.x, b.y, startX, startY);

                  if (dTargetA != dTargetB) {
                    return dTargetA < dTargetB;
                  }

                  if (preferredPoint.x != -1) {
                    auto dPrefA =
                        getDistSq(a.x, a.y, preferredPoint.x, preferredPoint.y);
                    auto dPrefB =
                        getDistSq(b.x, b.y, preferredPoint.x, preferredPoint.y);
                    return dPrefA < dPrefB;
                  }

                  return false;
                });

      return candidates[0];
    }
  }

  return {startX, startY};
}

int GraphEngine::getNextFreeMacro() const {
  std::set<int> usedMacros;
  for (const auto &node : nodes) {
    for (auto *param : node->getMacroParams()) {
      for (const auto &binding : param->bindings) {
        usedMacros.insert(binding.macroIndex);
      }
    }
  }

  for (int i = 0; i < 32; ++i) {
    if (usedMacros.find(i) == usedMacros.end()) {
      return i;
    }
  }

  return -1;
}

GraphNode::PortType GraphEngine::resolveNodeAgnosticType(
    GraphNode *node, std::unordered_set<GraphNode *> &visited) const {
  if (node == nullptr || !visited.insert(node).second) {
    return GraphNode::PortType::Agnostic;
  }

  // Check outgoing connections from any agnostic output port of this node.
  for (const auto &[outPort, connVec] : node->getConnections()) {
    if (node->getOutputPortType(outPort) != GraphNode::PortType::Agnostic) {
      continue;
    }
    for (const auto &conn : connVec) {
      auto tType = conn.targetNode->getInputPortType(conn.targetInputPort);
      if (tType != GraphNode::PortType::Agnostic) {
        return tType;
      }
      auto resolved = resolveNodeAgnosticType(conn.targetNode, visited);
      if (resolved != GraphNode::PortType::Agnostic) {
        return resolved;
      }
    }
  }

  // Check incoming connections into any agnostic input port of this node.
  for (const auto &n : nodes) {
    for (const auto &[outPort, connVec] : n->getConnections()) {
      for (const auto &conn : connVec) {
        if (conn.targetNode != node) {
          continue;
        }
        if (node->getInputPortType(conn.targetInputPort) !=
            GraphNode::PortType::Agnostic) {
          continue;
        }
        auto sType = n->getOutputPortType(outPort);
        if (sType != GraphNode::PortType::Agnostic) {
          return sType;
        }
        auto resolved = resolveNodeAgnosticType(n.get(), visited);
        if (resolved != GraphNode::PortType::Agnostic) {
          return resolved;
        }
      }
    }
  }

  return GraphNode::PortType::Agnostic;
}

GraphNode::PortType GraphEngine::getEffectiveOutputPortType(GraphNode *node,
                                                            int port) const {
  auto declared = node->getOutputPortType(port);
  if (declared != GraphNode::PortType::Agnostic)
    return declared;
  std::unordered_set<GraphNode *> visited;
  return resolveNodeAgnosticType(node, visited);
}

GraphNode::PortType GraphEngine::getEffectiveInputPortType(GraphNode *node,
                                                           int port) const {
  auto declared = node->getInputPortType(port);
  if (declared != GraphNode::PortType::Agnostic)
    return declared;
  std::unordered_set<GraphNode *> visited;
  return resolveNodeAgnosticType(node, visited);
}

bool GraphEngine::checkPortTypeCompatibility(GraphNode *source, int outPort,
                                             GraphNode *target,
                                             int inPort) const {
  auto srcType = getEffectiveOutputPortType(source, outPort);
  auto dstType = getEffectiveInputPortType(target, inPort);
  if (srcType == GraphNode::PortType::Agnostic ||
      dstType == GraphNode::PortType::Agnostic)
    return true;
  return srcType == dstType;
}

bool GraphEngine::addExplicitConnection(GraphNode *source, int outPort,

                                        GraphNode *target, int inPort) {
  if (source == nullptr || target == nullptr) {
    return false;
  }
  if (source == target) {
    return false;
  }

  // Cycle detection: would adding source→target create a cycle?
  if (wouldCreateCycle(source, target)) {
    return false;
  }

  // Check port bounds
  if (outPort < 0 || outPort >= source->getNumOutputPorts()) {
    return false;
  }
  if (inPort < 0 || inPort >= target->getNumInputPorts()) {
    return false;
  }

  // Port type compatibility (Notes ↔ CC mismatch rejected; Agnostic accepts
  // all)
  if (!checkPortTypeCompatibility(source, outPort, target, inPort)) {
    return false;
  }

  // Remove any existing connection to this specific input port
  // (an input port can only have one source)
  for (auto &n : nodes) {
    n->removeConnectionTo(target, inPort);
  }

  source->addConnection(outPort, target, inPort);
  target->setInputSequence(inPort, source->getOutputSequence(outPort));
  target->isDirty.store(true);
  if (onTopologyChanged) {
    onTopologyChanged();
  }
  recalculate();
  return true;
}

void GraphEngine::removeConnection(GraphNode *source, int outPort,
                                   GraphNode *target, int inPort) {
  if (source == nullptr) {
    return;
  }

  auto it = source->getConnections().find(outPort);
  if (it != source->getConnections().end()) {
    auto sizeBefore = it->second.size();
    source->removeConnectionTo(target, inPort);

    // We need to re-find it because removeConnectionTo doesn't return size
    auto itAfter = source->getConnections().find(outPort);
    if (itAfter != source->getConnections().end() &&
        itAfter->second.size() < sizeBefore && target != nullptr) {
      target->clearInputSequence(inPort);
      target->isDirty = true;
      if (onTopologyChanged) {
        onTopologyChanged();
      }
      recalculate();
    }
  }
}

bool GraphEngine::isInputPortOccupied(GraphNode *targetNode, int inPort) const {
  for (const auto &n : nodes) {
    for (const auto &[port, connVec] : n->getConnections()) {
      for (const auto &conn : connVec) {
        if (conn.targetNode == targetNode && conn.targetInputPort == inPort) {
          return true;
        }
      }
    }
  }
  return false;
}

bool GraphEngine::isOutputPortOccupied(GraphNode *node, int portIndex) {
  const auto &conns = node->getConnections();
  auto it = conns.find(portIndex);
  if (it != conns.end()) {
    return !it->second.empty();
  }
  return false;
}

bool GraphEngine::wouldCreateCycle(GraphNode *source, GraphNode *target) const {
  // If target can reach source via existing connections, adding source→target
  // would create a cycle
  return isReachable(target, source);
}

bool GraphEngine::isReachable(GraphNode *from, GraphNode *to) {
  if (from == to) {
    return true;
  }

  std::unordered_set<GraphNode *> visited;
  std::queue<GraphNode *> queue;
  queue.push(from);
  visited.insert(from);

  while (!queue.empty()) {
    GraphNode *current = queue.front();
    queue.pop();

    for (const auto &[port, connVec] : current->getConnections()) {
      for (const auto &conn : connVec) {
        if (conn.targetNode == to) {
          return true;
        }
        if (visited.find(conn.targetNode) == visited.end()) {
          visited.insert(conn.targetNode);
          queue.push(conn.targetNode);
        }
      }
    }
  }

  return false;
}

std::vector<GraphNode *> GraphEngine::topologicalSort() const {
  // Kahn's algorithm
  std::unordered_map<GraphNode *, int> inDegree;
  for (const auto &node : nodes) {
    if (inDegree.find(node.get()) == inDegree.end()) {
      inDegree[node.get()] = 0;
    }
  }

  // Count incoming edges
  for (const auto &node : nodes) {
    for (const auto &[port, connVec] : node->getConnections()) {
      for (const auto &conn : connVec) {
        inDegree[conn.targetNode]++;
      }
    }
  }

  // Start with nodes that have no incoming edges
  std::queue<GraphNode *> queue;
  for (const auto &node : nodes) {
    if (inDegree[node.get()] == 0) {
      queue.push(node.get());
    }
  }

  std::vector<GraphNode *> sorted;
  while (!queue.empty()) {
    GraphNode *current = queue.front();
    queue.pop();
    sorted.push_back(current);

    for (const auto &[port, connVec] : current->getConnections()) {
      for (const auto &conn : connVec) {
        inDegree[conn.targetNode]--;
        if (inDegree[conn.targetNode] == 0) {
          queue.push(conn.targetNode);
        }
      }
    }
  }

  return sorted;
}

void GraphEngine::recalculate() {
  auto sorted = topologicalSort();

  for (GraphNode *node : sorted) {
    if (!node->isDirty.exchange(false))
      continue;

    if (node->bypassed) {
      for (int p = 0; p < node->getNumOutputPorts(); ++p) {
        node->setOutputSequence(p, {});
      }
      if (node->getNumInputPorts() > 0 && node->getNumOutputPorts() > 0) {
        node->setOutputSequence(0, node->getInputSequence(0));
      }
    } else {
      node->process();
    }

    // 2. Propagate its outputs forward to targets
    for (const auto &[outPort, connVec] : node->getConnections()) {
      const auto &outSeq = node->getOutputSequence(outPort);
      for (const auto &conn : connVec) {
        conn.targetNode->setInputSequence(conn.targetInputPort, outSeq);
        conn.targetNode->isDirty.store(true);
      }
    }
  }
}

void GraphEngine::saveState(juce::XmlElement *xmlRoot) {
  if (xmlRoot == nullptr) {
    return;
  }

  auto *nodesXml = xmlRoot->createNewChildElement("Nodes");
  for (const auto &node : nodes) {
    auto *nodeXml = nodesXml->createNewChildElement("Node");
    nodeXml->setAttribute("type", node->getName());
    nodeXml->setAttribute("uuid", node->nodeId.toString());
    node->saveBaseState(nodeXml);
    node->saveNodeState(nodeXml);
  }

  auto *connectionsXml = xmlRoot->createNewChildElement("Connections");
  for (const auto &node : nodes) {
    for (const auto &connList : node->getConnections()) {
      int outPort = connList.first;
      for (const auto &conn : connList.second) {
        auto *connXml = connectionsXml->createNewChildElement("Connection");
        connXml->setAttribute("sourceUuid", node->nodeId.toString());
        connXml->setAttribute("sourcePort", outPort);
        connXml->setAttribute("targetUuid", conn.targetNode->nodeId.toString());
        connXml->setAttribute("targetPort", conn.targetInputPort);
      }
    }
  }
}

#include "NodeFactory.h"

void GraphEngine::loadState(juce::XmlElement *xmlRoot,
                            NoteExpressionManager &midiCtx,
                            ClockManager &clockCtx,
                            std::array<std::atomic<float> *, 32> &macros) {
  if (xmlRoot == nullptr) {
    return;
  }

  nodes.clear();

  // Load Nodes (regenerate empty/duplicate UUIDs; map unique raw UUID strings
  // so legacy patches with a single all-zero UUID like Init.euclidya keep their
  // connections intact).
  std::unordered_map<juce::String, GraphNode *> uuidMap;
  std::unordered_set<juce::String> assignedUuids;
  auto *nodesXml = xmlRoot->getChildByName("Nodes");
  if (nodesXml != nullptr) {
    for (auto *nodeXml : nodesXml->getChildIterator()) {
      std::string type = nodeXml->getStringAttribute("type").toStdString();
      auto node = NodeFactory::createNode(type, midiCtx, clockCtx);
      if (node) {
        const juce::String rawUuid = nodeXml->getStringAttribute("uuid");
        juce::Uuid parsedUuid(rawUuid);
        const bool rawUnique =
            rawUuid.isNotEmpty() && uuidMap.count(rawUuid) == 0;
        if (parsedUuid.isNull() ||
            assignedUuids.count(parsedUuid.toString()) > 0) {
          parsedUuid = juce::Uuid();
        }
        node->nodeId = parsedUuid;
        assignedUuids.insert(node->nodeId.toString());
        node->loadBaseState(nodeXml);
        node->loadNodeState(nodeXml);
        if (rawUnique) {
          uuidMap[rawUuid] = node.get();
        }
        uuidMap[node->nodeId.toString()] = node.get();
        nodes.push_back(node);
      }
    }
  }

  // Load Connections with structural validation (bounds, self-loop, cycle,
  // single source per input port).
  auto *connectionsXml = xmlRoot->getChildByName("Connections");
  if (connectionsXml != nullptr) {
    for (auto *connXml : connectionsXml->getChildIterator()) {
      juce::String sourceUuidStr = connXml->getStringAttribute("sourceUuid");
      int sourcePort = connXml->getIntAttribute("sourcePort");
      juce::String targetUuidStr = connXml->getStringAttribute("targetUuid");
      int targetPort = connXml->getIntAttribute("targetPort");

      auto srcIt = uuidMap.find(sourceUuidStr);
      auto dstIt = uuidMap.find(targetUuidStr);
      if (srcIt == uuidMap.end() || dstIt == uuidMap.end()) {
        continue;
      }
      GraphNode *src = srcIt->second;
      GraphNode *dst = dstIt->second;
      if (src == dst || sourcePort < 0 ||
          sourcePort >= src->getNumOutputPorts() || targetPort < 0 ||
          targetPort >= dst->getNumInputPorts() ||
          wouldCreateCycle(src, dst)) {
        continue;
      }
      for (auto &n : nodes) {
        n->removeConnectionTo(dst, targetPort);
      }
      src->addConnection(sourcePort, dst, targetPort);
    }
  }

  // Wire callbacks, set macros, and mark dirty
  for (const auto &node : nodes) {
    node->macros = macros;
    wireNodeCallbacks(node);
    node->isDirty = true;
  }
  recalculate();
}
