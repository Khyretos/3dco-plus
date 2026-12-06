#ifndef MESH_IMPORT_UTILS_H
#define MESH_IMPORT_UTILS_H

// Small, pure helpers for bringing outside 3D files into a model:
// name matching, picking the right mesh out of a multi-mesh file, the
// file a part's geometry lives in, and stick defaults. Header-only and
// standard-library-only so tests/test_mesh_import_utils.cpp can test
// them without GL, assimp or ImGui.

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <sstream>
#include <set>
#include <string>
#include <vector>

namespace mesh_import {

// The tilt every bundled model uses for its sticks (20 degrees), in
// radians, the unit Mesh::stick_max is stored in.
constexpr float kDefaultStickMaxRadians = 0.349066f;

// "Left_Ring.obj", "left ring", "LEFT-RING" all become "leftring".
// Lowercase, a trailing ".obj" dropped, then only letters and digits
// kept, so the spelling differences people make when renaming objects
// in Blender (spaces vs underscores, capitals) don't stop a match.
inline std::string normalizeName(const std::string &in) {
  std::string s = in;
  if (s.size() > 4) {
    std::string tail = s.substr(s.size() - 4);
    for (auto &c : tail)
      c = (char)std::tolower((unsigned char)c);
    if (tail == ".obj")
      s.resize(s.size() - 4);
  }
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s)
    if (std::isalnum(c))
      out += (char)std::tolower(c);
  return out;
}

// Lowercase with a trailing ".obj" dropped, punctuation kept. Used for
// a stricter first pass: keyboards have parts like "~_button" and
// "__button" that normalizeName() would both turn into "button".
inline std::string exactKey(const std::string &in) {
  std::string s = in;
  for (auto &c : s)
    c = (char)std::tolower((unsigned char)c);
  if (s.size() > 4 && s.compare(s.size() - 4, 4, ".obj") == 0)
    s.resize(s.size() - 4);
  return s;
}

// True when `name` refers to the same part as a mesh with this file
// name or display name.
inline bool namesMatch(const std::string &name, const std::string &partFilename,
                       const std::string &partName) {
  std::string n = normalizeName(name);
  if (n.empty())
    return false;
  return n == normalizeName(partFilename) || n == normalizeName(partName);
}

// Which of the meshes found in a picked file should replace one part.
// One mesh: that one. Several: the one whose name matches the part's
// file name or display name. Returns -1 when there are several and
// none matches (the caller then refuses rather than guessing), or when
// the file had no meshes.
inline int pickMeshForPart(const std::vector<std::string> &names,
                           const std::string &partFilename,
                           const std::string &partName) {
  if (names.empty())
    return -1;
  if (names.size() == 1)
    return 0;
  // Exact (case-insensitive) names first, then the looser match.
  for (size_t i = 0; i < names.size(); ++i) {
    std::string k = exactKey(names[i]);
    if (!k.empty() && (k == exactKey(partFilename) || k == exactKey(partName)))
      return (int)i;
  }
  for (size_t i = 0; i < names.size(); ++i)
    if (namesMatch(names[i], partFilename, partName))
      return (int)i;
  return -1;
}

