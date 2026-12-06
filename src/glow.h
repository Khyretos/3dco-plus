#ifndef GLOW_H
#define GLOW_H

// Glow (bloom) effect - the GL half. See glow_logic.h for the settings
// and the per-mesh rules.
//
// How it works, per frame, only while the effect is on and something
// is actually glowing:
//   1. Draw every visible mesh into a small offscreen buffer (1/4 of
//      the window in each direction) with its own depth buffer:
//      glowing parts write their glow colour, everything else writes
//      black, so the controller body still hides glowing parts behind
//      it.
//   2. Blur that buffer (separable Gaussian, ping-pong, 1-8 passes).
//   3. Add the blurred result on top of the window. Colour is added;
//      alpha grows with the glow's brightness, so on a transparent
//      overlay the halo shows over the desktop as well (output stays
//      premultiplied, like the rest of the window).
//
// One GlowRenderer per controller window: GL objects belong to the
// context they were created in, and every controller window has its
// own.

#include "glow_logic.h"

struct GlowRenderer {
  GLuint fbo[2] = {0, 0};
  GLuint tex[2] = {0, 0};
  GLuint depth_rb = 0;
  GLuint mesh_prog = 0;
  GLuint blur_prog = 0;
  GLuint composite_prog = 0;
  GLuint empty_vao = 0;
  int width = 0;
  int height = 0;
  bool failed = false; // shader/FBO setup failed once: stay off
};

// Draws the glow on top of whatever is currently bound for drawing
// (the window's framebuffer). Restores the GL state it touches. Does
// nothing when the effect is off or no mesh glows.
void renderGlow(GlowRenderer &r, const GlowSettings &s, const Model &m,
                const glm::vec4 &globalHighlightColor, const glm::mat4 &view,
                const glm::mat4 &projection, int framebufferWidth,
                int framebufferHeight);

// Frees the GL objects. The window's context must be current.
void destroyGlowRenderer(GlowRenderer &r);

// The "Glow" controls for the settings window.
void drawGlowSettingsUI(GlowSettings &s);

#endif // GLOW_H
