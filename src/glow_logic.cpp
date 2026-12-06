#include "glow_logic.h"
#include "model_persistence.h" // selectEffectiveTextures()

#include <algorithm>
#include <cmath>

namespace {

float clampOr(float v, float lo, float hi, float fallback) {
  if (!std::isfinite(v))
    return fallback;
  return std::min(std::max(v, lo), hi);
}

// Emission textures are type 2 - see the Texture type list in
// model.h and the `textures[i].type == 2` branch of the default
// fragment shader (shaders.cpp).
constexpr int kEmissionTextureType = 2;

} // namespace

void clampGlowSettings(GlowSettings &s) {
  const GlowSettings defaults;
  s.intensity = clampOr(s.intensity, kGlowIntensityMin, kGlowIntensityMax,
                        defaults.intensity);
  s.size = clampOr(s.size, kGlowSizeMin, kGlowSizeMax, defaults.size);
}

nlohmann::json glowSettingsToJson(const GlowSettings &s) {
  return nlohmann::json{{"enabled", s.enabled},
                        {"intensity", s.intensity},
                        {"size", s.size},
                        {"from_highlights", s.from_highlights},
                        {"from_emission", s.from_emission}};
}

GlowSettings glowSettingsFromJson(const nlohmann::json &j) {
  GlowSettings s;
  if (!j.is_object())
    return s;
  auto readBool = [&](const char *key, bool &out) {
    auto it = j.find(key);
    if (it != j.end() && it->is_boolean())
      out = it->get<bool>();
  };
  auto readFloat = [&](const char *key, float &out) {
    auto it = j.find(key);
    if (it != j.end() && it->is_number())
      out = it->get<float>();
  };
  readBool("enabled", s.enabled);
  readFloat("intensity", s.intensity);
  readFloat("size", s.size);
  readBool("from_highlights", s.from_highlights);
  readBool("from_emission", s.from_emission);
  clampGlowSettings(s);
  return s;
}

glm::vec4 effectiveHighlightColor(const Mesh &mesh,
                                  const glm::vec4 &globalHighlightColor) {
  if (mesh.use_custom_highlight)
    return glm::vec4(mesh.custom_highlight_color[0],
                     mesh.custom_highlight_color[1],
                     mesh.custom_highlight_color[2],
                     mesh.custom_highlight_color[3]);
  return globalHighlightColor;
}

MeshGlow computeMeshGlow(const Mesh &mesh, const glm::vec4 &highlightColor,
                         const std::vector<Texture> *globalTextures,
                         const GlowSettings &s) {
  MeshGlow g;
  g.drawn = mesh.visible && mesh.elements > 0;
  if (!g.drawn)
    return g;

  if (s.from_highlights) {
    glm::vec4 col = highlightColor;
    float value = mesh.highlight_value;
    float press = mesh.press;

    // Same rules as drawMesh() (model.cpp): a dual-highlight mesh
    // ignores press and lights up in the positive/negative colour
    // once the axis leaves its deadzone.
    if (mesh.use_dual_highlight) {
      press = 0.0f;
      value = 0.0f;
      float raw = std::fabs(mesh.axis_highlight_value);
      float dz = mesh.axis_deadzone;
      if (raw > 0.001f && raw > dz && dz < 1.0f) {
        value = std::min((raw - dz) / (1.0f - dz), 1.0f);
        const float *c = mesh.axis_highlight_value > 0
                             ? mesh.highlight_color_positive
                             : mesh.highlight_color_negative;
        col = glm::vec4(c[0], c[1], c[2], c[3]);
      }
    }

    float strength = std::max(press, value) * col.a;
    if (mesh.isTouchpoint) {
      // Touchpoints have no press/highlight of their own: they are a
      // white dot whose alpha fades out after each touch (see the
      // glow_intensity decay in the controller window's render loop).
      col = glm::vec4(1.0f);
      strength = mesh.glow_intensity;
    }
    strength = std::min(std::max(strength, 0.0f), 1.0f);
    if (strength > 0.001f)
      g.color = glm::vec3(col) * strength;
  }

  if (s.from_emission) {
    for (const Texture *t : selectEffectiveTextures(
             mesh.use_custom_textures, mesh.textures, globalTextures, 16)) {
      if (t->type == kEmissionTextureType && t->id != 0) {
        g.use_emission = true;
        break;
      }
    }
  }
  return g;
}

bool anyMeshGlows(const Model &m, const glm::vec4 &globalHighlightColor,
                  const GlowSettings &s) {
  if (!s.enabled || s.intensity <= 0.0f)
    return false;
  if (!s.from_highlights && !s.from_emission)
    return false;
  for (const Mesh &mesh : m.meshes) {
    if (computeMeshGlow(mesh, effectiveHighlightColor(mesh, globalHighlightColor),
                        &m.globalTextures, s)
            .glows())
      return true;
  }
  return false;
}

int glowBufferDim(int framebufferDim) {
  return std::max(1, framebufferDim / 4);
}

int glowBlurPasses(float size) {
  if (!std::isfinite(size))
    size = 1.0f;
  // Each pass widens the blur; 2 passes at the default size give a
  // soft halo of ~1/20th of the window, and 4x the size caps at 8.
  int passes = (int)std::lround(size * 2.0f);
  return std::min(std::max(passes, 1), 8);
}
