#include "glow.h"
#include "model_persistence.h" // selectEffectiveTextures()
#include "shader.h"

#include "imgui.h"
#include <spdlog/spdlog.h>

namespace {

// Texture types - see the Texture type list in model.h and the
// matching branches of the default fragment shader (shaders.cpp).
constexpr int kEmissionType = 2;
constexpr int kAlphaMaskType = 7;

// ---- Shaders --------------------------------------------------------

// Same vertex layout and transforms as the default model shader
// (shaders.cpp), minus the lighting outputs.
const char *kMeshVS = R"(#version 330 core
layout (location = 0) in vec3 aPos;
layout (location = 2) in vec2 aTexCoords;
uniform mat4 model;
uniform mat4 view;
uniform mat4 projection;
out vec2 TexCoords;
void main() {
    gl_Position = projection * view * model * vec4(aPos, 1.0);
    TexCoords = aTexCoords;
}
)";

// Writes the mesh's glow colour: its highlight glow plus, where it has
// an emission texture, the texture's colour (with the same "alpha >
// 0.1 counts" rule and UV transform the default shader uses). Meshes
// that don't glow write black and only take part for depth.
const char *kMeshFS = R"(#version 330 core
in vec2 TexCoords;
out vec4 FragColor;
uniform vec3 glowColor;
uniform float materialAlpha;
// Up to four texture slots, each an emission texture (kind 0) or an
// Alpha Mask (kind 1, maskMode as in the default shader). Four
// separate samplers rather than an array: GLSL 3.30 only allows
// constant indices into sampler arrays, and some drivers reject a loop
// index there.
uniform int numSlots;
uniform sampler2D slot0;
uniform sampler2D slot1;
uniform sampler2D slot2;
uniform sampler2D slot3;
uniform ivec2 slotKind[4];     // kind, maskMode
uniform vec4 slotXform[4];     // offsetX, offsetY, scaleX, scaleY
uniform vec3 slotXform2[4];    // rotation, flipX, flipY
vec2 calcTexCoords(int i, vec2 uv) {
    vec4 a = slotXform[i];
    vec3 b = slotXform2[i];
    vec2 tc = uv - vec2(0.5);
    tc /= vec2(a.z, a.w);
    if (b.y > 0.5) tc.x = -tc.x;
    if (b.z > 0.5) tc.y = -tc.y;
    mat2 rot = mat2(cos(b.x), sin(b.x), -sin(b.x), cos(b.x));
    tc *= rot;
    tc += vec2(0.5);
    tc += vec2(-a.x, a.y) * rot;
    return tc;
}
vec3 g_emission = vec3(0.0);
float g_mask = 1.0;
void apply(int i, vec4 t) {
    if (slotKind[i].x == 0) {
        if (t.a > 0.1) g_emission += t.rgb;
    } else {
        float lum = dot(t.rgb, vec3(0.2126, 0.7152, 0.0722));
        int mode = slotKind[i].y;
        float v = mode == 2 ? t.a : (mode == 1 ? 1.0 - lum : lum);
        g_mask *= clamp(v, 0.0, 1.0);
    }
}
void main() {
    if (numSlots > 0) apply(0, texture(slot0, calcTexCoords(0, TexCoords)));
    if (numSlots > 1) apply(1, texture(slot1, calcTexCoords(1, TexCoords)));
    if (numSlots > 2) apply(2, texture(slot2, calcTexCoords(2, TexCoords)));
    if (numSlots > 3) apply(3, texture(slot3, calcTexCoords(3, TexCoords)));
    // Same cut-out rule as the default shader: pixels it drops (fully
    // masked or fully transparent) neither glow nor hide what's behind.
    if (materialAlpha * g_mask < 0.004) discard;
    FragColor = vec4((glowColor + g_emission) * g_mask, 1.0);
}
)";

// Full-screen triangle from gl_VertexID - no vertex buffer needed.
const char *kQuadVS = R"(#version 330 core
out vec2 uv;
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

