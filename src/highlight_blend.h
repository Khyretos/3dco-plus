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
// The fragment shader (shaders.cpp, "Combine highlight with press
// value") does the same math in GLSL. blendHighlightChannel() below is
// its C++ twin, kept channel-for-channel identical so the doctests in
// tests/test_highlight_blend.cpp pin down what each mode does. Change
// one, change both.
//
// Header-only, standard library only: no GL, no ImGui.

#include <algorithm>
#include <cmath>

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

#endif // HIGHLIGHT_BLEND_H
