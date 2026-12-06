// Tests for the highlight blend modes (highlight_blend.h): the math of
// each mode, and that the chosen mode survives a save/load through the
// JSON the app writes (readHighlightBlendMode(), model_persistence.cpp).
//
// blendHighlightChannel() is the C++ twin of the fragment shader's
// "Combine highlight with press value" block (shaders.cpp). The last
// test case below also checks the shader source itself has a branch
// for every mode number, so a mode added here but forgotten in GLSL
// fails.

#include "doctest.h"
#include "highlight_blend.h"
#include "model_persistence.h"
#include "shaders.h" // real shader source: shaders.cpp is linked in

#include <string>

using json = nlohmann::json;


static float blend(int mode, float base, float hl, float s = 1.0f) {
  return blendHighlightChannel(mode, base, hl, s);
}

TEST_CASE("mode numbers are the saved values and never move") {
  CHECK(HighlightBlend_Add == 0);
  CHECK(HighlightBlend_Replace == 1);
  CHECK(HighlightBlend_Multiply == 2);
  CHECK(HighlightBlend_Screen == 3);
  CHECK(HighlightBlend_Difference == 4);
  CHECK(HighlightBlend_Exclusion == 5);
  CHECK(HighlightBlend_Count == 6);
  const char *const *names = highlightBlendModeNames();
  CHECK(std::string(names[0]) == "Add");
  CHECK(std::string(names[1]) == "Replace");
  CHECK(std::string(names[2]) == "Multiply");
  CHECK(std::string(names[3]) == "Screen");
  CHECK(std::string(names[4]) == "Difference");
  CHECK(std::string(names[5]) == "Exclusion");
}

TEST_CASE("unpressed (strength 0) always shows the button's own color") {
  for (int mode = 0; mode < HighlightBlend_Count; ++mode) {
    CAPTURE(mode);
    CHECK(blend(mode, 0.3f, 0.9f, 0.0f) == doctest::Approx(0.3f));
  }
}

TEST_CASE("Add and Replace keep their old formulas") {
  CHECK(blend(HighlightBlend_Add, 0.2f, 0.5f) == doctest::Approx(0.7f));
  CHECK(blend(HighlightBlend_Add, 0.8f, 0.5f) == doctest::Approx(1.0f)); // clamped
  CHECK(blend(HighlightBlend_Add, 0.2f, 0.5f, 0.5f) == doctest::Approx(0.45f));
  CHECK(blend(HighlightBlend_Replace, 0.2f, 0.9f) == doctest::Approx(0.9f));
  CHECK(blend(HighlightBlend_Replace, 0.2f, 0.9f, 0.5f) == doctest::Approx(0.55f));
}

TEST_CASE("Multiply darkens, white changes nothing") {
  CHECK(blend(HighlightBlend_Multiply, 0.5f, 0.5f) == doctest::Approx(0.25f));
  CHECK(blend(HighlightBlend_Multiply, 0.6f, 1.0f) == doctest::Approx(0.6f));
  CHECK(blend(HighlightBlend_Multiply, 0.6f, 0.0f) == doctest::Approx(0.0f));
}

TEST_CASE("Screen lightens, black changes nothing") {
  CHECK(blend(HighlightBlend_Screen, 0.5f, 0.5f) == doctest::Approx(0.75f));
  CHECK(blend(HighlightBlend_Screen, 0.6f, 0.0f) == doctest::Approx(0.6f));
  CHECK(blend(HighlightBlend_Screen, 0.6f, 1.0f) == doctest::Approx(1.0f));
}

TEST_CASE("Difference: white inverts, black changes nothing") {
  CHECK(blend(HighlightBlend_Difference, 0.0f, 1.0f) == doctest::Approx(1.0f));
  CHECK(blend(HighlightBlend_Difference, 1.0f, 1.0f) == doctest::Approx(0.0f));
  CHECK(blend(HighlightBlend_Difference, 0.3f, 1.0f) == doctest::Approx(0.7f));
  CHECK(blend(HighlightBlend_Difference, 0.3f, 0.0f) == doctest::Approx(0.3f));
  CHECK(blend(HighlightBlend_Difference, 0.2f, 0.7f) == doctest::Approx(0.5f));
}