// Characters that can't go in a file name on Windows (also covers
// Linux/macOS), plus spaces, replaced with '_'.
inline std::string safeFileStem(const std::string &name) {
  std::string s = name;
  for (char &c : s)
    if (c == ' ' || c == '/' || c == '\\' || c == ':' || c == '*' ||
        c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
      c = '_';
  return s;
}

// The file inside the model folder that holds one part's geometry:
// the file name info.json already lists for it, so a replacement is
// read back on the next start. Only a mesh with no file name yet gets
// one made from its display name (or its index).
inline std::string partFileName(const std::string &filename,
                                const std::string &name, int index) {
  if (!filename.empty())
    return filename;
  std::string stem = safeFileStem(name);
  if (stem.empty())
    stem = "mesh_" + std::to_string(index);
  return stem + ".obj";
}

// Imported meshes are matched to their rows and written to files by
// name, so two meshes with the same name would overwrite each other.
// Keeps the first as is and gives later copies " 2", " 3", ...
inline std::vector<std::string>
makeUniqueNames(const std::vector<std::string> &names) {
  std::vector<std::string> out;
  std::set<std::string> used;
  for (const auto &n : names) {
    std::string base = n.empty() ? std::string("Unnamed") : n;
    std::string candidate = base;
    int k = 2;
    while (used.count(candidate))
      candidate = base + " " + std::to_string(k++);
    used.insert(candidate);
    out.push_back(candidate);
  }
  return out;
}

// "gamepad:leftstick", "joystick:rightstick" and so on: the bindings
// that tilt a mesh by Mesh::stick_max (see controller_window.cpp).
inline bool isStickBinding(const std::string &binding) {
  size_t colon = binding.find(':');
  if (colon == std::string::npos)
    return false;
  std::string value = binding.substr(colon + 1);
  return value == "leftstick" || value == "rightstick";
}

// A stick binding with a zero tilt angle looks like "the stick doesn't
// move". Give it the bundled models' 20 degrees; any angle the user
// already chose is kept, and non-stick bindings are left alone.
inline float stickMaxForBinding(const std::string &binding,
                                float currentStickMax) {
  if (isStickBinding(binding) && currentStickMax <= 0.0f)
    return kDefaultStickMaxRadians;
  return currentStickMax;
}

// ---- Placed vs. at-origin parts ---------------------------------------
// Bundled models keep moving parts (sticks, triggers, bumpers) at the
// origin and put them in place with info.json "position". A model made
// from scratch in Blender usually has every part already where it
// belongs. When "Copy setup from" hands such a part the template's
// position too, it ends up moved twice. These helpers spot that and
// move the geometry back to the origin, for any model.

using Vec3 = std::array<double, 3>;

// Centre of the bounding box of the "v" lines in OBJ text. false when
// there are none.
inline bool objCenter(const std::string &objText, Vec3 &center) {
  std::istringstream in(objText);
  std::string line;
  bool any = false;
  Vec3 lo{}, hi{};
  while (std::getline(in, line)) {
    if (line.size() < 2 || line[0] != 'v' || line[1] != ' ')
      continue;
    std::istringstream ls(line.substr(2));
    Vec3 v{};
    if (!(ls >> v[0] >> v[1] >> v[2]))
      continue;
    for (int k = 0; k < 3; ++k) {
      lo[k] = any ? std::min(lo[k], v[k]) : v[k];
      hi[k] = any ? std::max(hi[k], v[k]) : v[k];
    }
    any = true;
  }
  for (int k = 0; k < 3; ++k)
    center[k] = (lo[k] + hi[k]) / 2.0;
  return any;
}

inline double distance3(const Vec3 &a, const Vec3 &b) {
  double d = 0;
  for (int k = 0; k < 3; ++k)
    d += (a[k] - b[k]) * (a[k] - b[k]);
  return std::sqrt(d);
}

// mine: centre of the imported part. templ: centre of the template's
// own (at-origin) part. offset: where the template moves that part to
// (its position plus its parents'). True when the imported part sits
// at the moved spot rather than at the origin spot, so it is already
// placed and must be moved back by `offset`.
inline bool isAlreadyPlaced(const Vec3 &mine, const Vec3 &templ,
                            const Vec3 &offset) {
  if (distance3(offset, Vec3{0, 0, 0}) < 1e-6)
    return false;
  Vec3 placed{templ[0] + offset[0], templ[1] + offset[1], templ[2] + offset[2]};
  return distance3(mine, placed) < distance3(mine, templ);
}

// OBJ text with every "v" line moved by -offset. Other lines untouched.
inline std::string shiftObjVertices(const std::string &objText,
                                    const Vec3 &offset) {
  std::istringstream in(objText);
  std::ostringstream out;
  out.precision(9);
  std::string line;
  while (std::getline(in, line)) {
    if (line.size() >= 2 && line[0] == 'v' && line[1] == ' ') {
      std::istringstream ls(line.substr(2));
      Vec3 v{};
      if (ls >> v[0] >> v[1] >> v[2]) {
        out << "v " << v[0] - offset[0] << ' ' << v[1] - offset[1] << ' '
            << v[2] - offset[2] << '\n';
        continue;
      }
    }
    out << line << '\n';
  }
  return out.str();
}

} // namespace mesh_import

#endif // MESH_IMPORT_UTILS_H