// 9-tap Gaussian done in 5 fetches by sampling between texels (linear
// filtering does the in-between weighting).
const char *kBlurFS = R"(#version 330 core
in vec2 uv;
out vec4 FragColor;
uniform sampler2D src;
uniform vec2 dir; // one texel along the blur direction, times spread
void main() {
    vec3 c = texture(src, uv).rgb * 0.2270270270;
    c += texture(src, uv + dir * 1.3846153846).rgb * 0.3162162162;
    c += texture(src, uv - dir * 1.3846153846).rgb * 0.3162162162;
    c += texture(src, uv + dir * 3.2307692308).rgb * 0.0702702703;
    c += texture(src, uv - dir * 3.2307692308).rgb * 0.0702702703;
    FragColor = vec4(c, 1.0);
}
)";

// Additive, premultiplied: colour is light added on top, alpha is how
// strongly it covers what's behind (so it shows on a transparent
// window too). Blend: ONE, ONE for colour; ONE, ONE_MINUS_SRC_ALPHA for
// alpha.
const char *kCompositeFS = R"(#version 330 core
in vec2 uv;
out vec4 FragColor;
uniform sampler2D glow;
uniform float intensity;
void main() {
    vec3 g = min(texture(glow, uv).rgb * intensity, vec3(1.0));
    float a = max(g.r, max(g.g, g.b));
    FragColor = vec4(g, a);
}
)";

// The glow buffers sample at texture units 0/1 (and the emission
// textures at 0..3); drawMesh() rebinds every unit it uses on each
// draw, so nothing here has to be put back for the next frame.

// Like CreateShaderProgram() (shader.cpp), but checks both stages and
// logs through spdlog, so a driver that rejects one of these shaders
// turns the effect off cleanly instead of linking a half program.
GLuint buildProgram(const char *label, const char *vs, const char *fs) {
  auto compile = [&](GLenum type, const char *src) -> GLuint {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    GLint ok = GL_FALSE;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
      char log[1024] = {0};
      glGetShaderInfoLog(sh, sizeof(log) - 1, nullptr, log);
      spdlog::error("Glow: {} {} shader failed to compile: {}", label,
                    type == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
      glDeleteShader(sh);
      return 0;
    }
    return sh;
  };
  GLuint v = compile(GL_VERTEX_SHADER, vs);
  GLuint f = compile(GL_FRAGMENT_SHADER, fs);
  if (!v || !f) {
    if (v)
      glDeleteShader(v);
    if (f)
      glDeleteShader(f);
    return 0;
  }
  GLuint prog = glCreateProgram();
  glAttachShader(prog, v);
  glAttachShader(prog, f);
  glLinkProgram(prog);
  glDeleteShader(v);
  glDeleteShader(f);
  GLint ok = GL_FALSE;
  glGetProgramiv(prog, GL_LINK_STATUS, &ok);
  if (!ok) {
    char log[1024] = {0};
    glGetProgramInfoLog(prog, sizeof(log) - 1, nullptr, log);
    spdlog::error("Glow: {} program failed to link: {}", label, log);
    glDeleteProgram(prog);
    return 0;
  }
  return prog;
}