TEST_CASE("Exclusion: white turns black to white and white to black") {
  CHECK(blend(HighlightBlend_Exclusion, 0.0f, 1.0f) == doctest::Approx(1.0f));
  CHECK(blend(HighlightBlend_Exclusion, 1.0f, 1.0f) == doctest::Approx(0.0f));
  CHECK(blend(HighlightBlend_Exclusion, 0.3f, 1.0f) == doctest::Approx(0.7f));
  CHECK(blend(HighlightBlend_Exclusion, 0.3f, 0.0f) == doctest::Approx(0.3f));
  // Softer than Difference in the mid-tones: mid-grey highlight -> mid-grey.
  CHECK(blend(HighlightBlend_Exclusion, 0.2f, 0.5f) == doctest::Approx(0.5f));
  CHECK(blend(HighlightBlend_Exclusion, 0.9f, 0.5f) == doctest::Approx(0.5f));
  // Half pressed: halfway between own color and inverted.
  CHECK(blend(HighlightBlend_Exclusion, 0.0f, 1.0f, 0.5f) == doctest::Approx(0.5f));
}

TEST_CASE("unknown mode numbers behave as Add") {
  CHECK(sanitizeHighlightBlendMode(-1) == HighlightBlend_Add);
  CHECK(sanitizeHighlightBlendMode(6) == HighlightBlend_Add);
  CHECK(sanitizeHighlightBlendMode(5) == HighlightBlend_Exclusion);
  CHECK(blend(42, 0.2f, 0.5f) == doctest::Approx(0.7f));
}

TEST_CASE("every mode survives a save and reload") {
  for (int mode = 0; mode < HighlightBlend_Count; ++mode) {
    CAPTURE(mode);
    // Per-mesh, as writeJson() writes it into a model's info.json.
    std::string infoJson = "{\"parts\": [{\"custom_highlight_blend_mode\": " +
                           std::to_string(mode) + "}]}";
    json parsed = json::parse(infoJson);
    CHECK(readHighlightBlendMode(parsed["parts"][0],
                                 "custom_highlight_blend_mode") == mode);
    // Global and per-mesh, as settings.json stores them.
    json tab;
    tab["highlight_blend_mode"] = mode;
    tab["meshes"] = json::array({json{{"custom_highlight_blend_mode", mode}}});
    json reloaded = json::parse(tab.dump());
    CHECK(readHighlightBlendMode(reloaded, "highlight_blend_mode") == mode);
    CHECK(readHighlightBlendMode(reloaded["meshes"][0],
                                 "custom_highlight_blend_mode") == mode);
  }
}

TEST_CASE("missing or broken saved values load as Add") {
  CHECK(readHighlightBlendMode(json::object(), "highlight_blend_mode") == 0);
  CHECK(readHighlightBlendMode(json{{"highlight_blend_mode", 99}},
                               "highlight_blend_mode") == 0);
  CHECK(readHighlightBlendMode(json{{"highlight_blend_mode", "Exclusion"}},
                               "highlight_blend_mode") == 0);
  CHECK(readHighlightBlendMode(json::array(), "highlight_blend_mode") == 0);
  // Old saves (from before the new modes) still load what they had.
  CHECK(readHighlightBlendMode(json{{"highlight_blend_mode", 1}},
                               "highlight_blend_mode") == 1);
}

TEST_CASE("the real fragment shader has a branch for every mode") {
  // Add is the shader's final else, so it needs no number of its own.
  for (int mode = 1; mode < HighlightBlend_Count; ++mode) {
    CAPTURE(mode);
    std::string branch = "highlight_blend_mode == " + std::to_string(mode);
    CHECK(fragment_shader_code.find(branch) != std::string::npos);
  }
  CHECK(fragment_shader_code.find("highlight_blend_mode == " +
                                  std::to_string(HighlightBlend_Count)) ==
        std::string::npos);
}
