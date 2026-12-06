// Tests for the GL-free half of the glow effect (glow_logic.cpp):
// settings JSON round-trip and clamping, which meshes glow and in what
// colour, and the buffer size / blur pass rules the renderer uses.

#include "doctest.h"
#include "glow_logic.h"

#include <cmath>
#include <limits>

using json = nlohmann::json;

namespace {
Mesh drawableMesh() {
  Mesh m;
  m.elements = 36; // drawn
  return m;
}
GlowSettings onSettings() {
  GlowSettings s;
  s.enabled = true;
  return s;
}
} // namespace

TEST_CASE("glow settings: defaults are off and survive a JSON round-trip") {
  GlowSettings d;
  CHECK_FALSE(d.enabled);

  GlowSettings s;
  s.enabled = true;
  s.intensity = 2.5f;
  s.size = 0.5f;
  s.from_highlights = false;
  s.from_emission = true;
  GlowSettings back = glowSettingsFromJson(glowSettingsToJson(s));
  CHECK(back.enabled);
  CHECK(back.intensity == doctest::Approx(2.5f));
  CHECK(back.size == doctest::Approx(0.5f));
  CHECK_FALSE(back.from_highlights);
  CHECK(back.from_emission);
}

TEST_CASE("glow settings: missing, wrong-typed and out-of-range values") {
  CHECK_FALSE(glowSettingsFromJson(json()).enabled);
  CHECK_FALSE(glowSettingsFromJson(json::array()).enabled);

  GlowSettings s = glowSettingsFromJson(
      json::parse(R"({"enabled": "yes", "intensity": 99, "size": -3})"));
  CHECK_FALSE(s.enabled); // wrong type ignored
  CHECK(s.intensity == doctest::Approx(kGlowIntensityMax));
  CHECK(s.size == doctest::Approx(kGlowSizeMin));

  GlowSettings n;
  n.intensity = std::numeric_limits<float>::quiet_NaN();
  n.size = std::numeric_limits<float>::infinity();
  clampGlowSettings(n);
  CHECK(n.intensity == doctest::Approx(1.0f));
  CHECK(n.size == doctest::Approx(1.0f));
}

TEST_CASE("mesh glow: idle mesh does not glow, pressed mesh glows in its "
          "highlight colour scaled by strength") {
  Mesh m = drawableMesh();
  glm::vec4 red(1.0f, 0.0f, 0.0f, 0.5f); // alpha = strength
  GlowSettings s = onSettings();

  CHECK_FALSE(computeMeshGlow(m, red, nullptr, s).glows());

  m.press = 1.0f;
  MeshGlow g = computeMeshGlow(m, red, nullptr, s);
  CHECK(g.glows());
  CHECK(g.color.r == doctest::Approx(0.5f));
  CHECK(g.color.g == doctest::Approx(0.0f));

  // highlight_value counts too (whichever is larger)
  m.press = 0.0f;
  m.highlight_value = 0.4f;
  CHECK(computeMeshGlow(m, red, nullptr, s).color.r == doctest::Approx(0.2f));

  // highlight glow switched off
  s.from_highlights = false;
  CHECK_FALSE(computeMeshGlow(m, red, nullptr, s).glows());
}

TEST_CASE("mesh glow: hidden or empty meshes neither glow nor occlude") {
  Mesh m = drawableMesh();
  m.press = 1.0f;
  m.visible = false;
  MeshGlow g = computeMeshGlow(m, glm::vec4(1.0f), nullptr, onSettings());
  CHECK_FALSE(g.drawn);
  CHECK_FALSE(g.glows());

  Mesh e;
  e.press = 1.0f; // elements == 0
  CHECK_FALSE(computeMeshGlow(e, glm::vec4(1.0f), nullptr, onSettings()).drawn);
}

