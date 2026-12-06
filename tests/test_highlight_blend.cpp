// Tests for the highlight blend modes (highlight_blend.h): the math of
// each mode, and that the chosen mode survives a save/load through the
// JSON the app writes (readHighlightBlendMode(), model_persistence.cpp).
//
// blendHighlightChannel() is the C++ twin of HIGHLIGHT_BLEND_GLSL, the
// GLSL every shader uses. Further down: the GLSL has a branch per mode,
// the real shaders use it, and untouched old copies of the built-in
// effect shaders get upgraded (shader_upgrade.h).

#include "doctest.h"
#include "highlight_blend.h"
#include "model_persistence.h"
#include "shader_upgrade.h"
#include "shaders.h" // real shader source: shaders.cpp is linked in

#include <fstream>
#include <iterator>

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

TEST_CASE("over-bright colors are clamped before blending") {
  CHECK(blend(HighlightBlend_Multiply, 1.3f, 0.5f) == doctest::Approx(0.5f));
  CHECK(blend(HighlightBlend_Exclusion, 1.3f, 1.0f) == doctest::Approx(0.0f));
  CHECK(blend(HighlightBlend_Difference, -0.2f, 0.4f) == doctest::Approx(0.4f));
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

TEST_CASE("the GLSL blend function has a branch for every mode") {
  const std::string glsl = HIGHLIGHT_BLEND_GLSL;
  // Add is the final return, so it needs no number of its own.
  for (int mode = 1; mode < HighlightBlend_Count; ++mode) {
    CAPTURE(mode);
    CHECK(glsl.find("highlight_blend_mode == " + std::to_string(mode)) !=
          std::string::npos);
  }
  CHECK(glsl.find("highlight_blend_mode == " +
                  std::to_string(HighlightBlend_Count)) == std::string::npos);
}

TEST_CASE("the real main fragment shader uses the shared blend function") {
  CHECK(fragment_shader_code.find(HIGHLIGHT_BLEND_GLSL) != std::string::npos);
  CHECK(fragment_shader_code.find("blendHighlight(result") !=
        std::string::npos);
}

TEST_CASE("blend function is injected only where it is called") {
  const std::string glsl = HIGHLIGHT_BLEND_GLSL;
  std::string effect = "void main(){ c = blendHighlight(c, h, s); }\n";
  CHECK(injectHighlightBlendGlsl(effect) == glsl + effect);
  // A user's own shader that never calls it stays exactly as written.
  std::string own = "void main(){ c = mix(c, h, s); }\n";
  CHECK(injectHighlightBlendGlsl(own) == own);
  // One that brings its own copy is not given a second one.
  std::string withOwn = "vec3 blendHighlight(vec3 a, vec3 b, float s)"
                        "{return a;}\nvoid main(){ c = blendHighlight(c,h,s); }\n";
  CHECK(injectHighlightBlendGlsl(withOwn) == withOwn);
}

static std::string readAsset(const std::string &name) {
  std::ifstream f(std::string(SHADER_ASSETS_DIR) + "/" + name +
                  "/fragment.glsl", std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(f)),
                     std::istreambuf_iterator<char>());
}

TEST_CASE("built-in effect shaders call blendHighlight for the highlight") {
  for (const char *name : {"aurora", "cartoon", "infernal", "pixelart",
                           "rainbow"}) {
    CAPTURE(name);
    std::string src = readAsset(name);
    REQUIRE(!src.empty());
    CHECK(src.find("= blendHighlight(") != std::string::npos);
    CHECK(src.find("highlight_color.rgb, highlight_value") != std::string::npos);
    CHECK(src.find("vec3 blendHighlight(") == std::string::npos); // injected
  }
}

TEST_CASE("untouched older copies of built-in shaders get updated") {
  std::string cur = readAsset("aurora");
  REQUIRE(!cur.empty());
  // Copy from before blend modes (PR for GitHub #11 era): mix() + alpha.
  std::string before7 = replaceAllText(cur, "= blendHighlight(", "= mix(");
  // Copy from before GitHub #11: mix() without alpha.
  std::string before11 = replaceAllText(
      before7, "highlight_value * highlight_color.a);", "highlight_value);");
  CHECK(before7 != cur);
  CHECK(before11 != before7);
  CHECK(isUnmodifiedOldBuiltinShader(before7, cur));
  CHECK(isUnmodifiedOldBuiltinShader(before11, cur));
  CHECK_FALSE(isUnmodifiedOldBuiltinShader(cur, cur));
  CHECK_FALSE(isUnmodifiedOldBuiltinShader(before7 + "// my edit\n", cur));
}