bool ensureResources(GlowRenderer &r, int w, int h) {
  if (r.failed)
    return false;
  if (!r.mesh_prog) {
    r.mesh_prog = buildProgram("mesh", kMeshVS, kMeshFS);
    r.blur_prog = buildProgram("blur", kQuadVS, kBlurFS);
    r.composite_prog = buildProgram("composite", kQuadVS, kCompositeFS);
    glGenVertexArrays(1, &r.empty_vao);
    if (!r.mesh_prog || !r.blur_prog || !r.composite_prog) {
      spdlog::error("Glow: shader setup failed, glow effect disabled");
      r.failed = true;
      return false;
    }
  }
  if (r.width == w && r.height == h && r.fbo[0])
    return true;

  if (!r.fbo[0]) {
    glGenFramebuffers(2, r.fbo);
    glGenTextures(2, r.tex);
    glGenRenderbuffers(1, &r.depth_rb);
  }
  for (int i = 0; i < 2; ++i) {
    glBindTexture(GL_TEXTURE_2D, r.tex[i]);
    // 16-bit float so overlapping highlights + emission can go past
    // 1.0 before the blur spreads them out, instead of clipping.
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT,
                 nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindFramebuffer(GL_FRAMEBUFFER, r.fbo[i]);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           r.tex[i], 0);
  }
  glBindRenderbuffer(GL_RENDERBUFFER, r.depth_rb);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
  glBindFramebuffer(GL_FRAMEBUFFER, r.fbo[0]);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                            GL_RENDERBUFFER, r.depth_rb);
  GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if (status != GL_FRAMEBUFFER_COMPLETE) {
    spdlog::error("Glow: framebuffer incomplete (0x{:x}), glow effect "
                  "disabled",
                  (unsigned)status);
    r.failed = true;
    return false;
  }
  r.width = w;
  r.height = h;
  spdlog::debug("Glow: buffers resized to {}x{}", w, h);
  return true;
}

struct SavedState {
  GLint draw_fbo = 0, read_fbo = 0, program = 0, vao = 0, active_tex = 0;
  GLint viewport[4] = {0, 0, 0, 0};
  GLint polygon_mode[2] = {GL_FILL, GL_FILL};
  GLint blend_src_rgb = 0, blend_dst_rgb = 0, blend_src_a = 0,
        blend_dst_a = 0;
  GLboolean blend = GL_FALSE, depth = GL_FALSE, cull = GL_FALSE;

  void save() {
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fbo);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active_tex);
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(GL_POLYGON_MODE, polygon_mode);
    glGetIntegerv(GL_BLEND_SRC_RGB, &blend_src_rgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &blend_dst_rgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &blend_src_a);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &blend_dst_a);
    blend = glIsEnabled(GL_BLEND);
    depth = glIsEnabled(GL_DEPTH_TEST);
    cull = glIsEnabled(GL_CULL_FACE);
  }
  void restore() const {
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw_fbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read_fbo);
    glUseProgram((GLuint)program);
    glBindVertexArray((GLuint)vao);
    glActiveTexture((GLenum)active_tex);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glPolygonMode(GL_FRONT_AND_BACK, (GLenum)polygon_mode[0]);
    glBlendFuncSeparate((GLenum)blend_src_rgb, (GLenum)blend_dst_rgb,
                        (GLenum)blend_src_a, (GLenum)blend_dst_a);
    blend ? glEnable(GL_BLEND) : glDisable(GL_BLEND);
    depth ? glEnable(GL_DEPTH_TEST) : glDisable(GL_DEPTH_TEST);
    cull ? glEnable(GL_CULL_FACE) : glDisable(GL_CULL_FACE);
  }
};

void uniformMat4(GLuint prog, const char *name, const glm::mat4 &m) {
  glUniformMatrix4fv(glGetUniformLocation(prog, name), 1, GL_FALSE,
                     glm::value_ptr(m));
}