TEST_CASE("mesh glow: dual highlight uses the axis colours past the deadzone") {
  Mesh m = drawableMesh();
  m.use_dual_highlight = true;
  m.axis_deadzone = 0.2f;
  m.press = 1.0f; // ignored for dual-highlight meshes
  GlowSettings s = onSettings();
  glm::vec4 global(0.0f, 1.0f, 0.0f, 1.0f);

  m.axis_highlight_value = 0.1f; // inside deadzone
  CHECK_FALSE(computeMeshGlow(m, global, nullptr, s).glows());

  m.axis_highlight_value = 1.0f; // full positive -> positive colour (red)
  MeshGlow g = computeMeshGlow(m, global, nullptr, s);
  CHECK(g.color.r == doctest::Approx(1.0f));
  CHECK(g.color.b == doctest::Approx(0.0f));

  m.axis_highlight_value = -0.6f; // half-way negative -> blue at 0.5
  g = computeMeshGlow(m, global, nullptr, s);
  CHECK(g.color.b == doctest::Approx(0.5f));
  CHECK(g.color.r == doctest::Approx(0.0f));
}

TEST_CASE("mesh glow: touchpoints glow white with their fading intensity") {
  Mesh m = drawableMesh();
  m.isTouchpoint = true;
  m.glow_intensity = 0.25f;
  MeshGlow g = computeMeshGlow(m, glm::vec4(1, 0, 0, 1), nullptr, onSettings());
  CHECK(g.color.r == doctest::Approx(0.25f));
  CHECK(g.color.g == doctest::Approx(0.25f));
}

TEST_CASE("mesh glow: emission textures, per mesh or global") {
  Mesh m = drawableMesh();
  GlowSettings s = onSettings();
  Texture emission;
  emission.type = 2;
  emission.id = 7;
  Texture diffuse;
  diffuse.type = 0;
  diffuse.id = 8;

  std::vector<Texture> global = {diffuse};
  CHECK_FALSE(computeMeshGlow(m, glm::vec4(0.0f), &global, s).use_emission);

  global.push_back(emission);
  CHECK(computeMeshGlow(m, glm::vec4(0.0f), &global, s).use_emission);

  // a mesh with its own textures ignores the global ones
  m.use_custom_textures = true;
  m.textures = {diffuse};
  CHECK_FALSE(computeMeshGlow(m, glm::vec4(0.0f), &global, s).use_emission);
  m.textures.push_back(emission);
  CHECK(computeMeshGlow(m, glm::vec4(0.0f), &global, s).use_emission);

  s.from_emission = false;
  CHECK_FALSE(computeMeshGlow(m, glm::vec4(0.0f), &global, s).use_emission);
}

TEST_CASE("anyMeshGlows: off, idle and active models") {
  Model model;
  Mesh m = drawableMesh();
  model.meshes.push_back(m);
  glm::vec4 global(1.0f);
  GlowSettings s = onSettings();

  CHECK_FALSE(anyMeshGlows(model, global, s)); // idle
  model.meshes[0].press = 1.0f;
  CHECK(anyMeshGlows(model, global, s));

  GlowSettings off;
  CHECK_FALSE(anyMeshGlows(model, global, off));
  s.intensity = 0.0f;
  CHECK_FALSE(anyMeshGlows(model, global, s));

  // custom per-mesh highlight colour with zero alpha -> no glow
  s.intensity = 1.0f;
  model.meshes[0].use_custom_highlight = true;
  model.meshes[0].custom_highlight_color[3] = 0.0f;
  CHECK_FALSE(anyMeshGlows(model, global, s));
}

TEST_CASE("glow buffer size and blur passes") {
  CHECK(glowBufferDim(1920) == 480);
  CHECK(glowBufferDim(3) == 1);
  CHECK(glowBufferDim(0) == 1);
  CHECK(glowBlurPasses(1.0f) == 2);
  CHECK(glowBlurPasses(0.25f) == 1);
  CHECK(glowBlurPasses(4.0f) == 8);
  CHECK(glowBlurPasses(100.0f) == 8);
  CHECK(glowBlurPasses(std::nanf("")) == 2);
}
