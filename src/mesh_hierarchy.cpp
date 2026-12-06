// Parent-chain checks for Model::meshes[].parentIndex.
//
// Kept apart from model.cpp because nothing here touches GL, assimp or
// spdlog, so tests/test_mesh_hierarchy.cpp can link the real functions
// without the rest of the app (same idea as model_persistence.cpp).
#include "model.h"

#include <string>
#include <vector>

bool wouldCreateCycle(const Model &m, int childIdx, int parentIdx) {
  const int count = (int)m.meshes.size();
  if (childIdx < 0 || childIdx >= count)
    return false;
  if (parentIdx < 0)
    return false; // "None": no parent, so no cycle
  if (parentIdx >= count)
    return true; // not a real mesh: refuse rather than store a bad index
  if (parentIdx == childIdx)
    return true;

  // Walk UP from the new parent. If we reach the child, the child is
  // already an ancestor of the new parent, so linking them would close
  // a loop. (Walking up from the child, as this used to do, can never
  // find it: the child's own chain doesn't change until after the
  // assignment.)
  int current = parentIdx;
  int steps = 0;
  while (current != -1) {
    if (current < 0 || current >= count)
      return false; // broken chain above here, it can't lead back to child
    if (current == childIdx)
      return true;
    current = m.meshes[current].parentIndex;
    if (++steps > count)
      return true; // the parent's chain already loops: refuse
  }
  return false;
}

std::vector<std::string> sanitizeParentIndices(Model &m) {
  std::vector<std::string> cleared;
  const int count = (int)m.meshes.size();

  // Out-of-range and self parents.
  for (int i = 0; i < count; ++i) {
    int p = m.meshes[i].parentIndex;
    if (p == -1)
      continue;
    if (p < 0 || p >= count || p == i) {
      m.meshes[i].parentIndex = -1;
      cleared.push_back(m.meshes[i].name);
    }
  }

  // Loops. Clearing one mesh's parent breaks the loop for the rest of
  // its members, so later meshes on the same loop stay parented.
  for (int i = 0; i < count; ++i) {
    std::vector<bool> visited(count, false);
    int current = i;
    visited[current] = true;
    int next = m.meshes[current].parentIndex;
    while (next != -1) {
      if (next < 0 || next >= count || visited[next]) {
        m.meshes[i].parentIndex = -1;
        cleared.push_back(m.meshes[i].name);
        break;
      }
      visited[next] = true;
      current = next;
      next = m.meshes[current].parentIndex;
    }
  }
  return cleared;
}