void drawGlowSources(GlowRenderer &r, const GlowSettings &s, const Model &m,
                     const glm::vec4 &globalHighlightColor,
                     const glm::mat4 &view, const glm::mat4 &projection) {
  GLuint p = r.mesh_prog;
  glUseProgram(p);
  uniformMat4(p, "view", view);
  uniformMat4(p, "projection", projection);

  static const char *const kSamplers[4] = {"slot0", "slot1", "slot2",
                                           "slot3"};
  static const char *const kKind[4] = {"slotKind[0]", "slotKind[1]",
                                       "slotKind[2]", "slotKind[3]"};
  static const char *const kXform[4] = {"slotXform[0]", "slotXform[1]",
                                        "slotXform[2]", "slotXform[3]"};
  static const char *const kXform2[4] = {"slotXform2[0]", "slotXform2[1]",
                                         "slotXform2[2]", "slotXform2[3]"};
  for (int i = 0; i < 4; ++i)
    glUniform1i(glGetUniformLocation(p, kSamplers[i]), i);

  for (int i = 0; i < (int)m.meshes.size(); ++i) {
    const Mesh &mesh = m.meshes[i];
    if (!mesh.vao)
      continue;
    MeshGlow g = computeMeshGlow(
        mesh, effectiveHighlightColor(mesh, globalHighlightColor),
        &m.globalTextures, s);
    if (!g.drawn)
      continue;

    // Emission textures (only when emission glow is on) and Alpha
    // Masks (always, so cut-out parts don't glow or block glow).
    int numSlots = 0;
    for (const Texture *t : selectEffectiveTextures(
             mesh.use_custom_textures, mesh.textures, &m.globalTextures, 16)) {
      bool isEmission = t->type == kEmissionType && g.use_emission;
      bool isMask = t->type == kAlphaMaskType;
      if ((!isEmission && !isMask) || t->id == 0 || numSlots >= 4)
        continue;
      glActiveTexture(GL_TEXTURE0 + numSlots);
      glBindTexture(GL_TEXTURE_2D, t->id);
      glUniform2i(glGetUniformLocation(p, kKind[numSlots]), isMask ? 1 : 0,
                  t->alphaMaskMode);
      glUniform4f(glGetUniformLocation(p, kXform[numSlots]), t->offsetX,
                  t->offsetY, t->scaleX, t->scaleY);
      glUniform3f(glGetUniformLocation(p, kXform2[numSlots]), t->rotation,
                  t->flipX ? 1.0f : 0.0f, t->flipY ? 1.0f : 0.0f);
      ++numSlots;
    }
    glUniform1i(glGetUniformLocation(p, "numSlots"), numSlots);
    const Material &mat = !mesh.use_custom_material ? m.globalMaterial
                                                    : mesh.material;
    glUniform1f(glGetUniformLocation(p, "materialAlpha"), mat.alpha);
    glUniform3f(glGetUniformLocation(p, "glowColor"), g.color.r,
                g.color.g, g.color.b);
    uniformMat4(p, "model", getMeshFinalMatrix(m, i, m.motion_matrix));
    glBindVertexArray(mesh.vao);
    glDrawElements(GL_TRIANGLES, mesh.elements, GL_UNSIGNED_INT, 0);
  }
}

} // namespace

