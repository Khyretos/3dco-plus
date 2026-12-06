#ifndef GLOW_LOGIC_H
#define GLOW_LOGIC_H

// Glow (bloom) effect - the GL-free half.
//
// Everything here is plain logic with no GL calls, so it can be unit
// tested (tests/test_glow_logic.cpp) without a window or a context:
// the per-window settings and their JSON form, which meshes glow and
// with what colour, and the sizes/pass counts the renderer in glow.cpp
// derives from the settings. glow.cpp holds the GL side (buffers,
// shaders, the actual passes) and calls into this.

#include "model.h"
#include <nlohmann/json.hpp>

struct GlowSettings {
  // Off by default: an overlay should cost nothing extra until the
  // user asks for the effect.
  bool enabled = false;
  // Brightness of the halo added around glowing parts. 0..4.
  float intensity = 1.0f;
  // How far the halo spreads. 0.25..4 (1 = default spread).
  float size = 1.0f;
  // Which parts glow: pressed/highlighted parts (in their highlight
  // colour) and parts with an emission texture (in the texture's
  // colours - the "custom RGB lights" case).
  bool from_highlights = true;
  bool from_emission = true;
};

constexpr float kGlowIntensityMin = 0.0f;
constexpr float kGlowIntensityMax = 4.0f;
constexpr float kGlowSizeMin = 0.25f;
constexpr float kGlowSizeMax = 4.0f;

// Clamps every number into its valid range (and NaN to the default),
// so a hand-edited or corrupt settings.json can't produce a negative
// intensity or a blur loop with thousands of passes.
void clampGlowSettings(GlowSettings &s);

nlohmann::json glowSettingsToJson(const GlowSettings &s);
// Missing keys keep the struct defaults; values are clamped.
GlowSettings glowSettingsFromJson(const nlohmann::json &j);

// What one mesh contributes to the glow buffer this frame.
struct MeshGlow {
  // Highlight/press glow, already multiplied by its strength (0 when
  // the mesh isn't pressed/highlighted or highlight glow is off).
  glm::vec3 color = glm::vec3(0.0f);
  // Whether the glow pass should also sample this mesh's emission
  // texture(s).
  bool use_emission = false;
  // Whether the mesh is drawn at all (hidden meshes neither glow nor
  // block glow from parts behind them).
  bool drawn = false;

  bool glows() const {
    return use_emission || color.r > 0.0f || color.g > 0.0f || color.b > 0.0f;
  }
};

// Mirrors drawMesh()'s highlight resolution (model.cpp): press vs.
// highlight_value, the highlight colour's alpha as its strength, the
// dual (axis) highlight with its deadzone, and touchpoints' fading
// glow_intensity. highlightColor is the colour drawModel() would pass
// for this mesh (its custom highlight colour, or the window's global
// one).
MeshGlow computeMeshGlow(const Mesh &mesh, const glm::vec4 &highlightColor,
                         const std::vector<Texture> *globalTextures,
                         const GlowSettings &s);

// The highlight colour drawModel() uses for this mesh.
glm::vec4 effectiveHighlightColor(const Mesh &mesh,
                                  const glm::vec4 &globalHighlightColor);

// True when at least one mesh glows this frame - when false the whole
// glow pass is skipped, so an enabled-but-idle glow costs nothing.
bool anyMeshGlows(const Model &m, const glm::vec4 &globalHighlightColor,
                  const GlowSettings &s);

// The glow buffer is a quarter of the window in each direction
// (1/16th of the pixels), never smaller than 1x1.
int glowBufferDim(int framebufferDim);

// Blur passes (each one horizontal + vertical) for a given size.
int glowBlurPasses(float size);

#endif // GLOW_LOGIC_H
