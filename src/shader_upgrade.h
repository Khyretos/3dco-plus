#ifndef SHADER_UPGRADE_H
#define SHADER_UPGRADE_H

#include <string>
#include <utility>
#include <vector>

// Built-in shaders are copied to <config>/shaders/<name>/fragment.glsl
// on first run and loaded from there afterwards, so a fix to a
// built-in shader never reached existing installs. This tells whether
// a file on disk is an untouched copy of an OLDER built-in version, so
// it can be replaced with the new one. Files the user changed in any
// other way are left alone.
//
// Known older versions, newest first. Each is made from the one after
// it (starting at the current embedded source) by an (new text -> old
// text) edit:
//  - before #7 (blend modes): the highlight line called mix() instead
//    of blendHighlight() ("= blendHighlight(" -> "= mix(").
//  - before GitHub #11: the highlight ignored the colour's alpha
//    ("highlight_value * highlight_color.a);" -> "highlight_value);").
// To add a version: put its edit at the FRONT of the list.
inline std::string replaceAllText(std::string s, const std::string &from,
                                  const std::string &to) {
  for (size_t pos = s.find(from); pos != std::string::npos;
       pos = s.find(from, pos + to.size()))
    s.replace(pos, from.size(), to);
  return s;
}

inline std::vector<std::string>
oldBuiltinShaderTexts(const std::string &embedded) {
  static const std::pair<const char *, const char *> edits[] = {
      {"= blendHighlight(", "= mix("},
      {"highlight_value * highlight_color.a);", "highlight_value);"},
  };
  std::vector<std::string> versions;
  std::string s = embedded;
  for (const auto &e : edits) {
    std::string older = replaceAllText(s, e.first, e.second);
    if (older != s)
      versions.push_back(older);
    s = older;
  }
  return versions;
}

inline bool isUnmodifiedOldBuiltinShader(std::string onDisk,
                                         const std::string &embedded) {
  // Files written on Windows may have CRLF line ends.
  std::string lf;
  lf.reserve(onDisk.size());
  for (size_t i = 0; i < onDisk.size(); ++i)
    if (!(onDisk[i] == '\r' && i + 1 < onDisk.size() && onDisk[i + 1] == '\n'))
      lf += onDisk[i];
  if (lf == embedded)
    return false; // already current
  for (const std::string &old : oldBuiltinShaderTexts(embedded))
    if (lf == old)
      return true;
  return false;
}

#endif // SHADER_UPGRADE_H