void renderGlow(GlowRenderer &r, const GlowSettings &s, const Model &m,
                const glm::vec4 &globalHighlightColor, const glm::mat4 &view,
                const glm::mat4 &projection, int framebufferWidth,
                int framebufferHeight) {
  if (framebufferWidth <= 0 || framebufferHeight <= 0)
    return;
  if (!anyMeshGlows(m, globalHighlightColor, s))
    return;

  SavedState st;
  st.save();

  int gw = glowBufferDim(framebufferWidth);
  int gh = glowBufferDim(framebufferHeight);
  if (!ensureResources(r, gw, gh)) {
    st.restore();
    return;
  }

  // 1. Glow sources into fbo[0], with depth so the body hides what's
  //    behind it.
  glBindFramebuffer(GL_FRAMEBUFFER, r.fbo[0]);
  glViewport(0, 0, gw, gh);
  glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
  glDisable(GL_BLEND);
  glDisable(GL_CULL_FACE);
  glEnable(GL_DEPTH_TEST);
  glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
  drawGlowSources(r, s, m, globalHighlightColor, view, projection);

  // 2. Blur, ping-ponging fbo[0] <-> fbo[1]. Each pass widens the
  //    spread a bit so a few passes cover a large halo cheaply.
  glDisable(GL_DEPTH_TEST);
  glBindVertexArray(r.empty_vao);
  glUseProgram(r.blur_prog);
  glUniform1i(glGetUniformLocation(r.blur_prog, "src"), 0);
  glActiveTexture(GL_TEXTURE0);
  GLint dirLoc = glGetUniformLocation(r.blur_prog, "dir");
  int passes = glowBlurPasses(s.size);
  for (int pass = 0; pass < passes; ++pass) {
    float spread = 1.0f + 0.5f * (float)pass;
    // horizontal: tex[0] -> fbo[1]
    glBindFramebuffer(GL_FRAMEBUFFER, r.fbo[1]);
    glBindTexture(GL_TEXTURE_2D, r.tex[0]);
    glUniform2f(dirLoc, spread / (float)gw, 0.0f);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    // vertical: tex[1] -> fbo[0]
    glBindFramebuffer(GL_FRAMEBUFFER, r.fbo[0]);
    glBindTexture(GL_TEXTURE_2D, r.tex[1]);
    glUniform2f(dirLoc, 0.0f, spread / (float)gh);
    glDrawArrays(GL_TRIANGLES, 0, 3);
  }

  // 3. Add onto the window's own framebuffer.
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)st.draw_fbo);
  glViewport(st.viewport[0], st.viewport[1], st.viewport[2], st.viewport[3]);
  glEnable(GL_BLEND);
  glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glUseProgram(r.composite_prog);
  glUniform1i(glGetUniformLocation(r.composite_prog, "glow"), 0);
  glUniform1f(glGetUniformLocation(r.composite_prog, "intensity"),
              s.intensity);
  glBindTexture(GL_TEXTURE_2D, r.tex[0]);
  glDrawArrays(GL_TRIANGLES, 0, 3);

  st.restore();
}

void destroyGlowRenderer(GlowRenderer &r) {
  if (r.fbo[0])
    glDeleteFramebuffers(2, r.fbo);
  if (r.tex[0])
    glDeleteTextures(2, r.tex);
  if (r.depth_rb)
    glDeleteRenderbuffers(1, &r.depth_rb);
  if (r.mesh_prog)
    glDeleteProgram(r.mesh_prog);
  if (r.blur_prog)
    glDeleteProgram(r.blur_prog);
  if (r.composite_prog)
    glDeleteProgram(r.composite_prog);
  if (r.empty_vao)
    glDeleteVertexArrays(1, &r.empty_vao);
  r = GlowRenderer{};
}

void drawGlowSettingsUI(GlowSettings &s) {
  ImGui::PushID("glow_fx");
  ImGui::Checkbox("Glow Effect", &s.enabled);
  ImGui::SetItemTooltip(
      "Adds a soft glow around pressed/highlighted parts and emission "
      "textures (great for custom RGB lights). Off costs nothing; on, it "
      "only runs while something is glowing. Works with the transparent "
      "background too.");
  if (s.enabled) {
    ImGui::Indent();
    ImGui::SliderFloat("Glow Intensity", &s.intensity, kGlowIntensityMin,
                       kGlowIntensityMax, "%.2f");
    ImGui::SetItemTooltip("How bright the glow is. Ctrl+click to type a "
                          "value.");
    ImGui::SliderFloat("Glow Size", &s.size, kGlowSizeMin, kGlowSizeMax,
                       "%.2f");
    ImGui::SetItemTooltip("How far the glow spreads around a part.");
    ImGui::Checkbox("Glow on highlights", &s.from_highlights);
    ImGui::SetItemTooltip("Pressed/highlighted parts glow in their "
                          "highlight colour.");
    ImGui::SameLine();
    ImGui::Checkbox("Glow on emission textures", &s.from_emission);
    ImGui::SetItemTooltip("Parts with an Emission texture glow in the "
                          "texture's colours.");
    ImGui::Unindent();
    clampGlowSettings(s);
  }
  ImGui::PopID();
}
