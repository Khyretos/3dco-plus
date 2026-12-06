#ifndef HIGHLIGHT_BLEND_H
#define HIGHLIGHT_BLEND_H

// Highlight blend modes - how a pressed button's highlight color is
// combined with the button's own (lit, textured) color.
//
// One place for the list, so the settings combo, the loaders and the
// tests all agree. The numbers are what gets saved (the model's
// info.json for the per-mesh override, settings.json for the global
// one), so never reorder them: only append. 0 and 1 are the two modes
// that existed before this list (Add, Replace), so older saves load
// unchanged.
//
// HIGHLIGHT_BLEND_GLSL below is the GLSL side: the
// highlight_blend_mode uniform plus blendHighlight(base, hl, strength).
// The main fragment shader (shaders.cpp) pastes it in, the ShaderToy
// wrapper (adaptShaderToy(), shader.cpp) adds it, and the built-in
// effect shaders (assets/shaders/*) get it injected because they call
// blendHighlight() (see injectHighlightBlendGlsl()). So every shader
// honours the same Highlight Blend Mode setting.
//
// blendHighlightChannel() is its C++ twin, kept channel-for-channel
// identical so the doctests in tests/test_highlight_blend.cpp pin down
// what each mode does (a GPU check rendered the real shader and
// matched it within 1/255). Change one, change both.
//
// Header-only, standard library only: no GL, no ImGui.

#include <algorithm>
#include <cmath>
#include <string>

enum HighlightBlendMode {
  HighlightBlend_Add = 0,
  HighlightBlend_Replace = 1,
  HighlightBlend_Multiply = 2,
  HighlightBlend_Screen = 3,
  HighlightBlend_Difference = 4,
  HighlightBlend_Exclusion = 5,
  HighlightBlend_Count
};

inline const char *const *highlightBlendModeNames() {
  static const char *const names[HighlightBlend_Count] = {
      "Add", "Replace", "Multiply", "Screen", "Difference", "Exclusion"};
  return names;
}

// A saved value this build doesn't know (a newer version's mode, or a
// hand-edited file) falls back to Add, the default, instead of
// indexing past the combo's list.
inline int sanitizeHighlightBlendMode(int mode) {
  return (mode >= 0 && mode < HighlightBlend_Count) ? mode
                                                    : HighlightBlend_Add;
}

// base = the button's own color, hl = the highlight color, strength =
// how pressed (0..1, already multiplied by the highlight's alpha), all
// for one channel in 0..1.
//
// Add keeps its original formula (base + hl * strength, clamped).
// Every other mode first computes the fully blended color, then fades
// from base to it by strength, so an unpressed button (strength 0)
// always shows its own color whatever the mode.
inline float blendHighlightChannel(int mode, float base, float hl,
                                   float strength) {
  // Lit colors can go above 1.0 (bright specular, HDR-ish effect
  // shaders); the blend modes are defined on 0..1, so clamp first, as
  // the screen would anyway. Without this, Multiply on a 1.3 white
  // came out brighter than the highlight itself.
  base = std::min(std::max(base, 0.0f), 1.0f);
  float blended;
  switch (sanitizeHighlightBlendMode(mode)) {
  case HighlightBlend_Replace:
    blended = hl;
    break;
  case HighlightBlend_Multiply:
    blended = base * hl;
    break;
  case HighlightBlend_Screen:
    blended = 1.0f - (1.0f - base) * (1.0f - hl);
    break;
  case HighlightBlend_Difference:
    blended = std::fabs(base - hl);
    break;
  case HighlightBlend_Exclusion:
    blended = base + hl - 2.0f * base * hl;
    break;
  case HighlightBlend_Add:
  default:
    return std::min(base + hl * strength, 1.0f);
  }
  return base + (blended - base) * strength; // GLSL mix(base, blended, s)
}

// A string literal (not a std::string) so shaders.cpp can splice it
// into its own literal shader source at compile time.
#define HIGHLIGHT_BLEND_GLSL                                               \
  "uniform int highlight_blend_mode;\n"                                   \
  "vec3 blendHighlight(vec3 base, vec3 hl, float s) {\n"                  \
  "    base = clamp(base, 0.0, 1.0);\n"                                   \
  "    if (highlight_blend_mode == 1)\n"                                  \
  "        return mix(base, hl, s);\n"                                    \
  "    if (highlight_blend_mode == 2)\n"                                  \
  "        return mix(base, base * hl, s);\n"                             \
  "    if (highlight_blend_mode == 3)\n"                                  \
  "        return mix(base, vec3(1.0) - (vec3(1.0) - base) *\n"           \
  "            (vec3(1.0) - hl), s);\n"                                   \
  "    if (highlight_blend_mode == 4)\n"                                  \
  "        return mix(base, abs(base - hl), s);\n"                        \
  "    if (highlight_blend_mode == 5)\n"                                  \
  "        return mix(base, base + hl - 2.0 * base * hl, s);\n"           \
  "    return min(base + hl * s, vec3(1.0));\n"                           \
  "}\n"

// For a fragment shader source with its #version line already removed:
// prepends HIGHLIGHT_BLEND_GLSL when the shader calls blendHighlight()
// but doesn't define it itself (the built-in effect shaders). Anything
// else, such as a user's own shader that never heard of blend modes,
// is returned unchanged.
inline std::string injectHighlightBlendGlsl(const std::string &src) {
  if (src.find("blendHighlight(") == std::string::npos ||
      src.find("vec3 blendHighlight(") != std::string::npos)
    return src;
  return std::string(HIGHLIGHT_BLEND_GLSL) + src;
}

#endif // HIGHLIGHT_BLEND_H
