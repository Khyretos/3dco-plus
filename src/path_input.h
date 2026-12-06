#pragma once

// Turns whatever a person types or pastes into a file dialog's address
// bar into a real std::filesystem::path. Used by the editable path row
// in third_party/imgui/imfilebrowser.h; kept here, free of ImGui, so
// tests/test_path_input.cpp can check it on its own.
//
// Handles the forms people actually paste:
//   - surrounding spaces, tabs and newlines
//   - several lines (a multi-file copy): the first non-empty line wins
//   - "C:\Users\me\file.obj" and 'single quoted' paths (Windows
//     Explorer's "Copy as path" adds the double quotes)
//   - file:// URIs from Linux and macOS file managers, with %20 etc.
//     decoded, and file:///C:/... on Windows
//   - ~ and ~/... for the home folder
//   - paths relative to the folder the dialog is showing
//
// All strings are UTF-8 (ImGui's text encoding). Paths are built with
// the UTF-8 aware constructors, so names with non-ASCII characters
// survive on Windows too, where a plain std::string is read in the
// ANSI code page instead.

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <string>
#ifdef _WIN32
#include <wchar.h> // _wgetenv
#endif

namespace path_input {

inline std::filesystem::path fromUtf8(const std::string &s) {
#if defined(__cpp_char8_t)
  return std::filesystem::path(std::u8string(s.begin(), s.end()));
#else
  return std::filesystem::u8path(s);
#endif
}

inline std::string toUtf8(const std::filesystem::path &p) {
  auto u = p.u8string();
  return std::string(u.begin(), u.end());
}

inline bool isSpace(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' ||
         c == '\f';
}

inline std::string trim(const std::string &s) {
  size_t b = 0, e = s.size();
  while (b < e && isSpace(s[b]))
    ++b;
  while (e > b && isSpace(s[e - 1]))
    --e;
  return s.substr(b, e - b);
}

inline int hexValue(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

// %XX decoding, used only for file:// URIs (a plain path may hold a
// real '%' in a file name, so it is never decoded).
inline std::string percentDecode(const std::string &s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size()) {
      int hi = hexValue(s[i + 1]), lo = hexValue(s[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>(hi * 16 + lo));
        i += 2;
        continue;
      }
    }
    out.push_back(s[i]);
  }
  return out;
}

inline bool startsWithNoCase(const std::string &s, const char *prefix) {
  size_t n = std::char_traits<char>::length(prefix);
  if (s.size() < n)
    return false;
  for (size_t i = 0; i < n; ++i) {
    if (std::tolower(static_cast<unsigned char>(s[i])) !=
        std::tolower(static_cast<unsigned char>(prefix[i])))
      return false;
  }
  return true;
}

// Cleans the raw text (UTF-8) without touching the file system.
inline std::string clean(const std::string &raw) {
  // First non-empty line only.
  std::string s;
  size_t start = 0;
  while (start <= raw.size()) {
    size_t nl = raw.find_first_of("\r\n", start);
    std::string line =
        trim(raw.substr(start, nl == std::string::npos ? std::string::npos
                                                       : nl - start));
    if (!line.empty()) {
      s = line;
      break;
    }
    if (nl == std::string::npos)
      break;
    start = nl + 1;
  }

  // Matching quotes around the whole thing.
  if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') ||
                        (s.front() == '\'' && s.back() == '\''))) {
    s = trim(s.substr(1, s.size() - 2));
  }

  // file:// URI -> plain path.
  if (startsWithNoCase(s, "file://")) {
    std::string rest = s.substr(7);
    // file://localhost/path is the same as file:///path
    if (startsWithNoCase(rest, "localhost/"))
      rest = rest.substr(9);
    // Drop any ?query or #fragment.
    size_t cut = rest.find_first_of("?#");
    if (cut != std::string::npos)
      rest = rest.substr(0, cut);
    rest = percentDecode(rest);
    if (!rest.empty() && rest[0] == '/') {
      // file:///C:/Users -> C:/Users
      if (rest.size() >= 3 && std::isalpha(static_cast<unsigned char>(
                                  rest[1])) &&
          rest[2] == ':')
        rest = rest.substr(1);
    } else if (!rest.empty()) {
      // file://server/share -> //server/share (a network path)
      rest = "//" + rest;
    }
    s = rest;
  }
  return s;
}

// The home folder, or an empty path when none is set.
inline std::filesystem::path homeDir() {
#ifdef _WIN32
  if (const wchar_t *h = _wgetenv(L"USERPROFILE"))
    return std::filesystem::path(h);
  return {};
#else
  if (const char *h = std::getenv("HOME"))
    return std::filesystem::path(h);
  return {};
#endif
}

// Full target path for what was typed. Relative input is taken from
// `pwd` (the folder the dialog shows). No file system access, so the
// result may not exist; the caller checks.
inline std::filesystem::path resolve(const std::string &raw,
                                     const std::filesystem::path &pwd,
                                     const std::filesystem::path &home) {
  std::string s = clean(raw);
  if (s.empty())
    return pwd;

  std::filesystem::path p;
  if (s[0] == '~' && (s.size() == 1 || s[1] == '/' || s[1] == '\\') &&
      !home.empty()) {
    std::string rest = s.size() > 2 ? s.substr(2) : std::string();
    p = rest.empty() ? home : home / fromUtf8(rest);
  } else {
    p = fromUtf8(s);
  }

  if (!p.is_absolute())
    p = pwd / p;
  p = p.lexically_normal();

  // "C:/foo/" or "/home/me/" -> drop the trailing separator (keep a
  // bare root such as "/" or "C:\" as it is).
  if (!p.has_filename() && p.has_relative_path())
    p = p.parent_path();
  return p;
}

} // namespace path_input
