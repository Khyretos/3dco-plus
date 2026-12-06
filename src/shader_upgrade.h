#ifndef SHADER_UPGRADE_H
#define SHADER_UPGRADE_H

#include <string>

// Built-in shaders are copied to <config>/shaders/<name>/fragment.glsl
// on first run and loaded from there afterwards, so a fix to a
// built-in shader never reached existing installs. This tells whether
// a file on disk is an untouched copy of an OLDER built-in version, so
// it can be replaced with the new one. Files the user changed in any
// other way are left alone.
//
// Known older versions, as (old text -> new text) edits applied to the
// current embedded source:
//  - before GitHub #11: the highlight ignored the colour's alpha
//    ("highlight_value);" instead of "highlight_value *
//    highlight_color.a);").
inline std::string oldBuiltinShaderText(const std::string &embedded) {
  static const std::string newText = "highlight_value * highlight_color.a);";
  static const std::string oldText = "highlight_value);";
  std::string s = embedded;
  for (size_t pos = s.find(newText); pos != std::string::npos;
       pos = s.find(newText, pos + oldText.size()))
    s.replace(pos, newText.size(), oldText);
  return s;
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
  std::string old = oldBuiltinShaderText(embedded);
  return old != embedded && lf == old;
}

#endif // SHADER_UPGRADE_H
