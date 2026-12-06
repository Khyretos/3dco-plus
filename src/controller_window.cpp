#if defined(_WIN32)
#define GLFW_EXPOSE_NATIVE_WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include <cstring>
#include <nlohmann/json.hpp> // already included, but ensure it's here

#include "app_fonts.h"
#include "controller_window.h"
#include "cube_info.h"
#include "icon_data.h"
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include "keyboard_input.h"
#include "settings.h"
#include "settings_window.h"
#include "shader.h"
#include "shaders.h"
#include <SDL3/SDL_joystick.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <set>
#include <spdlog/spdlog.h>
#include <unordered_map>

#ifdef __linux__ // or just #ifndef _WIN32
#include <fcntl.h>
#endif

extern unsigned selected_tab;
extern int selected_mesh;
extern std::vector<window_tab> tabs;
std::string get_top_folder(std::string path);

extern bool g_log_controller;
extern bool g_log_keyboard;
extern bool g_log_mouse;

extern std::string config_base_path;
extern bool gQuit;
extern GLFWwindow *glfw_settings_window;
extern std::vector<controller_window> windows;

#if defined(_WIN32)
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include <windows.h>
#include <windowsx.h>
#endif

// Forward declarations for network functions
void shutdownNetwork(controller_window &w);
void initNetwork(controller_window &w);
void logNetworkMessage(controller_window &w, const std::string &direction,
                       const std::string &address, int port,
                       const std::string &jsonStr);

// ------------------------------------------------------------------
// Set window click-through (mouse passthrough).
//
// This used to try to avoid GLFW_MOUSE_PASSTHROUGH on Windows (which sets
// WS_EX_TRANSPARENT on the GLFW window) by overriding WM_NCHITTEST to
// return HTTRANSPARENT instead. That doesn't work at all: per Microsoft's
// own WM_NCHITTEST documentation, HTTRANSPARENT only forwards the
// hit-test to another window "in the same thread" - it can never route a
// click to a different process, which is exactly what this feature needs
// (clicking through to a game).
//
// It turned out GLFW_MOUSE_PASSTHROUGH/WS_EX_TRANSPARENT on the GLFW
// window directly has a worse problem than the DWM recompositing
// overhead we originally built the WM_NCHITTEST detour to dodge:
// WS_EX_TRANSPARENT makes a window's presentation depend on DWM actively
// resolving a live recompositing dependency against whatever's behind
// it. Windows' Fullscreen Optimizations feature hands control of the
// display to a foreground borderless-fullscreen game and lets DWM step
// back from its normal compositing duties - and with that dependency
// unresolved, input froze completely (confirmed on NVIDIA specifically
// in that mode), which a much simpler earlier version of this app
// (before it had a click-through feature at all, so no WS_EX_TRANSPARENT
// usage anywhere) never did - it just ran slowly there instead.
//
// So on Windows, click-through never touches the GLFW window's own
// WS_EX_TRANSPARENT at all anymore: the layered companion window (see
// createCompanionWindow(), now created unconditionally for every
// controller window - see createControllerWindow()) is what's actually
// visible and receiving input, and this applies WS_EX_TRANSPARENT to
// THAT window instead, via plain SetWindowLongPtr (it isn't a GLFW
// window, so glfwSetWindowAttrib can't touch it anyway).
// UpdateLayeredWindow-based presentation has no equivalent live DWM
// dependency - we hand Windows a finished bitmap directly - so it isn't
// subject to the same stall. The GLFW_MOUSE_PASSTHROUGH branch below
// only ever runs on Linux/macOS (no companion window there - GLFW's
// native transparent framebuffer works fine, and this class of Windows
// Fullscreen-Optimizations problem doesn't apply), or as a fallback if
// the companion window failed to be created for some reason.
// ------------------------------------------------------------------
// See this function's own doc comment in controller_window.h for the
// full explanation of why it exists.
static GLFWwindow *g_gladLoadedFor = nullptr;

namespace {
// A handful of GLAD entry points spanning GL 1.0 through 3.0, compared
// between contexts to tell whether a context's function pointers match
// the ones already loaded.
struct GladProbe {
  void *p[8];
  bool operator==(const GladProbe &o) const {
    return std::equal(std::begin(p), std::end(p), std::begin(o.p));
  }
};
GladProbe captureGladProbe() {
  return {{(void *)glad_glClear, (void *)glad_glDrawArrays,
           (void *)glad_glActiveTexture, (void *)glad_glCreateShader,
           (void *)glad_glUniformMatrix4fv, (void *)glad_glGenVertexArrays,
           (void *)glad_glBindFramebuffer, (void *)glad_glGetStringi}};
}
// The pointer set loaded for the first context, and whether each
// window's context resolved to exactly that set. Reloading GLAD is not
// free - hundreds of glfwGetProcAddress() lookups plus a scan of every
// extension string - and the main loop switches contexts several times
// per frame (Settings, every controller window, Input History, ...).
// In practice every context on the same GPU resolves to identical
// pointers (always, on GLX and macOS), so after one verifying reload
// per window, switching between such windows needs no reload at all.
// A window whose context ever resolves differently keeps getting a full
// reload on every switch, exactly as before.
bool g_gladBaselineSet = false;
GladProbe g_gladBaseline;
bool g_gladTableIsBaseline = false;
std::unordered_map<GLFWwindow *, bool> g_gladContextMatchesBaseline;
} // namespace

void makeContextCurrentSafe(GLFWwindow *window) {
  glfwMakeContextCurrent(window);
  if (window == g_gladLoadedFor)
    return; // GLAD's global table is already valid for this context
  auto known = g_gladContextMatchesBaseline.find(window);
  if (known != g_gladContextMatchesBaseline.end() && known->second &&
      g_gladTableIsBaseline) {
    g_gladLoadedFor = window; // same pointers as what's loaded - reuse
    return;
  }
  if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress)) {
    spdlog::error("makeContextCurrentSafe: failed to reload GLAD for a "
                  "context switch - GL calls against this context may not "
                  "work correctly.");
    g_gladLoadedFor = nullptr;
    g_gladTableIsBaseline = false;
    return; // don't mark it as loaded if the reload itself failed
  }
  g_gladLoadedFor = window;
  const GladProbe probe = captureGladProbe();
  if (!g_gladBaselineSet) {
    g_gladBaseline = probe;
    g_gladBaselineSet = true;
  }
  const bool matches = probe == g_gladBaseline;
  if (!matches && known == g_gladContextMatchesBaseline.end())
    spdlog::info("GL context for a new window resolved different function "
                 "pointers - GLAD will be reloaded on every switch to it.");
  g_gladContextMatchesBaseline[window] = matches;
  g_gladTableIsBaseline = matches;
}

void destroyWindowSafe(GLFWwindow *window) {
  if (!window)
    return;
  // A later window can be allocated at the same address - forget
  // everything known about this one's context first.
  g_gladContextMatchesBaseline.erase(window);
  if (g_gladLoadedFor == window)
    g_gladLoadedFor = nullptr;
  glfwDestroyWindow(window);
}

void setWindowClickThrough(GLFWwindow *window, bool enable) {
#if defined(_WIN32)
  for (auto &w : windows) {
    HWND hwnd = nullptr;
    if (w.glfw_window == window && w.transparent_overlay.hwnd) {
      hwnd = (HWND)w.transparent_overlay.hwnd;
    } else if (w.input_history_glfw_window == window &&
               w.input_history_overlay.hwnd) {
      // Same idea, for the Input History window's own companion -
      // without this, toggling its Click-Through setting would only
      // ever affect the hidden GLFW window underneath, never the
      // companion HWND that's actually visible/clickable once the
      // companion exists.
      hwnd = (HWND)w.input_history_overlay.hwnd;
    }
    if (hwnd) {
      LONG_PTR ex_style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
      if (enable)
        ex_style |= WS_EX_TRANSPARENT;
      else
        ex_style &= ~WS_EX_TRANSPARENT;
      SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex_style);
      spdlog::debug("Overlay window click-through set to {}", enable);
      return;
    }
  }
#endif
#if defined(GLFW_MOUSE_PASSTHROUGH) // GLFW 3.4+
  glfwSetWindowAttrib(window, GLFW_MOUSE_PASSTHROUGH,
                      enable ? GLFW_TRUE : GLFW_FALSE);
  spdlog::debug("Mouse passthrough set to {}", enable);
#else
  (void)window;
  (void)enable;
  spdlog::warn("Click‑through not supported: GLFW < 3.4");
#endif
}

// ------------------------------------------------------------------
// On-the-fly Click-Through/Drag-to-Move shortcuts - see
// drag_to_move_shortcut's doc comment in controller_window.h for the
// full picture, and each function's own declaration there.
// ------------------------------------------------------------------
bool isMouseGloballyHoveringWindow(GLFWwindow *window) {
  if (!window)
    return false;
  // See g_shortcut_monitoring_enabled's own doc comment
  // (settings_window.cpp) - deliberately not a real hover check
  // (comparing the cursor's global position against this window's own
  // screen rectangle) anymore. That used to be how this worked on
  // Windows/X11 (falling back to this flag only on Wayland, which
  // can't report a window's own position at all), but kept two
  // different code paths doing conceptually the same job depending on
  // platform. Unified onto this single flag everywhere instead: with
  // it off (the default), shortcuts never fire on any platform; with
  // it on, they fire globally rather than scoped to whichever window
  // happens to be under the cursor.
  return g_shortcut_monitoring_enabled;
}

// getShortcutKind() itself now lives in shortcut_logic.cpp (pure, no
// GlobalKeyboard dependency, so it's called directly by its own
// tests). isShortcutPhysicallyActive() here is a thin wrapper over
// isShortcutPhysicallyActiveGeneric() (shortcut_logic.h), supplying
// the two real, live-hardware checks that function is templated on -
// see that header's own doc comment for why the mapping logic itself
// is what's tested, not these two real calls.
bool isShortcutPhysicallyActive(int shortcutId) {
  return isShortcutPhysicallyActiveGeneric(
      shortcutId, [](SDL_Scancode sc) { return GlobalKeyboard::isPressed(sc); },
      [](int button) { return GlobalKeyboard::isMouseButtonPressed(button); });
}

bool updateShortcutToggle(bool &persistentValue, bool &wasActiveLastFrame,
                          int shortcutId, GLFWwindow *window,
                          bool *outIsCurrentlyHeld) {
  ShortcutKind kind = getShortcutKind(shortcutId);
  if (kind == ShortcutKind::None) {
    wasActiveLastFrame = false;
    if (outIsCurrentlyHeld)
      *outIsCurrentlyHeld = false;
    return persistentValue;
  }
  bool active = isMouseGloballyHoveringWindow(window) &&
                isShortcutPhysicallyActive(shortcutId);
  if (outIsCurrentlyHeld)
    *outIsCurrentlyHeld = active;
  bool effective = persistentValue;
  if (kind == ShortcutKind::Hold) {
    // Live override for exactly as long as it's held - the stored
    // setting itself is never touched, so releasing the key/button
    // always reverts to whatever it actually was.
    if (active)
      effective = !persistentValue;
  } else { // Discrete
    // Edge-triggered: only the frame the key/button first goes down
    // flips the stored setting, not every frame it happens to still
    // be held.
    if (active && !wasActiveLastFrame) {
      persistentValue = !persistentValue;
      effective = persistentValue;
    }
  }
  wasActiveLastFrame = active;
  return effective;
}

// ------------------------------------------------------------------
// Network helper functions (UDP/TCP sender & receiver)
// ------------------------------------------------------------------
static const std::unordered_map<std::string, SDL_Scancode> &getKeyNameMap();

// Maps a mouse-button binding value ("mouse_left" ... "mouse_8") to its
// button index, or -1 if it isn't a mouse-button binding.
static int mouseButtonIndex(const std::string &value) {
  if (value == "mouse_left") return 0;
  if (value == "mouse_right") return 1;
  if (value == "mouse_middle") return 2;
  if (value == "mouse_4") return 3;
  if (value == "mouse_5") return 4;
  if (value == "mouse_6") return 5;
  if (value == "mouse_7") return 6;
  if (value == "mouse_8") return 7;
  return -1;
}

void applyNetworkInputToMeshes(controller_window &w) {
  for (int meshIdx = 0; meshIdx < (int)w.model.meshes.size(); ++meshIdx) {
    Mesh &mesh = w.model.meshes[meshIdx];
    if (mesh.inputBinding.empty())
      continue;

    size_t colon = mesh.inputBinding.find(':');
    if (colon == std::string::npos)
      continue;
    std::string type = mesh.inputBinding.substr(0, colon);
    std::string value = mesh.inputBinding.substr(colon + 1);

    mesh.press = 0.0f;
    mesh.stick_X = 0.0f;
    mesh.stick_Y = 0.0f;
    mesh.pull = 0.0f;
    mesh.highlight_value = 0.0f;
    mesh.touch_state = 0;
    mesh.touch_X = 0.5f;
    mesh.touch_Y = 0.5f;

    if (type == "gamepad" || type == "joystick") {
      bool useRaw = (type == "joystick");
      if (value == "leftstick") {
        float lx = useRaw ? w.net_joystick_axes[0] : w.net_gamepad_axes[0];
        float ly = useRaw ? w.net_joystick_axes[1] : w.net_gamepad_axes[1];
        if (mesh.invert) {
          lx = -lx;
          ly = -ly;
        }
        mesh.stick_X = lx * 32767.0f;
        mesh.stick_Y = ly * 32767.0f;
        mesh.highlight_value = (fabs(lx) > 0.1f || fabs(ly) > 0.1f)
                                   ? std::max(fabs(lx), fabs(ly)) * 1.2f
                                   : 0.0f;
        continue;
      }
      if (value == "rightstick") {
        float rx = useRaw ? w.net_joystick_axes[2] : w.net_gamepad_axes[2];
        float ry = useRaw ? w.net_joystick_axes[3] : w.net_gamepad_axes[3];
        if (mesh.invert) {
          rx = -rx;
          ry = -ry;
        }
        mesh.stick_X = rx * 32767.0f;
        mesh.stick_Y = ry * 32767.0f;
        mesh.highlight_value = (fabs(rx) > 0.1f || fabs(ry) > 0.1f)
                                   ? std::max(fabs(rx), fabs(ry)) * 1.2f
                                   : 0.0f;
        continue;
      }
      // Touchpad bindings
      if (type == "gamepad" && value.rfind("touch", 0) == 0) {
        std::string rest = value.substr(5);
        size_t underscore1 = rest.find('_');
        if (underscore1 != std::string::npos) {
          int touchpadIdx = std::stoi(rest.substr(0, underscore1));
          std::string rest2 = rest.substr(underscore1 + 1);
          size_t underscore2 = rest2.find('_');
          if (underscore2 == std::string::npos) {
            // Combined: touchX_fY
            int fingerIdx = std::stoi(rest2.substr(1));
            if (touchpadIdx >= 0 && touchpadIdx < 4 && fingerIdx >= 0 &&
                fingerIdx < 2) {
              auto &ts = w.touchpad_data[touchpadIdx][fingerIdx];
              if (ts.down) {
                float x = ts.x;
                float y = ts.y;
                if (mesh.invert) {
                  x = 1.0f - x;
                  y = 1.0f - y;
                }
                mesh.touch_X = x;
                mesh.touch_Y = y;
                mesh.touch_state = 1;
                mesh.glow_intensity = 1.0f;
              } else {
                mesh.touch_state = 0;
                mesh.glow_intensity = 0.0f;
              }
            }
          } else {
            int fingerIdx = std::stoi(rest2.substr(0, underscore2));
            char axis = rest2.back();
            if (touchpadIdx >= 0 && touchpadIdx < 4 && fingerIdx >= 0 &&
                fingerIdx < 2) {
              auto &ts = w.touchpad_data[touchpadIdx][fingerIdx];
              if (ts.down) {
                float val = (axis == 'x') ? ts.x : ts.y;
                if (mesh.invert)
                  val = 1.0f - val;
                if (axis == 'x')
                  mesh.touch_X = val;
                else
                  mesh.touch_Y = val;
                mesh.touch_state = 1;
                mesh.glow_intensity = 1.0f;
              } else {
                mesh.touch_state = 0;
                mesh.glow_intensity = 0.0f;
              }
            }
          }
        }
        continue; // skip rest of loop
      }

      if (value.empty())
        continue;
      char prefix = value[0];
      if (prefix == 'b') {
        int num = std::stoi(value.substr(1));
        bool pressed =
            useRaw ? w.net_joystick_buttons[num] : w.net_gamepad_buttons[num];
        if (mesh.invert)
          pressed = !pressed;
        mesh.press = pressed ? 1.0f : 0.0f;
        mesh.highlight_value = mesh.press;
      } else if (prefix == 'a') {
        int num = std::stoi(value.substr(1));
        float axisVal =
            useRaw ? w.net_joystick_axes[num] : w.net_gamepad_axes[num];
        if (mesh.invert)
          axisVal = -axisVal;
        mesh.travel_value = fabs(axisVal);
        mesh.axis_highlight_value = axisVal;
        mesh.highlight_value = fabs(axisVal);
        if (num == 4 || num == 5) { // triggers
          float val = std::max(0.0f, std::min(1.0f, axisVal));
          mesh.pull = val * 32767.0f;
          mesh.press = val;
        }
      }
      // For hat etc., we can skip for now or implement similar.
    } else if (type == "keyboard") {
      // Bindings are stored lowercased ("key_w", "key_left shift"), the
      // same form applyMappingToMeshes() looks up - go through the same
      // map rather than comparing against SDL's mixed-case names.
      const auto &keyMap = getKeyNameMap();
      auto it = keyMap.find(value);
      if (it == keyMap.end())
        continue;
      bool pressed = w.net_keyboard_keys.count(it->second) > 0;
      if (mesh.invert)
        pressed = !pressed;
      mesh.press = pressed ? 1.0f : 0.0f;
      mesh.highlight_value = mesh.press;
      mesh.travel_value = mesh.press;
    } else if (type == "mouse") {
      if (value == "mouse_xy" || value == "mouse_x" || value == "mouse_y") {
        float dx = w.net_mouse_dx * w.mouse_sensitivity * 0.005f;
        float dy = w.net_mouse_dy * w.mouse_sensitivity * 0.005f;
        if (mesh.isTouchpoint) {
          mesh.touch_X += dx;
          mesh.touch_Y += dy;
          mesh.touch_X = std::max(0.0f, std::min(1.0f, mesh.touch_X));
          mesh.touch_Y = std::max(0.0f, std::min(1.0f, mesh.touch_Y));
          mesh.touch_state = 1;
          mesh.glow_intensity = 1.0f;
        } else {
          if (value == "mouse_x") {
            mesh.stick_X = std::max(-1.0f, std::min(1.0f, dx)) * 32767.0f;
          } else if (value == "mouse_y") {
            mesh.stick_Y = std::max(-1.0f, std::min(1.0f, dy)) * 32767.0f;
          } else {
            mesh.stick_X = std::max(-1.0f, std::min(1.0f, dx)) * 32767.0f;
            mesh.stick_Y = std::max(-1.0f, std::min(1.0f, dy)) * 32767.0f;
          }
          mesh.highlight_value =
              (fabs(dx) > 0.1f || fabs(dy) > 0.1f) ? 1.0f : 0.0f;
        }
      }
      // Scroll wheel - lit briefly per scroll tick, same as the local
      // path in applyMappingToMeshes().
      else if (value == "mouse_scroll_xy" || value == "mouse_scroll_x" ||
               value == "mouse_scroll_y") {
        bool scrolledX =
            value != "mouse_scroll_y" && fabs(w.net_scroll_dx) > 0.001f;
        bool scrolledY =
            value != "mouse_scroll_x" && fabs(w.net_scroll_dy) > 0.001f;
        if (scrolledX || scrolledY)
          w.scroll_highlight_until =
              glfwGetTime() + (double)w.scroll_highlight_duration_ms / 1000.0;
        bool lit = glfwGetTime() < w.scroll_highlight_until;
        mesh.press = lit ? 1.0f : 0.0f;
        mesh.highlight_value = mesh.press;
      }
      // mouse buttons
      else {
        int button = mouseButtonIndex(value);
        if (button >= 0) {
          bool pressed = w.net_mouse_buttons[button];
          if (mesh.invert)
            pressed = !pressed;
          mesh.press = pressed ? 1.0f : 0.0f;
          mesh.highlight_value = mesh.press;
          mesh.travel_value = mesh.press;
        }
      }
    }
  }
}

std::string buildNetworkStateJson(controller_window &w) {
  nlohmann::json j;
  j["type"] = "input";

  // ---- Gamepad (change detection) ----
  if (w.is_gamecontroller) {
    nlohmann::json gp = nlohmann::json::object();
    nlohmann::json changed_buttons = nlohmann::json::array();
    nlohmann::json changed_axes = nlohmann::json::array();

    for (int i = 0; i < 32; ++i) {
      if (w.net_gamepad_buttons[i] != w.last_sent_gamepad_buttons[i]) {
        changed_buttons.push_back(
            {{"index", i}, {"value", w.net_gamepad_buttons[i]}});
        w.last_sent_gamepad_buttons[i] = w.net_gamepad_buttons[i];
      }
    }
    for (int i = 0; i < 8; ++i) {
      if (fabs(w.net_gamepad_axes[i] - w.last_sent_gamepad_axes[i]) > 0.001f) {
        changed_axes.push_back(
            {{"index", i}, {"value", w.net_gamepad_axes[i]}});
        w.last_sent_gamepad_axes[i] = w.net_gamepad_axes[i];
      }
    }

    if (!changed_buttons.empty() || !changed_axes.empty()) {
      gp["buttons"] = changed_buttons;
      gp["axes"] = changed_axes;
      j["gamepad"] = gp;
    }
  }

  // ---- Raw Joystick ----
  if (w.sdl_joystick) {
    nlohmann::json joystick = nlohmann::json::object();
    nlohmann::json changed_buttons = nlohmann::json::array();
    nlohmann::json changed_axes = nlohmann::json::array();

    for (int i = 0; i < 128; ++i) {
      if (w.net_joystick_buttons[i] != w.last_sent_joystick_buttons[i]) {
        changed_buttons.push_back(
            {{"index", i}, {"value", w.net_joystick_buttons[i]}});
        w.last_sent_joystick_buttons[i] = w.net_joystick_buttons[i];
      }
    }
    for (int i = 0; i < 128; ++i) {
      if (fabs(w.net_joystick_axes[i] - w.last_sent_joystick_axes[i]) >
          0.001f) {
        changed_axes.push_back(
            {{"index", i}, {"value", w.net_joystick_axes[i]}});
        w.last_sent_joystick_axes[i] = w.net_joystick_axes[i];
      }
    }

    if (!changed_buttons.empty() || !changed_axes.empty()) {
      joystick["buttons"] = changed_buttons;
      joystick["axes"] = changed_axes;
      j["joystick"] = joystick;
    }
  }

  // ---- Keyboard (diff between current and last sent) ----
  {
    std::set<SDL_Scancode> current_keys = w.net_keyboard_keys;
    std::set<SDL_Scancode> all_keys;
    for (auto k : current_keys)
      all_keys.insert(k);
    for (auto k : w.last_sent_keyboard_keys)
      all_keys.insert(k);

    nlohmann::json changed_keys = nlohmann::json::array();
    for (auto k : all_keys) {
      bool now_pressed = current_keys.count(k) > 0;
      bool prev_pressed = w.last_sent_keyboard_keys.count(k) > 0;
      if (now_pressed != prev_pressed) {
        const char *name = SDL_GetScancodeName(k);
        changed_keys.push_back(
            {{"key", std::string("key_") + name}, {"pressed", now_pressed}});
      }
    }
    if (!changed_keys.empty())
      j["keyboard"] = changed_keys;

    w.last_sent_keyboard_keys = current_keys;
  }

  // ---- Mouse (accumulated deltas + button changes) ----
  // dx/dy and sx/sy are motion since the last packet (accumulated per
  // frame in controller_window_input()), so they are sent whenever
  // non-zero and then cleared - not diffed against the last packet,
  // which dropped steady movement (same delta twice = "no change").
  {
    nlohmann::json mouse = nlohmann::json::object();
    bool has_change = false;

    if (fabs(w.net_mouse_dx) > 0.001f || fabs(w.net_mouse_dy) > 0.001f) {
      mouse["dx"] = w.net_mouse_dx;
      mouse["dy"] = w.net_mouse_dy;
      has_change = true;
    }
    if (fabs(w.net_scroll_dx) > 0.001f || fabs(w.net_scroll_dy) > 0.001f) {
      mouse["sx"] = w.net_scroll_dx;
      mouse["sy"] = w.net_scroll_dy;
      has_change = true;
    }
    for (int i = 0; i < 8; ++i) {
      if (w.net_mouse_buttons[i] != w.last_sent_mouse_buttons[i]) {
        mouse["buttons"].push_back(
            {{"index", i}, {"value", w.net_mouse_buttons[i]}});
        has_change = true;
      }
    }

    if (has_change) {
      j["mouse"] = mouse;
      memcpy(w.last_sent_mouse_buttons, w.net_mouse_buttons,
             sizeof(w.last_sent_mouse_buttons));
    }
    w.net_mouse_dx = w.net_mouse_dy = 0.0f;
    w.net_scroll_dx = w.net_scroll_dy = 0.0f;
  }

  // ---- Gyro matrix (if enabled and changed) ----
  if (w.gyro_enabled) {
    bool changed = false;
    const float *mat = glm::value_ptr(w.gyro_matrix);
    for (int i = 0; i < 16; ++i) {
      if (fabs(mat[i] - w.last_sent_gyro_matrix[i]) > 0.0001f) {
        changed = true;
        break;
      }
    }
    if (changed) {
      j["gyro_matrix"] = std::vector<float>(mat, mat + 16);
      memcpy(w.last_sent_gyro_matrix, mat, sizeof(w.last_sent_gyro_matrix));
    }
  }

  // ---- Gyro reset (if reset button combo just pressed) ----
  if (w.network_gyro_reset) {
    j["gyro_reset"] = true;
    w.network_gyro_reset = false;
  }

  // ---- Touchpad (finger data changes) ----
  if (w.is_gamecontroller && w.sdl_controller) {
    nlohmann::json touchpads = nlohmann::json::array();
    for (int t = 0; t < 4; ++t) {
      for (int f = 0; f < 2; ++f) {
        auto &ts = w.touchpad_data[t][f];
        bool changed = false;
        if (ts.down != w.last_sent_touchpad_finger[t][f])
          changed = true;
        else if (ts.down &&
                 (fabs(ts.x - w.last_sent_touchpad_x[t][f]) > 0.001f ||
                  fabs(ts.y - w.last_sent_touchpad_y[t][f]) > 0.001f))
          changed = true;

        if (changed) {
          touchpads.push_back({{"touchpad", t},
                               {"finger", f},
                               {"down", ts.down},
                               {"x", ts.x},
                               {"y", ts.y}});
          w.last_sent_touchpad_finger[t][f] = ts.down;
          w.last_sent_touchpad_x[t][f] = ts.x;
          w.last_sent_touchpad_y[t][f] = ts.y;
        }
      }
    }
    if (!touchpads.empty())
      j["touchpads"] = touchpads;
  }

  return j.dump();
}

void applyNetworkStateJson(controller_window &w, const std::string &data) {
  try {
    auto j = nlohmann::json::parse(data);
    if (j["type"] != "input")
      return;

    // ---- Gamepad ----
    if (j.contains("gamepad")) {
      auto gp = j["gamepad"];
      if (gp.contains("buttons") && gp["buttons"].is_array()) {
        for (auto &btn : gp["buttons"]) {
          int idx = btn.value("index", -1);
          if (idx >= 0 && idx < 32)
            w.net_gamepad_buttons[idx] = btn.value("value", false);
        }
      }
      if (gp.contains("axes") && gp["axes"].is_array()) {
        for (auto &ax : gp["axes"]) {
          int idx = ax.value("index", -1);
          if (idx >= 0 && idx < 8)
            w.net_gamepad_axes[idx] = ax.value("value", 0.0f);
        }
      }
    }

    // ---- Joystick ----
    if (j.contains("joystick")) {
      auto js = j["joystick"];
      if (js.contains("buttons") && js["buttons"].is_array()) {
        for (auto &btn : js["buttons"]) {
          int idx = btn.value("index", -1);
          if (idx >= 0 && idx < 128)
            w.net_joystick_buttons[idx] = btn.value("value", false);
        }
      }
      if (js.contains("axes") && js["axes"].is_array()) {
        for (auto &ax : js["axes"]) {
          int idx = ax.value("index", -1);
          if (idx >= 0 && idx < 128)
            w.net_joystick_axes[idx] = ax.value("value", 0.0f);
        }
      }
    }

    // ---- Keyboard (changes) ----
    if (j.contains("keyboard") && j["keyboard"].is_array()) {
      for (auto &key : j["keyboard"]) {
        std::string k = key.value("key", "");
        bool pressed = key.value("pressed", false);
        // Sender uses SDL's own name ("key_W", "key_Left Shift");
        // lowercase it to match getKeyNameMap()'s keys.
        std::string lower;
        for (char c : k)
          lower.push_back((char)tolower((unsigned char)c));
        const auto &keyMap = getKeyNameMap();
        auto it = keyMap.find(lower);
        SDL_Scancode sc =
            it != keyMap.end() ? it->second : SDL_SCANCODE_UNKNOWN;
        if (sc != SDL_SCANCODE_UNKNOWN) {
          if (pressed)
            w.net_keyboard_keys.insert(sc);
          else
            w.net_keyboard_keys.erase(sc);
        }
      }
    }

    // ---- Mouse ----
    if (j.contains("mouse")) {
      auto mouse = j["mouse"];
      if (mouse.contains("dx"))
        w.net_mouse_dx = mouse["dx"].get<float>();
      if (mouse.contains("dy"))
        w.net_mouse_dy = mouse["dy"].get<float>();
      w.net_scroll_dx = mouse.value("sx", 0.0f);
      w.net_scroll_dy = mouse.value("sy", 0.0f);
      if (mouse.contains("buttons") && mouse["buttons"].is_array()) {
        for (auto &btn : mouse["buttons"]) {
          int idx = btn.value("index", -1);
          if (idx >= 0 && idx < 8)
            w.net_mouse_buttons[idx] = btn.value("value", false);
        }
      }
    }

    // ---- Gyro matrix ----
    if (j.contains("gyro_matrix") && j["gyro_matrix"].is_array() &&
        j["gyro_matrix"].size() == 16) {
      float mat[16];
      for (int i = 0; i < 16; ++i)
        mat[i] = j["gyro_matrix"][i].get<float>();
      w.gyro_matrix = glm::make_mat4(mat);
    }

    // ---- Gyro reset ----
    if (j.value("gyro_reset", false)) {
      w.gyro_matrix = glm::mat4(1.0f);
    }

    // ---- Touchpad ----
    if (j.contains("touchpads") && j["touchpads"].is_array()) {
      for (auto &tp : j["touchpads"]) {
        int t = tp.value("touchpad", -1);
        int f = tp.value("finger", -1);
        if (t >= 0 && t < 4 && f >= 0 && f < 2) {
          w.touchpad_data[t][f].down = tp.value("down", false);
          w.touchpad_data[t][f].x = tp.value("x", 0.0f);
          w.touchpad_data[t][f].y = tp.value("y", 0.0f);
        }
      }
    }

    // Apply inputs to meshes
    applyNetworkInputToMeshes(w);

    // Reset mouse/scroll deltas (they were consumed)
    w.net_mouse_dx = 0.0f;
    w.net_mouse_dy = 0.0f;
    w.net_scroll_dx = 0.0f;
    w.net_scroll_dy = 0.0f;

  } catch (const std::exception &e) {
    spdlog::warn("Failed to parse network JSON: {}", e.what());
  }
}

void initNetwork(controller_window &w) {
  shutdownNetwork(w); // clean any old sockets

  if (!w.network_enabled)
    return;

  w.network_connected = false;

  if (w.network_protocol == 0) { // UDP
    if (w.network_mode == 0) {   // sender
      w.network_socket = socket(AF_INET, SOCK_DGRAM, 0);
      if (w.network_socket < 0) {
        spdlog::error("UDP socket creation failed");
        return;
      }
      // Enable broadcast if IP is 255.255.255.255
      int broadcast = 1;
      setsockopt(w.network_socket, SOL_SOCKET, SO_BROADCAST,
                 (const char *)&broadcast, sizeof(broadcast));
    } else { // receiver
      w.network_socket = socket(AF_INET, SOCK_DGRAM, 0);
      sockaddr_in addr{};
      addr.sin_family = AF_INET;
      addr.sin_addr.s_addr = htonl(INADDR_ANY);
      addr.sin_port = htons(w.network_port);
      if (bind(w.network_socket, (sockaddr *)&addr, sizeof(addr)) < 0) {
        spdlog::error("UDP bind failed on port {}", w.network_port);
        shutdownNetwork(w);
        return;
      }
// Non-blocking
#ifdef _WIN32
      u_long mode = 1;
      ioctlsocket(w.network_socket, FIONBIO, &mode);
#else
      int flags = fcntl(w.network_socket, F_GETFL, 0);
      fcntl(w.network_socket, F_SETFL, flags | O_NONBLOCK);
#endif
    }
  } else {                     // TCP
    if (w.network_mode == 0) { // sender (connect to receiver)
      w.network_socket = socket(AF_INET, SOCK_STREAM, 0);
      if (w.network_socket < 0) {
        spdlog::error("TCP socket creation failed");
        return;
      }

      // Non-blocking BEFORE connect(), not after: a blocking connect()
      // to an unreachable host (receiver not running yet, wrong IP, a
      // firewall silently dropping the SYN - all routine in exactly
      // the dual-PC setup this feature targets) can block for the OS's
      // full TCP connect timeout, commonly 20+ seconds and longer on
      // some Windows configurations. sendNetworkState() below retries
      // this every 2 seconds while disconnected, and this whole app is
      // single-threaded (see Input()/Draw() in main.cpp) - a blocking
      // connect() here freezes rendering and input polling for that
      // entire duration, every single retry. Switching to non-blocking
      // first makes connect() return immediately with
      // EINPROGRESS/WSAEWOULDBLOCK instead of waiting; actual
      // completion is confirmed later via select() in
      // sendNetworkState(), which never blocks either.
#ifdef _WIN32
      u_long mode = 1;
      ioctlsocket(w.network_socket, FIONBIO, &mode);
#else
      int flags = fcntl(w.network_socket, F_GETFL, 0);
      fcntl(w.network_socket, F_SETFL, flags | O_NONBLOCK);
#endif

      sockaddr_in server_addr{};
      server_addr.sin_family = AF_INET;
      inet_pton(AF_INET, w.network_ip.c_str(), &server_addr.sin_addr);
      server_addr.sin_port = htons(w.network_port);

      int result = connect(w.network_socket, (sockaddr *)&server_addr,
                           sizeof(server_addr));
      bool in_progress;
#ifdef _WIN32
      in_progress = (result < 0 && WSAGetLastError() == WSAEWOULDBLOCK);
#else
      in_progress = (result < 0 && errno == EINPROGRESS);
#endif
      if (result < 0 && !in_progress) {
        spdlog::warn("TCP connect failed immediately, retrying later");
#ifdef _WIN32
        closesocket(w.network_socket);
#else
        close(w.network_socket);
#endif
        w.network_socket = -1;
        return;
      }
      // Connection is now in progress (or, rarely, completed
      // immediately) - sendNetworkState() confirms the actual outcome
      // via select() before ever attempting to send anything.
      w.network_tcp_connected = false;
      w.network_tcp_connecting = true;
    } else { // receiver (listen)
      w.network_listen_socket = socket(AF_INET, SOCK_STREAM, 0);
      sockaddr_in addr{};
      addr.sin_family = AF_INET;
      addr.sin_addr.s_addr = htonl(INADDR_ANY);
      addr.sin_port = htons(w.network_port);
      if (bind(w.network_listen_socket, (sockaddr *)&addr, sizeof(addr)) < 0) {
        spdlog::error("TCP bind failed on port {}", w.network_port);
        shutdownNetwork(w);
        return;
      }
      if (listen(w.network_listen_socket, 1) < 0) {
        spdlog::error("TCP listen failed");
        shutdownNetwork(w);
        return;
      }
// Non-blocking accept
#ifdef _WIN32
      u_long mode = 1;
      ioctlsocket(w.network_listen_socket, FIONBIO, &mode);
#else
      int flags = fcntl(w.network_listen_socket, F_GETFL, 0);
      fcntl(w.network_listen_socket, F_SETFL, flags | O_NONBLOCK);
#endif
    }
  }
  spdlog::info("Network {} initialized ({}://{}:{})",
               w.network_mode == 0 ? "sender" : "receiver",
               (w.network_protocol == 0 ? "UDP" : "TCP"), w.network_ip.c_str(),
               w.network_port);

  w.network_status =
      (w.network_mode == 0) ? 1 : 1; // both start as 'trying' (1)
}

void shutdownNetwork(controller_window &w) {
  if (w.network_socket >= 0) {
#ifdef _WIN32
    closesocket(w.network_socket);
#else
    close(w.network_socket);
#endif
    w.network_socket = -1;
  }
  if (w.network_listen_socket >= 0) {
#ifdef _WIN32
    closesocket(w.network_listen_socket);
#else
    close(w.network_listen_socket);
#endif
    w.network_listen_socket = -1;
  }
  w.network_tcp_connected = false;
  w.network_tcp_connecting = false;
  w.network_connected = false;
}

void sendNetworkState(controller_window &w) {
  if (!w.network_enabled || w.network_mode != 0)
    return;

  // ---- TCP: poll a non-blocking connect() for completion ----
  // select() with a zero timeout never blocks regardless of outcome -
  // this is what lets initNetwork() kick off connect() without
  // waiting for it, and still find out here whether it succeeded,
  // failed, or is still in progress, one frame at a time.
  if (w.network_protocol == 1 && w.network_tcp_connecting) {
    fd_set writefds;
    FD_ZERO(&writefds);
    FD_SET(w.network_socket, &writefds);
    timeval tv{0, 0};
    int sel =
        select((int)w.network_socket + 1, nullptr, &writefds, nullptr, &tv);
    if (sel > 0 && FD_ISSET(w.network_socket, &writefds)) {
      int err = 0;
      socklen_t len = sizeof(err);
      getsockopt(w.network_socket, SOL_SOCKET, SO_ERROR, (char *)&err, &len);
      w.network_tcp_connecting = false;
      if (err == 0) {
        w.network_tcp_connected = true;
        spdlog::info("TCP connected to {}:{}", w.network_ip, w.network_port);
      } else {
        spdlog::warn("TCP connect failed (error {}), retrying later", err);
#ifdef _WIN32
        closesocket(w.network_socket);
#else
        close(w.network_socket);
#endif
        w.network_socket = -1;
      }
    }
    // Still in progress (sel == 0): nothing to do yet, try again next
    // frame - still never blocking either way.
    return;
  }

  // ---- TCP: retry connection if disconnected ----
  if (w.network_protocol == 1 && w.network_socket < 0) {
    double now = glfwGetTime();
    if (now - w.network_last_reconnect_time > 2.0) {
      w.network_last_reconnect_time = now;
      initNetwork(w);
    }
    return;
  }

  // ---- Poll for incoming packets from the peer ----
  // This is what actually lets the sender detect the receiver being
  // alive - handshake acks, ongoing heartbeat acks (see
  // receiveNetworkState()), or for TCP, just any bytes at all. Must
  // run before the UDP handshake block below, which returns early
  // while waiting for exactly this.
  if (w.network_protocol == 0 && w.network_socket >= 0) {
    char in_buffer[4096];
    for (int i = 0; i < 8; ++i) {
      sockaddr_in from{};
      socklen_t from_len = sizeof(from);
      int len = recvfrom(w.network_socket, in_buffer, sizeof(in_buffer) - 1, 0,
                         (sockaddr *)&from, &from_len);
      if (len <= 0)
        break;
      in_buffer[len] = '\0';
      std::string data(in_buffer);
      if (data.find("\"type\":\"handshake_ack\"") != std::string::npos ||
          data.find("\"type\":\"heartbeat_ack\"") != std::string::npos) {
        w.network_handshake_ack = true;
        w.last_network_receive_time = glfwGetTime();
      }
    }
  } else if (w.network_socket >= 0) {
    char in_buffer[512];
    for (int i = 0; i < 8; ++i) {
      int len = recv(w.network_socket, in_buffer, sizeof(in_buffer) - 1, 0);
      if (len > 0) {
        w.last_network_receive_time = glfwGetTime();
      } else if (len == 0) {
        // Receiver closed the connection gracefully.
        spdlog::info("TCP receiver disconnected");
#ifdef _WIN32
        closesocket(w.network_socket);
#else
        close(w.network_socket);
#endif
        w.network_socket = -1;
        w.network_tcp_connected = false;
        w.network_connected = false;
        return;
      } else {
        break; // no more data available right now
      }
    }
  }

  // ---- UDP handshake ----
  if (w.network_protocol == 0 && !w.network_handshake_ack) {
    // Send handshake every 0.5 seconds until ack received
    double now = glfwGetTime();
    if (now - w.network_last_handshake_sent > 0.5) {
      w.network_last_handshake_sent = now;
      std::string hello = "{\"type\":\"handshake\"}";
      if (w.network_logging)
        logNetworkMessage(w, "HANDSHAKE", w.network_ip, w.network_port, hello);
      sockaddr_in addr{};
      addr.sin_family = AF_INET;
      inet_pton(AF_INET, w.network_ip.c_str(), &addr.sin_addr);
      addr.sin_port = htons(w.network_port);
      sendto(w.network_socket, hello.c_str(), hello.size(), 0,
             (sockaddr *)&addr, sizeof(addr));
    }
    return; // no actual data until ack
  }

  // ---- Send actual state ----
  std::string json = buildNetworkStateJson(w);

  if (w.network_logging)
    logNetworkMessage(w, "SEND", w.network_ip, w.network_port, json);

  if (w.network_protocol == 0) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    inet_pton(AF_INET, w.network_ip.c_str(), &addr.sin_addr);
    addr.sin_port = htons(w.network_port);
    sendto(w.network_socket, json.c_str(), json.size(), 0, (sockaddr *)&addr,
           sizeof(addr));
    w.last_network_activity_time = glfwGetTime();
  } else {
    json += "\n";
    send(w.network_socket, json.c_str(), json.size(), 0);
  }

  // ---- Update connection status, with a liveness timeout ----
  // last_network_receive_time only advances when we actually hear back
  // FROM the peer (via the poll above) - if that's gone stale, the
  // peer is presumably dead even though our own socket state doesn't
  // know it yet (this catches an abrupt receiver crash/disconnect that
  // a graceful TCP close or a one-time UDP handshake wouldn't).
  double now = glfwGetTime();
  bool timed_out = w.last_network_receive_time > 0.0 &&
                   now - w.last_network_receive_time >
                       controller_window::kNetworkTimeoutSeconds;
  if (w.network_protocol == 1) { // TCP
    w.network_connected = w.network_tcp_connected && !timed_out;
  } else { // UDP
    w.network_connected = w.network_handshake_ack && !timed_out;
  }
  if (timed_out) {
    spdlog::warn("Receiver timed out (no response for {}s) - marking "
                 "disconnected",
                 controller_window::kNetworkTimeoutSeconds);
    if (w.network_protocol == 0) {
      w.network_handshake_ack = false; // force a fresh handshake
    } else {
#ifdef _WIN32
      closesocket(w.network_socket);
#else
      close(w.network_socket);
#endif
      w.network_socket = -1;
      w.network_tcp_connected = false;
    }
  }
}

void receiveNetworkState(controller_window &w) {
  if (!w.network_enabled || w.network_mode != 1)
    return;
  char buffer[65536];

  if (w.network_protocol == 0) { // UDP
    int processed = 0;
    while (processed < 16) {
      sockaddr_in sender_addr{};
      socklen_t sender_len = sizeof(sender_addr);
      int len = recvfrom(w.network_socket, buffer, sizeof(buffer) - 1, 0,
                         (sockaddr *)&sender_addr, &sender_len);
      if (len > 0) {
        buffer[len] = '\0';
        // Declare once for later use
        char ip_str[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &(sender_addr.sin_addr), ip_str, INET_ADDRSTRLEN);
        int port = ntohs(sender_addr.sin_port);
        if (w.network_logging) {
          logNetworkMessage(w, "RECV", ip_str, port, buffer);
        }

        // Handshake: reply once so the sender's handshake retry loop
        // (see sendNetworkState()) stops and starts sending state.
        // (This function only ever runs for network_mode == 1/receiver
        // - the sender's own handshake_ack detection happens via its
        // own incoming-packet poll in sendNetworkState(), not here.)
        std::string data(buffer);
        if (data.find("\"type\":\"handshake\"") != std::string::npos) {
          std::string ack = "{\"type\":\"handshake_ack\"}";
          sendto(w.network_socket, ack.c_str(), ack.size(), 0,
                 (sockaddr *)&sender_addr, sizeof(sender_addr));
          if (w.network_logging)
            logNetworkMessage(w, "ACK", ip_str, port, ack);
          w.last_network_receive_time = glfwGetTime();
          continue;
        }

        applyNetworkStateJson(w, buffer);
        processed++;

        w.network_connected = true;
        w.last_network_receive_time = glfwGetTime();

        // Echo a lightweight heartbeat ack back on every packet, not
        // just the initial handshake - this is what lets the sender
        // detect an ongoing live connection (see sendNetworkState()'s
        // incoming-packet poll) rather than only ever knowing about
        // the very first handshake reply.
        std::string hb_ack = "{\"type\":\"heartbeat_ack\"}";
        sendto(w.network_socket, hb_ack.c_str(), hb_ack.size(), 0,
               (sockaddr *)&sender_addr, sizeof(sender_addr));

      } else
        break;
    }

    // ---- Liveness timeout: sender went silent (crashed, network
    // dropped, closed the app, etc.) ----
    if (w.network_connected && w.last_network_receive_time > 0.0 &&
        glfwGetTime() - w.last_network_receive_time >
            controller_window::kNetworkTimeoutSeconds) {
      spdlog::warn("UDP sender timed out (no data for {}s) - marking "
                   "disconnected",
                   controller_window::kNetworkTimeoutSeconds);
      w.network_connected = false;
    }
  } else { // TCP
    if (w.network_listen_socket >= 0 && !w.network_tcp_connected) {
      sockaddr_in cli_addr{};
      socklen_t cli_len = sizeof(cli_addr);
      int cli_sock =
          accept(w.network_listen_socket, (sockaddr *)&cli_addr, &cli_len);
      if (cli_sock >= 0) {
        char peer_ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &(cli_addr.sin_addr), peer_ip, INET_ADDRSTRLEN);
        w.network_peer_ip = peer_ip;
        w.network_peer_port = ntohs(cli_addr.sin_port);
        w.network_socket = cli_sock;
        w.network_tcp_connected = true;
        w.network_connected = true;
        w.last_network_receive_time = glfwGetTime();
        w.network_tcp_buffer.clear();
        spdlog::info("TCP client connected");
#ifdef _WIN32
        u_long mode = 1;
        ioctlsocket(w.network_socket, FIONBIO, &mode);
#else
        int flags = fcntl(w.network_socket, F_GETFL, 0);
        fcntl(w.network_socket, F_SETFL, flags | O_NONBLOCK);
#endif
      }
    }
    if (w.network_socket >= 0 && w.network_tcp_connected) {
      int processed = 0;
      bool peer_disconnected = false;
      while (processed < 16) {
        int len = recv(w.network_socket, buffer, sizeof(buffer) - 1, 0);
        if (len > 0) {
          buffer[len] = '\0';
          if (w.network_logging) {
            logNetworkMessage(w, "RECV", w.network_peer_ip, w.network_peer_port,
                              buffer);
          }
          w.network_tcp_buffer += std::string(buffer, len);
          size_t newline_pos;
          while ((newline_pos = w.network_tcp_buffer.find('\n')) !=
                 std::string::npos) {
            std::string line = w.network_tcp_buffer.substr(0, newline_pos);
            w.network_tcp_buffer.erase(0, newline_pos + 1);
            if (!line.empty()) {
              applyNetworkStateJson(w, line);
              w.last_network_receive_time = glfwGetTime();
              // Heartbeat ack back to the sender on every line
              // processed - lets the sender's own incoming-packet poll
              // (see sendNetworkState()) detect this connection is
              // still alive on an ongoing basis, not just at connect
              // time.
              const char *hb_ack = "{\"type\":\"heartbeat_ack\"}\n";
              send(w.network_socket, hb_ack, strlen(hb_ack), 0);
            }
          }
          processed++;
        } else if (len == 0) {
          // Peer closed the connection gracefully (e.g. the sender's
          // app quit normally) - recv() returning exactly 0 is TCP's
          // way of signaling this, distinct from "no data available
          // right now" (a negative return with EWOULDBLOCK/EAGAIN).
          spdlog::info("TCP sender disconnected");
          peer_disconnected = true;
          break;
        } else {
          break; // no more data available right now
        }
      }
      if (peer_disconnected) {
#ifdef _WIN32
        closesocket(w.network_socket);
#else
        close(w.network_socket);
#endif
        w.network_socket = -1;
        w.network_tcp_connected = false;
        w.network_connected = false;
      } else if (w.network_connected && w.last_network_receive_time > 0.0 &&
                 glfwGetTime() - w.last_network_receive_time >
                     controller_window::kNetworkTimeoutSeconds) {
        // An abrupt disconnect (crash, cable pulled, etc.) won't
        // necessarily show up as recv() == 0 the way a graceful close
        // does - this timeout catches that case too.
        spdlog::warn("TCP sender timed out (no data for {}s) - marking "
                     "disconnected",
                     controller_window::kNetworkTimeoutSeconds);
#ifdef _WIN32
        closesocket(w.network_socket);
#else
        close(w.network_socket);
#endif
        w.network_socket = -1;
        w.network_tcp_connected = false;
        w.network_connected = false;
      }
    }
  }
}
// Helper to log a network message in pretty-printed JSON (if logging enabled)
void logNetworkMessage(controller_window &w, const std::string &direction,
                       const std::string &address, int port,
                       const std::string &jsonStr) {
  if (!w.network_logging)
    return;
  static int count = 0;
  if (++count % 10 != 0) // log every 10th message
    return;
  try {
    auto j = nlohmann::json::parse(jsonStr);
    spdlog::info("Network {} to/from {}:{}:\n{}", direction, address, port,
                 j.dump(2));
  } catch (...) {
    spdlog::info("Network {} to/from {}:{}:\n{}", direction, address, port,
                 jsonStr);
  }
}

#if defined(_WIN32)
namespace {

const wchar_t *kCompanionClassName = L"3dcoPlusCompanionWindow";
bool g_companion_class_registered = false;

// Forwards mouse/keyboard input to the real (hidden) GLFW window so all
// existing input handling (drag-to-move, scroll-to-resize, part
// highlighting, pivot dragging, freelook's shift-key check, etc.) keeps
// working completely unmodified - it just reaches the GLFW window
// through this relay instead of directly. Client-area coordinates line
// up because this window is kept the same size and position as the
// source GLFW window every frame (see updateCompanionWindow()).
//
// Looks up which controller_window (and which of its two possible
// companion types - the main transparent overlay, or Input History's
// own) this message belongs to by searching the CURRENT windows list
// every time, NOT by caching a pointer into vector-managed memory.
//
// An earlier version of this cached a CompanionWindow* via
// GWLP_USERDATA for O(1) lookup instead of this linear scan - that
// was a real, serious bug: the pointer given to GWLP_USERDATA pointed
// into a std::vector<controller_window> element, and std::vector can
// reallocate its entire backing storage whenever ANY element is later
// added (via push_back on windows), silently invalidating every
// previously-taken address into it - not just the newest one. The
// very next mouse-move message delivered to an existing companion
// window after a new controller was created would dereference a
// dangling pointer into freed/moved memory - an access violation on
// real hardware, invisible in this codebase's own dev/test
// environment. That crash bypasses the try/catch in main.cpp's loop
// entirely (it's a native fault, not a C++ exception), which is why
// it produced no log output at all.
//
// A fresh linear search every message is the safe, correct trade:
// slightly more CPU per message (negligible - this list is small and
// message volume is low) in exchange for never reading through a
// pointer that vector reallocation could have invalidated out from
// under it.
LRESULT CALLBACK CompanionWndProc(HWND hwnd, UINT msg, WPARAM wParam,
                                  LPARAM lParam) {
  GLFWwindow *source_window = nullptr;
  bool *click_through = nullptr;
  for (auto &w : windows) {
    if (w.transparent_overlay.hwnd == (void *)hwnd) {
      source_window = w.glfw_window;
      click_through = &w.click_through;
      break;
    }
    if (w.input_history_overlay.hwnd == (void *)hwnd) {
      source_window = w.input_history_glfw_window;
      click_through = &w.input_history_click_through;
      break;
    }
  }

  switch (msg) {
  case WM_NCHITTEST: {
    // Click-through takes priority over resize - see the comment below
    // on why this returns HTTRANSPARENT uniformly.
    if (click_through && *click_through)
      return HTTRANSPARENT;

    // Custom resize borders. This window deliberately has no
    // WS_THICKFRAME: adding it draws a real native frame/border, which
    // then visibly conflicts with anything drawn ourselves (this is
    // exactly what went wrong in an earlier attempt - "decorations and
    // the self-made decorations" both showing up at once). Instead,
    // hit-testing a margin near each edge and returning the matching
    // HT* code lets Windows' own native resize-drag take over from
    // there - correct cursor icons, screen-edge snapping, etc., with no
    // visible frame added at all. GetWindowRect and lParam are both in
    // screen coordinates here, so they compare directly.
    if (source_window) {
      RECT rect;
      GetWindowRect(hwnd, &rect);
      const int kMargin = 8;
      int x = GET_X_LPARAM(lParam);
      int y = GET_Y_LPARAM(lParam);
      bool left = x < rect.left + kMargin;
      bool right = x >= rect.right - kMargin;
      bool top = y < rect.top + kMargin;
      bool bottom = y >= rect.bottom - kMargin;
      if (top && left)
        return HTTOPLEFT;
      if (top && right)
        return HTTOPRIGHT;
      if (bottom && left)
        return HTBOTTOMLEFT;
      if (bottom && right)
        return HTBOTTOMRIGHT;
      if (left)
        return HTLEFT;
      if (right)
        return HTRIGHT;
      if (top)
        return HTTOP;
      if (bottom)
        return HTBOTTOM;
    }
    break; // falls through to DefWindowProcW -> normal HTCLIENT
  }
  case WM_GETMINMAXINFO: {
    // Keep native edge-resize from shrinking the window into something
    // degenerate (a 0- or near-0-sized framebuffer would break
    // rendering and the PBO readback in updateCompanionWindow()).
    MINMAXINFO *mmi = reinterpret_cast<MINMAXINFO *>(lParam);
    mmi->ptMinTrackSize.x = 100;
    mmi->ptMinTrackSize.y = 100;
    return 0;
  }
  case WM_SIZE: {
    // A native resize-drag (triggered by the WM_NCHITTEST handling
    // above) only changes this window's own size - the actual content
    // is rendered by the separate, hidden source GLFW window, which
    // has no idea this happened. Push the new size onto it here so the
    // next frame actually renders at the new size instead of
    // stretching/clipping whatever was already there. Skip
    // SIZE_MINIMIZED - that reports a degenerate 0x0 size, which isn't
    // a real content size to apply; minimizing is instead handled
    // explicitly (see CompanionWindow::minimized's doc comment).
    if (wParam != SIZE_MINIMIZED && source_window) {
      int new_w = LOWORD(lParam);
      int new_h = HIWORD(lParam);
      glfwSetWindowSize(source_window, new_w, new_h);
    }
    break;
  }
  case WM_MOVE: {
    // Resizing from the left or top edge moves this window's top-left
    // corner natively, same reasoning as WM_SIZE above - push it onto
    // the GLFW window so position tracking (drag-to-move, saved tab
    // layout, etc.) stays correct instead of silently drifting out of
    // sync with what's actually on screen.
    if (source_window) {
      int new_x = GET_X_LPARAM(lParam);
      int new_y = GET_Y_LPARAM(lParam);
      glfwSetWindowPos(source_window, new_x, new_y);
    }
    break;
  }
  case WM_LBUTTONDOWN:
    // Capture the mouse for the duration of the drag: without this, a
    // fast drag can move the cursor outside this window's current
    // bounds before the window catches up (especially relevant since
    // Drag to Move actually repositions the window), and WM_MOUSEMOVE
    // would then go to whatever's now under the cursor instead of
    // here, making the drag feel like it "lets go" partway through.
    // SetCapture keeps mouse messages coming to this window regardless
    // of where the cursor physically is until ReleaseCapture (on
    // WM_LBUTTONUP below).
    SetCapture(hwnd);
    goto forward_input_message;
  case WM_LBUTTONUP:
    ReleaseCapture();
    goto forward_input_message;
  case WM_RBUTTONDOWN:
    // Same capture reasoning as WM_LBUTTONDOWN above, but for the
    // right-click context menu specifically: without it, moving the
    // cursor from the initial right-click point toward a menu item
    // (a completely ordinary part of using a context menu) carries it
    // outside this window's bounds, and every message from that point
    // on - including the eventual WM_RBUTTONUP release - goes to
    // whatever's now under the cursor instead of here, never reaching
    // the hidden GLFW window/ImGui at all. That's what produced both
    // symptoms at once: the popup reading a stale mouse position
    // (position updates stopped arriving) and needing an actual
    // held-drag-then-release onto the item to register (the release
    // itself was going missing the same way). Left/Drag-to-Move never
    // hit this since that capture was already in place; right-click
    // had no equivalent until now.
    SetCapture(hwnd);
    goto forward_input_message;
  case WM_RBUTTONUP:
    ReleaseCapture();
    goto forward_input_message;
  case WM_MOUSEMOVE:
  case WM_MBUTTONDOWN:
  case WM_MBUTTONUP:
  case WM_MOUSEWHEEL:
  case WM_MOUSEHWHEEL:
  case WM_KEYDOWN:
  case WM_KEYUP:
  case WM_SYSKEYDOWN:
  case WM_SYSKEYUP:
  case WM_CHAR: {
  forward_input_message:
    if (source_window) {
      HWND target_hwnd = glfwGetWin32Window(source_window);
      if (target_hwnd)
        SendMessageW(target_hwnd, msg, wParam, lParam);
    }
    break;
  }
  case WM_ERASEBKGND:
    // UpdateLayeredWindow supplies the entire visible surface every
    // frame - letting the default background brush paint here would
    // just fight it.
    return 1;
  case WM_CLOSE:
  case WM_DESTROY:
    // Lifecycle is owned entirely by destroyCompanionWindow(); this
    // window has no close button/system menu for the user to trigger
    // these from directly, but ignore them defensively either way.
    return 0;
  default:
    break;
  }
  return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ensureCompanionClassRegistered() {
  if (g_companion_class_registered)
    return;
  WNDCLASSW wc = {};
  wc.lpfnWndProc = CompanionWndProc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = kCompanionClassName;
  // IDC_ARROW expands to the ANSI (LPSTR) macro form here since this
  // project doesn't define UNICODE/_UNICODE, but LoadCursorW needs a
  // wide string - MAKEINTRESOURCEW(32512) is IDC_ARROW's actual resource
  // ID, used directly to sidestep the ANSI/wide macro ambiguity.
  wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
  // Deliberately NOT CS_OWNDC (unlike GLFW's own window class) - that
  // restriction is the whole reason this window exists. See
  // createCompanionWindow()'s comment below.
  wc.style = CS_HREDRAW | CS_VREDRAW;
  RegisterClassW(&wc);
  g_companion_class_registered = true;
}

} // namespace

// ------------------------------------------------------------------
// Real per-pixel window transparency on Windows, via a companion window.
//
// GLFW's own Win32 window class is registered with CS_OWNDC (so each
// window can own a persistent device context for WGL). Per Microsoft's
// documentation, WS_EX_LAYERED - the style that makes per-pixel window
// transparency possible at all - "cannot be used if the window has a
// class style of either CS_OWNDC or CS_CLASSDC." That's a hard Win32
// rule, not a driver bug: WS_EX_LAYERED can never be applied to a
// GLFW-created window, on any GPU vendor. (This is almost certainly why
// glfw/glfw#2681 - the PR that would have added WS_EX_LAYERED support -
// was never merged upstream, and why glfw/glfw#2731, the resulting
// AMD-specific black-background bug report, remains open with no
// accepted fix: DWM's alpha-compositing path GLFW actually ships,
// DwmEnableBlurBehindWindow without WS_EX_LAYERED, apparently isn't
// reliably honored by AMD's driver.)
//
// The way around this: create a second, plain HWND with no CS_OWNDC.
// WS_EX_LAYERED is legal there, so classic UpdateLayeredWindow works
// normally - and because it's pure software compositing (we hand
// Windows a finished bitmap; there's no GPU-vendor-specific DWM alpha
// path involved at all), it's reliable on every GPU vendor rather than
// depending on driver behavior we don't control.
//
// The source GLFW window keeps existing and rendering exactly as
// before - it's just hidden. Every frame, updateCompanionWindow() reads
// back its rendered pixels and blits them into this companion window
// instead of calling glfwSwapBuffers(). CompanionWndProc (above)
// forwards input received here back to the hidden GLFW window, so every
// existing mouse/keyboard-driven feature keeps working unmodified.
//
// Shared by controller windows and Input History windows (previously
// duplicated separately for each - see CompanionWindow's doc comment in
// controller_window.h for why that turned out to be a mistake).
// ------------------------------------------------------------------
void createCompanionWindow(CompanionWindow &cw, GLFWwindow *source_window,
                           bool *click_through_field,
                           const std::string &window_title) {
  if (cw.hwnd)
    return; // already created

  ensureCompanionClassRegistered();

  int x = 0, y = 0, width = 0, height = 0;
  glfwGetWindowPos(source_window, &x, &y);
  glfwGetWindowSize(source_window, &width, &height);
  if (width <= 0)
    width = 1;
  if (height <= 0)
    height = 1;

  // Title: capture tools like OBS's Window Capture source enumerate
  // this HWND (the one actually visible on screen once transparency is
  // active - the source GLFW window itself gets hidden a few lines
  // down), so an identifying title matters here, not just cosmetics.
  std::wstring wtitle(window_title.begin(), window_title.end());

  // WS_EX_NOACTIVATE: clicking this window shouldn't steal foreground
  // focus from whatever's running underneath - input still reaches it
  // (and gets forwarded), it just doesn't become the active/foreground
  // window on click, matching how an overlay should behave.
  HWND hwnd =
      CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE, kCompanionClassName,
                      wtitle.c_str(), WS_POPUP, x, y, width, height, nullptr,
                      nullptr, GetModuleHandleW(nullptr), nullptr);

  if (!hwnd) {
    spdlog::error(
        "createCompanionWindow: CreateWindowExW failed (GetLastError={})",
        GetLastError());
    return;
  }

  cw.hwnd = (void *)hwnd;
  cw.source_window = source_window;
  cw.click_through = click_through_field;
  // No longer stashed via SetWindowLongPtrW/GWLP_USERDATA - the WndProc
  // now looks up its owning window fresh from the windows list on every
  // message instead (see CompanionWndProc's own doc comment for why a
  // cached pointer here was a real, serious bug). These two fields are
  // still used, safely, by updateCompanionWindow() below - that's a
  // synchronous, same-frame call with a fresh reference each time, not
  // a value cached across callbacks/frames the way GWLP_USERDATA was.

  ShowWindow(hwnd, SW_SHOWNOACTIVATE);
  SetWindowPos(hwnd, HWND_NOTOPMOST, x, y, width, height, SWP_NOACTIVATE);
  glfwHideWindow(source_window); // still renders, just not shown directly

  spdlog::info("Created companion window '{}' ({}x{} at {},{})", window_title,
               width, height, x, y);
}

void destroyCompanionWindow(CompanionWindow &cw) {
  if (!cw.hwnd)
    return;
  makeContextCurrentSafe(cw.source_window);
  for (int i = 0; i < 2; ++i) {
    if (cw.fence[i]) {
      glDeleteSync(cw.fence[i]);
      cw.fence[i] = nullptr;
    }
    cw.pbo_pending[i] = false;
  }
  if (cw.pbo[0] != 0) {
    glDeleteBuffers(2, cw.pbo);
    cw.pbo[0] = cw.pbo[1] = 0;
  }
  cw.pbo_write_index = 0;

  DestroyWindow((HWND)cw.hwnd);
  cw.hwnd = nullptr;
  glfwShowWindow(cw.source_window);
  spdlog::info("Destroyed companion window");
}

// Converts one BGRA, bottom-up frame (what OpenGL produces - already
// premultiplied, see the loop below) into what UpdateLayeredWindow
// needs (top-down, premultiplied alpha) and blits it. Called from updateCompanionWindow() once a
// pending PBO read's fence confirms the data is actually ready - never
// from a context where the caller is still waiting on the GPU.
void blitOverlayFrame(void *hwndVoid, int width, int height,
                      const unsigned char *src) {
  HWND hwnd = (HWND)hwndVoid;
  static std::vector<unsigned char> dst_pixels;
  dst_pixels.resize((size_t)width * height * 4);

  for (int row = 0; row < height; ++row) {
    const unsigned char *s = &src[(size_t)(height - 1 - row) * width * 4];
    unsigned char *dst = &dst_pixels[(size_t)row * width * 4];
    for (int col = 0; col < width; ++col) {
      unsigned char b = s[col * 4 + 0];
      unsigned char g = s[col * 4 + 1];
      unsigned char r = s[col * 4 + 2];
      unsigned char a = s[col * 4 + 3];
      // The frame is already premultiplied: every mesh is blended over
      // a (0,0,0,0) clear with SRC_ALPHA, so color already carries the
      // alpha factor (see the glBlendFuncSeparate() call in the render
      // loop). Multiplying again here darkened every soft edge; only
      // clamp so color never exceeds alpha, which GDI requires.
      dst[col * 4 + 0] = b < a ? b : a;
      dst[col * 4 + 1] = g < a ? g : a;
      dst[col * 4 + 2] = r < a ? r : a;
      dst[col * 4 + 3] = a;
    }
  }

  BITMAPINFO bmi = {};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = width;
  bmi.bmiHeader.biHeight = -height; // negative = top-down DIB
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;

  HDC screen_dc = GetDC(nullptr);
  HDC mem_dc = CreateCompatibleDC(screen_dc);
  void *bits = nullptr;
  HBITMAP dib =
      CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (dib && bits) {
    memcpy(bits, dst_pixels.data(), dst_pixels.size());
    HBITMAP old_bitmap = (HBITMAP)SelectObject(mem_dc, dib);

    POINT src_pos = {0, 0};
    SIZE size = {width, height};
    BLENDFUNCTION blend = {};
    blend.BlendOp = AC_SRC_OVER;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;

    if (!UpdateLayeredWindow(hwnd, screen_dc, nullptr, &size, mem_dc, &src_pos,
                             0, &blend, ULW_ALPHA)) {
      spdlog::warn("UpdateLayeredWindow failed (GetLastError={})",
                   GetLastError());
    }

    SelectObject(mem_dc, old_bitmap);
    DeleteObject(dib);
  } else {
    spdlog::warn("blitOverlayFrame: CreateDIBSection failed "
                 "(GetLastError={})",
                 GetLastError());
  }
  DeleteDC(mem_dc);
  ReleaseDC(nullptr, screen_dc);
}

void updateCompanionWindow(CompanionWindow &cw, bool always_on_top,
                           double update_interval) {
  if (!cw.hwnd)
    return;
  HWND hwnd = (HWND)cw.hwnd;

  // Defensive safety net: the source GLFW window must never be visible
  // while its companion is active - it's undecorated-transparency-free,
  // so if it ever becomes visible (GLFW's Win32 maximize/restore
  // implementations appear to call ShowWindow() as a side effect of the
  // state transition, undoing glfwHideWindow()), it shows up as a solid
  // black, decorated window on top of/instead of the companion. Checking
  // every frame catches this regardless of which code path caused it.
  if (glfwGetWindowAttrib(cw.source_window, GLFW_VISIBLE)) {
    glfwHideWindow(cw.source_window);
  }

  if (cw.minimized) {
    // Actually hide the companion window while minimized, rather than
    // just skipping the readback below and leaving it on screen frozen
    // on its last rendered frame. IsWindowVisible check avoids a
    // redundant ShowWindow call every single frame while minimized.
    if (IsWindowVisible(hwnd))
      ShowWindow(hwnd, SW_HIDE);
    return;
  }
  if (!IsWindowVisible(hwnd))
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);

  // Throttle overlay updates to reduce DWM load
  double now = glfwGetTime();
  if (now - cw.last_update_time < update_interval)
    return;
  cw.last_update_time = now;

  int width = 0, height = 0;
  glfwGetFramebufferSize(cw.source_window, &width, &height);
  if (width <= 0 || height <= 0)
    return;

  // The source GLFW window remains the single source of truth for
  // position, size, and always-on-top state - every existing drag/
  // resize/settings path already writes to it exactly as before. This
  // window is purely a visible, clickable mirror, kept in sync every
  // frame.
  int wx = 0, wy = 0, ww = 0, wh = 0;
  glfwGetWindowPos(cw.source_window, &wx, &wy);
  glfwGetWindowSize(cw.source_window, &ww, &wh);
  SetWindowPos(hwnd, always_on_top ? HWND_TOPMOST : HWND_NOTOPMOST, wx, wy, ww,
               wh, SWP_NOACTIVATE);

  makeContextCurrentSafe(cw.source_window);

  if (cw.pbo[0] == 0)
    glGenBuffers(2, cw.pbo);

  // ---- Consume a previously issued read, if it's ready ----
  // See CompanionWindow::pbo's doc comment in controller_window.h for
  // why this exists at all (short version: NVIDIA can stall a plain
  // glReadPixels into client memory badly enough to freeze the whole
  // app while a fullscreen game has GPU priority - this never blocks).
  int read_index = 1 - cw.pbo_write_index;
  if (cw.pbo_pending[read_index]) {
    GLenum wait_result =
        glClientWaitSync(cw.fence[read_index], 0, 0 /* no wait */);
    if (wait_result == GL_ALREADY_SIGNALED ||
        wait_result == GL_CONDITION_SATISFIED) {
      // Use the width/height THIS SLOT was actually allocated for (set
      // below, in the issue phase, at the time its glBufferData ran) -
      // not the current frame's width/height. The window can be resized
      // between a slot's read being issued and it later being consumed
      // here; mapping a range larger than what was actually allocated
      // for that specific buffer fails glMapBufferRange's range
      // validation, which is exactly the "glMapBufferRange failed"
      // warning seen while resizing.
      int slot_w = cw.pbo_width[read_index];
      int slot_h = cw.pbo_height[read_index];
      glBindBuffer(GL_PIXEL_PACK_BUFFER, cw.pbo[read_index]);
      void *mapped =
          glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (size_t)slot_w * slot_h * 4,
                           GL_MAP_READ_BIT);
      if (mapped) {
        blitOverlayFrame(hwnd, slot_w, slot_h,
                         static_cast<const unsigned char *>(mapped));
        glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
      } else {
        spdlog::warn("updateCompanionWindow: glMapBufferRange failed "
                     "(slot {}x{})",
                     slot_w, slot_h);
      }
      glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
      glDeleteSync(cw.fence[read_index]);
      cw.fence[read_index] = nullptr;
      cw.pbo_pending[read_index] = false;
    }
    // Not ready yet: leave it pending and check again next frame. The
    // overlay window simply keeps showing whatever it last displayed -
    // Windows doesn't repaint a layered window until UpdateLayeredWindow
    // is called again, so skipping the call is enough; nothing here
    // ever waits for the GPU to catch up.
  }

  // ---- Issue this frame's read, if that slot is free ----
  if (!cw.pbo_pending[cw.pbo_write_index]) {
    glBindBuffer(GL_PIXEL_PACK_BUFFER, cw.pbo[cw.pbo_write_index]);
    // Re-specifying storage every time (rather than reusing a fixed
    // allocation) lets the driver orphan the previous buffer instead of
    // waiting for its contents to be fully consumed first - the normal
    // pattern for streaming PBOs - and transparently handles the window
    // being resized between frames.
    glBufferData(GL_PIXEL_PACK_BUFFER, (size_t)width * height * 4, nullptr,
                 GL_STREAM_READ);
    // Record exactly what this slot was allocated for, so the consume
    // phase above uses the right size even if width/height have since
    // changed (see the comment there).
    cw.pbo_width[cw.pbo_write_index] = width;
    cw.pbo_height[cw.pbo_write_index] = height;
    // GL_BGRA matches what UpdateLayeredWindow/GDI expects, avoiding a
    // channel swap later. The final nullptr means "read into whatever
    // buffer is bound to GL_PIXEL_PACK_BUFFER", not client memory - this
    // is what makes the call non-blocking.
    glReadPixels(0, 0, width, height, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    cw.fence[cw.pbo_write_index] =
        glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    cw.pbo_pending[cw.pbo_write_index] = true;
    cw.pbo_write_index = 1 - cw.pbo_write_index;
  }
  // Else: both slots are still backlogged (the GPU is very far behind) -
  // skip issuing a new read too rather than piling up more in-flight
  // work; try again next frame.
}
#endif // _WIN32

const char *getMouseButtonName(int button) {
  switch (button) {
  case GLFW_MOUSE_BUTTON_LEFT:
    return "Left";
  case GLFW_MOUSE_BUTTON_RIGHT:
    return "Right";
  case GLFW_MOUSE_BUTTON_MIDDLE:
    return "Middle";
  case 4:
    return "Button 4";
  case 5:
    return "Button 5";
  case 6:
    return "Button 6";
  case 7:
    return "Button 7";
  case 8:
    return "Button 8";
  default:
    return nullptr;
  }
}

// ------------------------------------------------------------------
// Export the current window's manual raw-joystick bindings as a
// standard gamecontrollerdb.txt line, and append it to the on-disk
// file (see ensure_gamecontrollerdb() in settings.cpp - this only
// works because that file is now read from disk every launch, not
// re-extracted from the embedded copy each time).
//
// Only meaningful for raw joystick bindings (type == "joystick"):
// if the device is already recognized as an SDL gamepad
// (is_gamecontroller == true, type == "gamepad"), SDL already has
// some mapping for it and there's nothing useful to contribute here -
// the whole point of this feature is turning a RAW, unrecognized
// joystick into a properly-mapped SDL gamepad other people (and this
// app's own "Gamepad" input type) can use, by sharing this file.
//
// Scope: translates the well-defined 1:1 cases (buttons, single-axis
// triggers, the leftstick/rightstick keyword bindings, cardinal-
// direction hat bindings, paddle/misc buttons). Anything that doesn't
// map cleanly onto a standard gamecontrollerdb key (shells, caps,
// touchpads/touch points, diagonal hat directions) is silently
// skipped rather than guessed at - the exported line is always valid
// syntax, just potentially incomplete for parts with no standard SDL
// equivalent.
// ------------------------------------------------------------------
namespace {
// Appends "<key>:<value>," to the accumulator, only if not already
// present for that key (a part could theoretically be bound more than
// once across meshes - first one wins, rest are skipped with a
// warning rather than producing a key twice, which SDL would reject).
void appendMappingKey(std::string &accum, std::set<std::string> &seen_keys,
                      const std::string &key, const std::string &value) {
  if (seen_keys.count(key)) {
    spdlog::warn("Export Mapping: '{}' already set, skipping duplicate "
                 "binding for it",
                 key);
    return;
  }
  seen_keys.insert(key);
  accum += key + ":" + value + ",";
}

// Parses this app's own inputBinding grammar (see the parsing loop
// this mirrors, further up in this file - "gamepad:"/"joystick:"
// followed by "b<N>", "a<N>"/"a<N>+"/"a<N>-", "h<N>.<0-7>", or the
// "leftstick"/"rightstick" keywords) into gamecontrollerdb key(s) for
// the given semantic role(s). axis_key/axis_key2 are used for the
// leftstick/rightstick case (two keys from one binding); button_key is
// used for everything else (one key).
void translateBindingToMapping(const std::string &inputBinding, bool invert,
                               const char *button_key, const char *axis_key,
                               std::string &accum,
                               std::set<std::string> &seen_keys) {
  size_t colon = inputBinding.find(':');
  if (colon == std::string::npos)
    return;
  std::string type = inputBinding.substr(0, colon);
  std::string value = inputBinding.substr(colon + 1);
  if (type != "joystick")
    return; // only raw joystick bindings are exportable - see comment above

  // "leftstick"/"rightstick" keyword bindings are handled separately by
  // tryStick() in exportGamepadMapping() below, since they resolve to
  // two fixed axis numbers rather than anything parsed from this
  // string - never reached via this function's caller (tryPart) for
  // those two parts.
  if (value.empty() || value == "leftstick" || value == "rightstick")
    return;

  char prefix = value[0];
  if (prefix == 'b' && button_key) {
    appendMappingKey(accum, seen_keys, button_key, "b" + value.substr(1));
  } else if (prefix == 'a' && (button_key || axis_key)) {
    const char *key = axis_key ? axis_key : button_key;
    if (value.back() == '+' || value.back() == '-') {
      // Half-axis-as-button: this app's "a<N>+"/"a<N>-" suffix
      // notation maps to gamecontrollerdb's "+a<N>"/"-a<N>" PREFIX
      // notation for the same concept (a button that's considered
      // pressed when the axis is in that half).
      std::string num = value.substr(1, value.size() - 2);
      std::string sign = (value.back() == '+') ? "+" : "-";
      appendMappingKey(accum, seen_keys, key, sign + "a" + num);
    } else {
      std::string num = value.substr(1);
      appendMappingKey(accum, seen_keys, key, "a" + num + (invert ? "~" : ""));
    }
  } else if (prefix == 'h' && button_key) {
    size_t dot = value.find('.');
    if (dot == std::string::npos)
      return;
    std::string hat_num = value.substr(1, dot - 1);
    int hat_dir = 0;
    try {
      hat_dir = std::stoi(value.substr(dot + 1));
    } catch (...) {
      return;
    }
    // Only the four cardinal directions map to a single, unambiguous
    // gamecontrollerdb hat bitmask - diagonals (1,3,5,7 in this app's
    // 8-direction compass indexing) are combinations SDL synthesizes
    // from the cardinals rather than having their own separate key, so
    // they're skipped here rather than guessed at.
    int bitmask = 0;
    switch (hat_dir) {
    case 0:
      bitmask = 1;
      break; // up
    case 2:
      bitmask = 2;
      break; // right
    case 4:
      bitmask = 4;
      break; // down
    case 6:
      bitmask = 8;
      break; // left
    default:
      spdlog::warn(
          "Export Mapping: diagonal hat direction for '{}' has no single "
          "gamecontrollerdb key - skipping",
          button_key);
      return;
    }
    appendMappingKey(accum, seen_keys, button_key,
                     "h" + hat_num + "." + std::to_string(bitmask));
  }
}
} // namespace

bool exportGamepadMapping(controller_window &w, std::string &out_message) {
  if (!w.sdl_joystick) {
    out_message = "No joystick is open on this window - open one first.";
    return false;
  }
  if (w.is_gamecontroller) {
    out_message =
        "This device is already recognized as a Gamepad by SDL - there's "
        "nothing to export. This feature is for devices bound manually "
        "as a raw Joystick.";
    return false;
  }
  if ((int)w.model.meshes.size() < 1) {
    out_message = "This model has no meshes to export bindings from.";
    return false;
  }

  SDL_GUID guid = SDL_GetJoystickGUID(w.sdl_joystick);
  char guid_str[64] = {};
  SDL_GUIDToString(guid, guid_str, sizeof(guid_str));
  std::string name = SDL_GetJoystickName(w.sdl_joystick)
                         ? SDL_GetJoystickName(w.sdl_joystick)
                         : "Unknown Controller";
  // Commas would break gamecontrollerdb's comma-delimited format.
  std::replace(name.begin(), name.end(), ',', ' ');

  std::string mapping;
  std::set<std::string> seen_keys;

  auto tryPart = [&](int part_index, const char *button_key,
                     const char *axis_key = nullptr) {
    if (part_index < 0 || part_index >= (int)w.model.meshes.size())
      return;
    const Mesh &mesh = w.model.meshes[part_index];
    if (mesh.inputBinding.empty())
      return;
    translateBindingToMapping(mesh.inputBinding, mesh.invert, button_key,
                              axis_key, mapping, seen_keys);
  };

  // ---- Buttons (1:1 with mesh_names indices - see settings_window.cpp) ----
  tryPart(9, "a");
  tryPart(10, "b");
  tryPart(11, "x");
  tryPart(12, "y");
  tryPart(13, "back");
  tryPart(14, "guide");
  tryPart(15, "start");
  tryPart(18, "leftshoulder");
  tryPart(19, "rightshoulder");
  tryPart(7, "leftstick");  // stick click
  tryPart(8, "rightstick"); // stick click
  tryPart(20, "dpup");
  tryPart(21, "dpdown");
  tryPart(22, "dpleft");
  tryPart(23, "dpright");
  tryPart(24, "misc1");
  tryPart(25, "paddle1");
  tryPart(26, "paddle2");
  tryPart(27, "paddle3");
  tryPart(28, "paddle4");

  // ---- Trigger axes ----
  tryPart(3, nullptr, "lefttrigger");
  tryPart(4, nullptr, "righttrigger");

  // ---- Sticks: "leftstick"/"rightstick" keyword bindings hardcode
  // raw axes 0,1 (left) and 2,3 (right) regardless of any number in
  // the binding string - see get_axis_value_choice()'s call sites for
  // "leftstick"/"rightstick" earlier in this file. ----
  auto tryStick = [&](int part_index, const char *x_key, const char *y_key,
                      int x_axis, int y_axis) {
    if (part_index < 0 || part_index >= (int)w.model.meshes.size())
      return;
    const Mesh &mesh = w.model.meshes[part_index];
    if (mesh.inputBinding != "joystick:leftstick" &&
        mesh.inputBinding != "joystick:rightstick")
      return;
    std::string suffix = mesh.invert ? "~" : "";
    appendMappingKey(mapping, seen_keys, x_key,
                     "a" + std::to_string(x_axis) + suffix);
    appendMappingKey(mapping, seen_keys, y_key,
                     "a" + std::to_string(y_axis) + suffix);
  };
  tryStick(5, "leftx", "lefty", 0, 1);
  tryStick(6, "rightx", "righty", 2, 3);

  if (mapping.empty()) {
    out_message = "No raw-joystick bindings found to export. This exports "
                  "bindings set with Input Type = Joystick, not Gamepad.";
    return false;
  }

#if defined(_WIN32)
  const char *platform = "Windows";
#elif defined(__APPLE__)
  const char *platform = "Mac OSX";
#else
  const char *platform = "Linux";
#endif

  std::string line = std::string(guid_str) + "," + name + "," + mapping +
                     "platform:" + platform + ",";

  std::string path = get_gamecontrollerdb_path();
  std::ofstream out(path, std::ios::app);
  if (!out) {
    out_message = "Failed to open " + path + " for appending.";
    return false;
  }
  out << line << "\n";
  out.close();

  // Take effect immediately, without needing a restart.
  int added = SDL_AddGamepadMapping(line.c_str());
  spdlog::info("Exported gamepad mapping for '{}' ({}) to {}: {}", name,
               guid_str, path, line);

  out_message = added >= 0
                    ? "Mapping exported and applied. You can now share "
                      "gamecontrollerdb.txt with others, or send them just "
                      "this line."
                    : "Mapping was appended to the file, but SDL rejected it "
                      "when applying immediately - check the log for "
                      "details. It will still be picked up on next launch.";
  return true;
}

void createTouchAreaRect(controller_window &w) {
  if (!w.touch_area_vao) {
    float vertices[] = {-0.5f, 0.0f, -0.5f, 0.5f,  0.0f, -0.5f,
                        0.5f,  0.0f, 0.5f,  -0.5f, 0.0f, 0.5f};
    unsigned int line_indices[] = {0, 1, 1, 2, 2, 3, 3, 0};
    glGenVertexArrays(1, &w.touch_area_vao);
    glGenBuffers(1, &w.touch_area_vbo);
    glGenBuffers(1, &w.touch_area_ebo);
    glBindVertexArray(w.touch_area_vao);
    glBindBuffer(GL_ARRAY_BUFFER, w.touch_area_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, (void *)0);
    glEnableVertexAttribArray(0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, w.touch_area_ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(line_indices), line_indices,
                 GL_STATIC_DRAW);
    w.touch_area_elements = 8;
    glBindVertexArray(0);
  }
}

void logAxisChange(controller_window &w, int axisIdx, float value,
                   const std::string &label) {
  if (g_log_controller && axisIdx < 32) {
    float diff = value - w.last_axis_values[axisIdx];
    if (fabs(diff) > 0.01f) {
      spdlog::info("Axis {} ({}) changed to {:.3f}", axisIdx, label, value);
      w.last_axis_values[axisIdx] = value;
    }
  }
}

void logHatChange(controller_window &w, int hatIdx, Uint8 value) {
  if (g_log_controller && hatIdx < 16) {
    if (value != w.last_hat_values[hatIdx]) {
      const char *dirName = "Center";
      switch (value) {
      case SDL_HAT_UP:
        dirName = "Up";
        break;
      case SDL_HAT_RIGHT:
        dirName = "Right";
        break;
      case SDL_HAT_DOWN:
        dirName = "Down";
        break;
      case SDL_HAT_LEFT:
        dirName = "Left";
        break;
      case SDL_HAT_RIGHTUP:
        dirName = "Right-Up";
        break;
      case SDL_HAT_RIGHTDOWN:
        dirName = "Right-Down";
        break;
      case SDL_HAT_LEFTUP:
        dirName = "Left-Up";
        break;
      case SDL_HAT_LEFTDOWN:
        dirName = "Left-Down";
        break;
      default:
        dirName = "Unknown";
        break;
      }
      spdlog::info("Hat {} changed to {}", hatIdx, dirName);
      w.last_hat_values[hatIdx] = value;
    }
  }
}

std::string button_names[21] = {"south button", "east button",  "west button",
                                "north button", "back button",  "guide button",
                                "start button", "left cap",     "right cap",
                                "left bumper",  "right bumper", "d-pad up",
                                "d-pad down",   "d-pad left",   "d-pad right",
                                "misc",         "paddle 1",     "paddle 2",
                                "paddle 3",     "paddle 4",     "touchpad"};

float grid_vertices[] = {-1.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f, 1.0f, 0.0f,
                         0.0f,  0.0f, 0.0f,  1.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                         0.0f,  0.0f, -1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f};

unsigned int defaultWidth = 640;
unsigned int defaultHeight = 480;
std::vector<controller_window> windows;

// True if any open controller window has changes since its model was
// last saved - checked before either of this app's two quit paths
// (the Settings window's ESC/close button, and closing a regular
// controller window directly) actually quits, so an accidental ESC
// or window close doesn't silently discard pending edits. Global
// across every window rather than per-window, since quitting ends
// the whole app regardless of which window's close triggered it.
bool anyUnsavedChanges() {
  for (const controller_window &w : windows) {
    if (w.unsaved_change_count > 0)
      return true;
  }
  return false;
}

float get_axis_value_choice(controller_window &w, int axis_idx, bool useRaw) {
  if (useRaw) {
    SDL_Joystick *joy = nullptr;
    if (w.is_gamecontroller && w.sdl_controller) {
      joy = SDL_GetGamepadJoystick(w.sdl_controller);
    } else if (w.sdl_joystick) {
      joy = w.sdl_joystick;
    }
    if (joy && axis_idx < SDL_GetNumJoystickAxes(joy)) {
      return SDL_GetJoystickAxis(joy, axis_idx) / 32767.0f;
    }
    return 0.0f;
  } else {
    if (w.is_gamecontroller && w.sdl_controller) {
      if (axis_idx >= 0 && axis_idx < 6) {
        return SDL_GetGamepadAxis(w.sdl_controller, (SDL_GamepadAxis)axis_idx) /
               32767.0f;
      }
    }
    return 0.0f;
  }
}

bool get_button_value_choice(controller_window &w, int btn_idx, bool useRaw) {
  if (useRaw) {
    SDL_Joystick *joy = nullptr;
    if (w.is_gamecontroller && w.sdl_controller) {
      joy = SDL_GetGamepadJoystick(w.sdl_controller);
    } else if (w.sdl_joystick) {
      joy = w.sdl_joystick;
    }
    if (joy && btn_idx < SDL_GetNumJoystickButtons(joy)) {
      return SDL_GetJoystickButton(joy, btn_idx);
    }
    return false;
  } else {
    if (w.is_gamecontroller && w.sdl_controller) {
      if (btn_idx < SDL_GAMEPAD_BUTTON_COUNT) {
        return SDL_GetGamepadButton(w.sdl_controller,
                                    (SDL_GamepadButton)btn_idx);
      }
    }
    return false;
  }
}

static Uint8 getHatValue(controller_window &w, int hatIdx) {
  if (w.sdl_joystick && hatIdx < SDL_GetNumJoystickHats(w.sdl_joystick)) {
    return SDL_GetJoystickHat(w.sdl_joystick, hatIdx);
  }
  return SDL_HAT_CENTERED;
}

// ------------------------------------------------------------------
// Create axis indicator (RGB cross at pivot)
// ------------------------------------------------------------------
void createAxisIndicator(controller_window &w) {
  if (w.axis_vao)
    return;
  float vertices[] = {
      // X axis (red)
      0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.15f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
      // Y axis (green)
      0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.15f, 0.0f, 0.0f, 1.0f, 0.0f,
      // Z axis (blue)
      0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.15f, 0.0f, 0.0f, 1.0f};
  glGenVertexArrays(1, &w.axis_vao);
  glGenBuffers(1, &w.axis_vbo);
  glBindVertexArray(w.axis_vao);
  glBindBuffer(GL_ARRAY_BUFFER, w.axis_vbo);
  glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
  glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void *)0);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float),
                        (void *)(3 * sizeof(float)));
  glEnableVertexAttribArray(1);
  glBindVertexArray(0);
  w.axis_elements = 6; // 3 lines * 2 vertices each
}

static controller_window *findControllerWindow(GLFWwindow *window) {
  for (auto &w : windows)
    if (w.glfw_window == window)
      return &w;
  return nullptr;
}

// Tracks minimized state, framebuffer size and window size via callbacks
// so the input/draw loops don't have to ask the window system for them
// every frame.
static void installControllerWindowCallbacks(controller_window &w) {
  w.glfw_iconified = glfwGetWindowAttrib(w.glfw_window, GLFW_ICONIFIED);
  glfwGetFramebufferSize(w.glfw_window, &w.framebuffer_width,
                         &w.framebuffer_height);
  glfwGetWindowSize(w.glfw_window, &w.window_width, &w.window_height);
  glfwSetWindowSizeCallback(w.glfw_window,
                            [](GLFWwindow *window, int width, int height) {
                              if (auto *cw = findControllerWindow(window)) {
                                cw->window_width = width;
                                cw->window_height = height;
                              }
                            });
  glfwSetWindowIconifyCallback(w.glfw_window,
                               [](GLFWwindow *window, int iconified) {
                                 if (auto *cw = findControllerWindow(window))
                                   cw->glfw_iconified = iconified == GLFW_TRUE;
                               });
  glfwSetFramebufferSizeCallback(
      w.glfw_window, [](GLFWwindow *window, int width, int height) {
        if (auto *cw = findControllerWindow(window)) {
          cw->framebuffer_width = width;
          cw->framebuffer_height = height;
        }
      });
}

// Anti-aliasing sample count for controller windows, whether it comes
// from the window's own framebuffer or from the X11 offscreen target.
static constexpr int kControllerMsaaSamples = 4;

static void destroyMsaaTarget(controller_window &w) {
  if (w.msaa_fbo)
    glDeleteFramebuffers(1, &w.msaa_fbo);
  if (w.msaa_color_rb)
    glDeleteRenderbuffers(1, &w.msaa_color_rb);
  if (w.msaa_depth_rb)
    glDeleteRenderbuffers(1, &w.msaa_depth_rb);
  w.msaa_fbo = w.msaa_color_rb = w.msaa_depth_rb = 0;
  w.msaa_width = w.msaa_height = 0;
}

// (Re)creates the X11 offscreen multisampled target (see msaa_offscreen's
// doc comment in controller_window.h) at the given framebuffer size.
// Expects this window's context to be current. On failure it turns the
// offscreen path off for this window, so drawing falls back to the
// window's own (non-multisampled, but still transparent) framebuffer.
static bool ensureMsaaTarget(controller_window &w, int width, int height) {
  if (w.msaa_fbo && w.msaa_width == width && w.msaa_height == height)
    return true;
  destroyMsaaTarget(w);

  GLint max_samples = 0;
  glGetIntegerv(GL_MAX_SAMPLES, &max_samples);
  int samples = std::min(kControllerMsaaSamples, (int)max_samples);
  if (samples < 2) {
    spdlog::info("Controller window '{}': no multisampling available for "
                 "the offscreen target, drawing without anti-aliasing.",
                 w.window_title);
    w.msaa_offscreen = false;
    return false;
  }

  glGenRenderbuffers(1, &w.msaa_color_rb);
  glBindRenderbuffer(GL_RENDERBUFFER, w.msaa_color_rb);
  glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_RGBA8, width,
                                   height);
  glGenRenderbuffers(1, &w.msaa_depth_rb);
  glBindRenderbuffer(GL_RENDERBUFFER, w.msaa_depth_rb);
  glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples,
                                   GL_DEPTH24_STENCIL8, width, height);
  glBindRenderbuffer(GL_RENDERBUFFER, 0);

  glGenFramebuffers(1, &w.msaa_fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, w.msaa_fbo);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                            GL_RENDERBUFFER, w.msaa_color_rb);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT,
                            GL_RENDERBUFFER, w.msaa_depth_rb);
  GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  if (status != GL_FRAMEBUFFER_COMPLETE) {
    spdlog::warn("Controller window '{}': offscreen anti-aliasing target is "
                 "incomplete (status 0x{:X}), drawing without anti-aliasing.",
                 w.window_title, (unsigned)status);
    destroyMsaaTarget(w);
    w.msaa_offscreen = false;
    return false;
  }
  w.msaa_width = width;
  w.msaa_height = height;
  return true;
}

void createControllerWindow(std::string title, std::string model_path) {
  controller_window w;
  w.gyro_sensitivity = 5.0f;
  w.logger = spdlog::get("3dco+");

  // On X11, a multisampled window can never be transparent (see
  // msaa_offscreen's doc comment in controller_window.h), so the window
  // gets no samples there and anti-aliasing is done offscreen instead.
  bool use_offscreen_msaa = false;
#if defined(__linux__)
  use_offscreen_msaa = glfwGetPlatform() == GLFW_PLATFORM_X11;
#endif
  glfwWindowHint(GLFW_SAMPLES, use_offscreen_msaa ? 0 : kControllerMsaaSamples);
  glfwWindowHint(GLFW_TRANSPARENT_FRAMEBUFFER, GLFW_TRUE);
  w.glfw_window =
      glfwCreateWindow(defaultWidth, defaultHeight, title.c_str(), NULL, NULL);
  if (!w.glfw_window) {
    spdlog::error("Failed to create controller window: {}", title);
    glfwTerminate();
    return;
  }
  // makeContextCurrentSafe() (see its own doc comment,
  // controller_window.h) keeps GLAD's dispatch table synced to
  // whichever context is actually current - required here, since this
  // window's GL context is its own, separate, non-shared one.
  makeContextCurrentSafe(w.glfw_window);
  // Never vsync (see drawControllerWindows()) - set once here, since
  // swap interval is per-context state.
  glfwSwapInterval(0);
  w.window_title = title;
  w.msaa_offscreen = use_offscreen_msaa;
  setWindowClickThrough(w.glfw_window, false); // default: no passthrough
  w.click_through_last_applied = false;

  glEnable(GL_MULTISAMPLE);

  // ---- Diagnostics for transparency issues ----
  // GLFW_TRANSPARENT_FRAMEBUFFER can silently fail depending on the
  // GPU driver / platform combo. If the background renders solid instead
  // of see-through, check this log line: glfw_transparent_attrib=0 means
  // GLFW itself never actually got a transparency-capable framebuffer for
  // this window, no matter what hint we requested — that's the real,
  // authoritative signal (GL_ALPHA_BITS isn't usable here: it's a
  // compatibility-profile-only query that glad doesn't expose for a core
  // profile context).
  {
    int transparent_attrib =
        glfwGetWindowAttrib(w.glfw_window, GLFW_TRANSPARENT_FRAMEBUFFER);
    const char *gl_vendor = (const char *)glGetString(GL_VENDOR);
    const char *gl_renderer = (const char *)glGetString(GL_RENDERER);
#if defined(__linux__)
    int platform = glfwGetPlatform();
    const char *platform_name = platform == GLFW_PLATFORM_WAYLAND ? "Wayland"
                                : platform == GLFW_PLATFORM_X11   ? "X11"
                                                                  : "unknown";
#else
    const char *platform_name = "n/a";
#endif
    spdlog::info("Controller window '{}': platform={} gl_vendor='{}' "
                 "gl_renderer='{}' glfw_transparent_attrib={}",
                 title, platform_name, gl_vendor ? gl_vendor : "?",
                 gl_renderer ? gl_renderer : "?", transparent_attrib);
    // Authoritative signal used to warn the user in the UI (see
    // settings_window.cpp): if GLFW itself reports the framebuffer isn't
    // transparent even right after we requested it, no amount of
    // clear-color/alpha juggling in our draw call will fix it — the
    // driver/display server never granted an alpha-capable surface.
    // (On Windows this no longer matters for Transparent Background
    // itself - see createCompanionWindow() - but is still relevant on
    // Linux/macOS, which use GLFW's native transparent framebuffer.)
    w.transparency_supported = (transparent_attrib == GLFW_TRUE);
    if (!w.transparency_supported) {
      spdlog::warn("Controller window '{}': transparent framebuffer was NOT "
                   "granted by the driver/display server. \"Transparent "
                   "Background\" will not work as expected on this system.",
                   title);
#if defined(__linux__)
      // On X11 the usual cause left after the fix above is that no
      // compositor was running when this window was created.
      if (use_offscreen_msaa)
        spdlog::warn("Controller window '{}': on X11 a transparent window "
                     "needs a running compositor (for example Xfce: Window "
                     "Manager Tweaks > Compositor > Enable display "
                     "compositing). Turn it on, then restart 3dco+.",
                     title);
#endif
    }
  }

  GLFWimage images[1];
  images[0].pixels = stbi_load_from_memory(
      Embedded::icon_data, static_cast<int>(Embedded::icon_size),
      &images[0].width, &images[0].height, nullptr, 4);
  if (images[0].pixels) {
    glfwSetWindowIcon(w.glfw_window, 1, images);
    stbi_image_free(images[0].pixels);
  } else {
    spdlog::warn("Could not load embedded icon for controller window");
  }

  glfwSetScrollCallback(w.glfw_window, controller_window_scroll_callback);
  installControllerWindowCallbacks(w);
  w.lastFrame = glfwGetTime();

  make_grid(w);
  lightingSpecification(w);

  createShader(w.shader, vertex_shader_code.c_str(),
               fragment_shader_code.c_str());
  createShader(w.grid_shader, grid_vertex_shader_code.c_str(),
               grid_fragment_shader_code.c_str());
  createShader(w.light_source_shader, light_source_vertex_shader_code.c_str(),
               light_source_fragment_shader_code.c_str());
  createShader(w.touch_shader, touch_area_vertex_shader_code.c_str(),
               touch_area_fragment_shader_code.c_str());

  direct_light d;
  w.direct_lights.push_back(d);

  loadModel(w.model, model_path);

  if (w.model.meshes.empty()) {
    spdlog::error("Failed to load any meshes for model at '{}'.", model_path);
  } else {
    spdlog::info("Loaded {} meshes from '{}'.", w.model.meshes.size(),
                 model_path);
  }

  w.model_name = get_top_folder(model_path);

  if (model_path == "dummy") {
    spdlog::info("Creating import preview window (no controller)");
    w.sdl_controller = nullptr;
    w.sdl_joystick = nullptr;
    w.is_gamecontroller = false;
    w.gyro_enabled = false;
    w.gyro_sensor = nullptr;
    w.accel_sensor = nullptr;
    w.scroll_to_resize = false;
    w.drag_to_move = false;
    w.freelook = false;
    w.mouse_first_click = true;
  }
  if (model_path != "dummy") {
    int num_joysticks = 0;
    SDL_JoystickID *joy_ids = SDL_GetJoysticks(&num_joysticks);
    if (num_joysticks == 0) {
      spdlog::error("No joysticks found.");
    } else {
      spdlog::info("Found {} joystick(s).", num_joysticks);
      for (int i = 0; i < num_joysticks; ++i) {
        SDL_JoystickID id = joy_ids[i];
        const char *name = SDL_GetJoystickNameForID(id);
        bool is_game = SDL_IsGamepad(id);
        spdlog::debug("Device {}: {} (gamecontroller: {})", i,
                      name ? name : "Unknown", is_game);
      }

      int chosen = 0;
      SDL_JoystickID chosenID = joy_ids[chosen];

      if (SDL_IsGamepad(chosenID)) {
        w.sdl_controller = SDL_OpenGamepad(chosenID);
        w.is_gamecontroller = true;
        w.joystick_index = chosen;
        if (w.sdl_controller) {
          spdlog::info("Opened gamecontroller: {}",
                       SDL_GetGamepadName(w.sdl_controller));
          // Safely enable gyro
          if (SDL_SetGamepadSensorEnabled(w.sdl_controller, SDL_SENSOR_GYRO,
                                          true) == 0) {
            spdlog::info("Controller has gyro: true");
            w.gyro_enabled = true;
            // Optionally read a first sample to verify, but don't rely on it.
            float dummy[3];
            if (SDL_GetGamepadSensorData(w.sdl_controller, SDL_SENSOR_GYRO,
                                         dummy, 3) == 0) {
              w.gyro_toggled = true; // first read will set time properly
            } else {
              spdlog::warn("Initial gyro read failed: {}", SDL_GetError());
            }
          } else {
            spdlog::warn("Failed to enable gyro sensor: {}", SDL_GetError());
          }
          if (SDL_GamepadHasSensor(w.sdl_controller, SDL_SENSOR_GYRO)) {
            if (SDL_SetGamepadSensorEnabled(w.sdl_controller, SDL_SENSOR_GYRO,
                                            true) == 0) {
              spdlog::info("Gyro sensor enabled successfully.");
              w.gyro_enabled = true;
              // Verify it's actually enabled
              if (SDL_GamepadSensorEnabled(w.sdl_controller, SDL_SENSOR_GYRO)) {
                spdlog::info("Gyro sensor is now active.");
              } else {
                spdlog::warn(
                    "Sensor enabled flag returned false after enabling.");
              }
            } else {
              spdlog::warn("Failed to enable gyro: {}", SDL_GetError());
            }
          } else {
            spdlog::warn("Controller does not have a gyro sensor.");
          }
        } else {
          spdlog::error("Failed to open gamecontroller {}: {}", chosen,
                        SDL_GetError());
        }
      } else {
        w.sdl_joystick = SDL_OpenJoystick(chosenID);
        spdlog::warn("Generic joystick opened – you may need to manually map "
                     "buttons in the Mapping section.");
        w.is_gamecontroller = false;
        w.joystick_index = chosen;
        if (w.sdl_joystick) {
          spdlog::info("Opened generic joystick: {}",
                       SDL_GetJoystickName(w.sdl_joystick));
          SDL_JoystickID joyID = SDL_GetJoystickID(w.sdl_joystick);

          // ---- Sensors ----
          int num_sensors = 0;
          SDL_SensorID *sensor_ids = SDL_GetSensors(&num_sensors);
          if (sensor_ids) {
            for (int s = 0; s < num_sensors; ++s) {
              SDL_SensorID sensorID = sensor_ids[s];
              SDL_Sensor *sensor = SDL_OpenSensor(sensorID);
              if (!sensor)
                continue;
              SDL_SensorType type = SDL_GetSensorType(sensor);
              if (type == SDL_SENSOR_GYRO) {
                if (sensorID == joyID) {
                  w.gyro_sensor = sensor;
                  w.gyro_enabled = true;
                  spdlog::info("Gyro sensor opened (ID {})", sensorID);
                  break;
                } else {
                  SDL_CloseSensor(sensor);
                }
              } else if (type == SDL_SENSOR_ACCEL) {
                if (sensorID == joyID) {
                  w.accel_sensor = sensor;
                  spdlog::info("Accel sensor opened (ID {})", sensorID);
                  break;
                } else {
                  SDL_CloseSensor(sensor);
                }
              } else {
                SDL_CloseSensor(sensor);
              }
            }
            // Fallback: if we didn't find the matching sensor, take the first
            // gyro/accel
            if (!w.gyro_sensor) {
              for (int s = 0; s < num_sensors; ++s) {
                SDL_SensorID sensorID = sensor_ids[s];
                SDL_Sensor *sensor = SDL_OpenSensor(sensorID);
                if (!sensor)
                  continue;
                if (SDL_GetSensorType(sensor) == SDL_SENSOR_GYRO) {
                  w.gyro_sensor = sensor;
                  w.gyro_enabled = true;
                  spdlog::info("Gyro sensor opened by fallback (ID {})",
                               sensorID);
                  break;
                } else {
                  SDL_CloseSensor(sensor);
                }
              }
            }
            if (!w.accel_sensor) {
              for (int s = 0; s < num_sensors; ++s) {
                SDL_SensorID sensorID = sensor_ids[s];
                SDL_Sensor *sensor = SDL_OpenSensor(sensorID);
                if (!sensor)
                  continue;
                if (SDL_GetSensorType(sensor) == SDL_SENSOR_ACCEL) {
                  w.accel_sensor = sensor;
                  spdlog::info("Accel sensor opened by fallback (ID {})",
                               sensorID);
                  break;
                } else {
                  SDL_CloseSensor(sensor);
                }
              }
            }
            SDL_free(sensor_ids);
          }
        } else {
          spdlog::error("Failed to open generic joystick {}: {}", chosen,
                        SDL_GetError());
        }
      }
    }
    SDL_free(joy_ids);
  }

  w.gyro_matrix = glm::mat4(1.0f);

  for (int i = 0; i < 128; ++i) {
    w.last_joy_button_values[i] = false;
  }
  for (int i = 0; i < 64; ++i) {
    w.last_button_values[i] = false;
  }

#if defined(_WIN32)
  createCompanionWindow(w.transparent_overlay, w.glfw_window, &w.click_through,
                        w.window_title);
#endif

  // Second ImGui context for this window's own Middle Mouse Button
  // context menu - see controller_imgui_ctx's own doc comment
  // (controller_window.h) for why this exists at all. Initialized
  // after glfwSetScrollCallback() above (not before): Dear ImGui's
  // GLFW backend detects and chains to any callback already set on
  // the window at init time, so this order lets both this app's own
  // scroll-to-zoom and ImGui's own scroll handling for the menu work
  // side by side, neither silently overwriting the other.
  {
    GLFWwindow *previousContext = glfwGetCurrentContext();
    makeContextCurrentSafe(w.glfw_window);
    ImGuiContext *previousImgui = ImGui::GetCurrentContext();
    w.controller_imgui_ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(w.controller_imgui_ctx);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::StyleColorsDark();
    applyCustomImGuiTheme();
    setupAppFonts(ImGui::GetIO());

#if defined(IMGUI_IMPL_OPENGL_ES2)
    const char *glsl_version = "#version 100";
#elif defined(__APPLE__)
    const char *glsl_version = "#version 150";
#else
    const char *glsl_version = "#version 130";
#endif
    ImGui_ImplGlfw_InitForOpenGL(w.glfw_window, true);
    w.controller_imgui_backend_ready = ImGui_ImplOpenGL3_Init(glsl_version);
    if (!w.controller_imgui_backend_ready) {
      spdlog::error("Failed to initialize ImGui OpenGL3 backend for "
                    "controller window '{}'.",
                    title);
    }

    if (previousImgui)
      ImGui::SetCurrentContext(previousImgui);
    if (previousContext)
      makeContextCurrentSafe(previousContext);
  }

  windows.push_back(w);
}

// Corrects a touchpoint mesh's parenting so it sits exactly at its
// touchpad's own origin (parentIndex pointing at the touchpad,
// position zeroed) rather than wherever it happened to be positioned/
// parented in the model file. Without this, a touch-position offset
// of exactly zero (touch_X/Y = 0.5, i.e. "centered") would still land
// wherever this mesh's own leftover position/parenting puts it -
// which has no guaranteed relationship to the touchpad's actual
// center at all. Previously only ever ran for real hardware
// touchscreen input; mouse-bound touchpoints never got this same
// correction, so a mouse-driven touchpoint's "centered" position was
// only ever centered by coincidence, not by construction. Silently
// does nothing if this mesh has no touchpad ancestor to anchor to
// (also no ordinary touchpad mesh exists anywhere in the model) -
// there's nothing meaningful to correct toward in that case.
void anchorTouchpointToTouchpad(controller_window &w, int meshIdx) {
  Mesh &mesh = w.model.meshes[meshIdx];
  int touchpadIdxFound = getTouchpadAncestor(w.model, meshIdx);
  if (touchpadIdxFound == -1) {
    for (int i = 0; i < (int)w.model.meshes.size(); ++i) {
      if (i != meshIdx && w.model.meshes[i].isTouchpad &&
          !wouldCreateCycle(w.model, meshIdx, i)) {
        touchpadIdxFound = i;
        break;
      }
    }
  }
  if (touchpadIdxFound == -1 || touchpadIdxFound == meshIdx ||
      wouldCreateCycle(w.model, meshIdx, touchpadIdxFound))
    return;
  if (mesh.parentIndex != touchpadIdxFound || mesh.position[0] != 0.0f ||
      mesh.position[1] != 0.0f || mesh.position[2] != 0.0f) {
    mesh.parentIndex = touchpadIdxFound;
    mesh.position[0] = 0.0f;
    mesh.position[1] = 0.0f;
    mesh.position[2] = 0.0f;
    mesh.useCustomScale = false;
    spdlog::info("Anchored touchpoint '{}' to touchpad '{}'", mesh.name,
                 w.model.meshes[touchpadIdxFound].name);
  }
}

// Shared by applyMappingToMeshes() below and resolveExtraBinding() -
// hoisted out of applyMappingToMeshes() (where this used to be a
// local static) so both can use the same lazily-built map without
// duplicating the scancode-name-table walk.
static const std::unordered_map<std::string, SDL_Scancode> &
getKeyNameMap() {
  static const std::unordered_map<std::string, SDL_Scancode> keyMap = []() {
    std::unordered_map<std::string, SDL_Scancode> map;
    for (int i = 0; i < SDL_SCANCODE_COUNT; ++i) {
      SDL_Scancode sc = static_cast<SDL_Scancode>(i);
      const char *name = SDL_GetScancodeName(sc);
      if (name && strcmp(name, "UNKNOWN") != 0) {
        std::string key = "key_";
        for (const char *p = name; *p; ++p)
          key.push_back(tolower(*p));
        // NOTE: SDL2's scancode name table is not 1:1 - SDL_SCANCODE_RETURN
        // (40) and SDL_SCANCODE_RETURN2 (158) are BOTH named "Return". Since
        // we iterate scancodes in ascending order, use emplace() (first
        // write wins) instead of operator[] (last write wins), so the main
        // Return/Enter key keeps its canonical, lower scancode instead of
        // being silently remapped to RETURN2 - a scancode none of our
        // platform keyboard backends ever actually produce. Without this,
        // "keyboard:key_return" bindings are captured correctly (capture
        // reads the pressed scancode directly) but never highlight during
        // normal use (playback goes through this map).
        map.emplace(key, sc);
      }
    }
    return map;
  }();
  return keyMap;
}

// Keyboard keys and mouse inputs this window's model is bound to
// (primary and extra bindings) - the network sender only forwards
// these. See controller_window_input().
struct NetBoundInputs {
  std::vector<SDL_Scancode> keys;
  bool mouse_buttons[8] = {};
  bool mouse_motion = false;
  bool mouse_scroll = false;
};

static NetBoundInputs collectNetBoundInputs(const controller_window &w) {
  NetBoundInputs out;
  const auto &keyMap = getKeyNameMap();
  std::set<SDL_Scancode> keys;
  auto add = [&](const std::string &binding) {
    size_t colon = binding.find(':');
    if (colon == std::string::npos)
      return;
    std::string type = binding.substr(0, colon);
    std::string value = binding.substr(colon + 1);
    if (type == "keyboard") {
      auto it = keyMap.find(value);
      if (it != keyMap.end())
        keys.insert(it->second);
    } else if (type == "mouse") {
      if (value == "mouse_xy" || value == "mouse_x" || value == "mouse_y")
        out.mouse_motion = true;
      else if (value == "mouse_scroll_xy" || value == "mouse_scroll_x" ||
               value == "mouse_scroll_y")
        out.mouse_scroll = true;
      else if (int b = mouseButtonIndex(value); b >= 0)
        out.mouse_buttons[b] = true;
    }
  };
  for (const Mesh &mesh : w.model.meshes) {
    add(mesh.inputBinding);
    for (const MeshBinding &b : mesh.extraBindings)
      add(b.inputBinding);
  }
  out.keys.assign(keys.begin(), keys.end());
  return out;
}

// Resolves one MeshBinding's own travel_value/travel_signed from its
// own live input state - the "extra bindings" equivalent of the
// button/hat/axis-as-direction/keyboard-key/mouse-button branches in
// applyMappingToMeshes() just below, deliberately mirroring that
// exact matching logic so an extra binding behaves identically to a
// primary one for every binding kind it supports. Scope is
// deliberately narrower than the primary binding's own: no
// leftstick/rightstick/raw-axis-passthrough/touchpad support here -
// see MeshBinding's own doc comment (model.h) for why. Malformed/
// unsupported bindings are left at 0 (silently, same "skip and move
// on" philosophy as applyMappingToMeshes()'s own catch block) rather
// than logged per-frame - the primary binding on the same mesh, if
// similarly malformed, already produces a warning once.
static void resolveExtraBinding(controller_window &w, MeshBinding &b) {
  b.travel_value = 0.0f;
  b.travel_signed = 0.0f;

  if (b.inputBinding.empty())
    return;
  size_t colon = b.inputBinding.find(':');
  if (colon == std::string::npos)
    return;
  std::string type = b.inputBinding.substr(0, colon);
  std::string value = b.inputBinding.substr(colon + 1);

  try {
    if (type == "gamepad" || type == "joystick") {
      bool useRaw = (type == "joystick");
      if (value.empty() || value == "leftstick" || value == "rightstick")
        return; // not supported for extra bindings - see doc comment above

      char prefix = value[0];
      if (prefix == 'b') {
        int num = std::stoi(value.substr(1));
        bool pressed = get_button_value_choice(w, num, useRaw);
        if (b.invert)
          pressed = !pressed;
        b.travel_value = pressed ? 1.0f : 0.0f;
      } else if (prefix == 'a') {
        int num;
        bool isDirection = false;
        int dir = 0;
        if (value.back() == '+') {
          isDirection = true;
          dir = 1;
          num = std::stoi(value.substr(1, value.size() - 2));
        } else if (value.back() == '-') {
          isDirection = true;
          dir = -1;
          num = std::stoi(value.substr(1, value.size() - 2));
        } else {
          num = std::stoi(value.substr(1));
        }
        float axisVal = get_axis_value_choice(w, num, useRaw);
        if (b.invert)
          axisVal = -axisVal;
        if (isDirection) {
          bool pressed = (dir > 0) ? (axisVal > 0.5f) : (axisVal < -0.5f);
          b.travel_value = pressed ? 1.0f : 0.0f;
          b.travel_signed = pressed ? (dir > 0 ? 1.0f : -1.0f) : 0.0f;
        } else {
          b.travel_signed = axisVal;
          b.travel_value = fabs(axisVal);
        }
      } else if (prefix == 'h') {
        size_t dot = value.find('.');
        if (dot == std::string::npos)
          return;
        int num = std::stoi(value.substr(1, dot - 1));
        int hatDir = std::stoi(value.substr(dot + 1));
        Uint8 hatVal = getHatValue(w, num);
        Uint8 sdlDir = 0;
        switch (hatDir) {
        case 0: sdlDir = SDL_HAT_UP; break;
        case 1: sdlDir = SDL_HAT_RIGHTUP; break;
        case 2: sdlDir = SDL_HAT_RIGHT; break;
        case 3: sdlDir = SDL_HAT_RIGHTDOWN; break;
        case 4: sdlDir = SDL_HAT_DOWN; break;
        case 5: sdlDir = SDL_HAT_LEFTDOWN; break;
        case 6: sdlDir = SDL_HAT_LEFT; break;
        case 7: sdlDir = SDL_HAT_LEFTUP; break;
        }
        bool pressed = (hatVal & sdlDir) != 0;
        if (b.invert)
          pressed = !pressed;
        b.travel_value = pressed ? 1.0f : 0.0f;
      }
    } else if (type == "keyboard") {
      if (value.empty())
        return;
      const auto &keyMap = getKeyNameMap();
      auto it = keyMap.find(value);
      if (it != keyMap.end()) {
        bool pressed = GlobalKeyboard::isPressed(it->second);
        if (b.invert)
          pressed = !pressed;
        b.travel_value = pressed ? 1.0f : 0.0f;
      }
    } else if (type == "mouse") {
      int button = -1;
      if (value == "mouse_left") button = 0;
      else if (value == "mouse_right") button = 1;
      else if (value == "mouse_middle") button = 2;
      else if (value == "mouse_4") button = 3;
      else if (value == "mouse_5") button = 4;
      else if (value == "mouse_6") button = 5;
      else if (value == "mouse_7") button = 6;
      else if (value == "mouse_8") button = 7;
      if (button >= 0 && button < 8) {
        bool pressed = GlobalKeyboard::isMouseButtonPressed(button);
        if (b.invert)
          pressed = !pressed;
        b.travel_value = pressed ? 1.0f : 0.0f;
      }
    }
  } catch (const std::exception &) {
    b.travel_value = 0.0f;
    b.travel_signed = 0.0f;
  }
}

void applyMappingToMeshes(controller_window &w, float globalMouseDx,
                          float globalMouseDy, float globalScrollDx,
                          float globalScrollDy) {
  const auto &keyMap = getKeyNameMap();

  const float MOUSE_SCALE = 0.005f;

  // ---- Early exit if no controller is connected ----
  if (!w.sdl_controller && !w.sdl_joystick) {
    for (auto &mesh : w.model.meshes) {
      // Only reset if the mesh is NOT a keyboard or mouse binding
      if (mesh.inputType != INPUT_TYPE_KEYBOARD &&
          mesh.inputType != INPUT_TYPE_MOUSE) {
        mesh.press = 0.0f;
        mesh.highlight_value = 0.0f;
        mesh.pull = 0.0f;
        mesh.axis_highlight_value = 0.0f;
        mesh.travel_value = 0.0f;
        mesh.travel_signed = 0.0f;
      }
    }
    // Do NOT return; continue so keyboard/mouse meshes get processed.
  }

  for (int meshIdx = 0; meshIdx < (int)w.model.meshes.size(); ++meshIdx) {
    Mesh &mesh = w.model.meshes[meshIdx];
    // Reset axis highlight value – will be set only for axis bindings below
    mesh.axis_highlight_value = 0.0f;
    mesh.travel_value = 0.0f;
    mesh.travel_signed = 0.0f;

    if (mesh.inputBinding.empty())
      continue;

    size_t colon = mesh.inputBinding.find(':');
    if (colon == std::string::npos)
      continue;
    std::string type = mesh.inputBinding.substr(0, colon);
    std::string value = mesh.inputBinding.substr(colon + 1);

    mesh.press = 0.0f;
    mesh.highlight_value = 0.0f;
    mesh.pull = 0.0f;

    // ------------------------------------------------------------------
    // Guard against malformed/incompatible bindings
    // ------------------------------------------------------------------
    try {

      if (type == "gamepad" || type == "joystick") {
        bool useRaw = (type == "joystick");

        if (value == "leftstick") {
          float lx = get_axis_value_choice(w, 0, useRaw);
          float ly = get_axis_value_choice(w, 1, useRaw);
          if (mesh.invert) {
            lx = -lx;
            ly = -ly;
          }
          mesh.stick_X = lx * 32767.0f;
          mesh.stick_Y = ly * 32767.0f;
          mesh.highlight_value = (fabs(lx) > 0.1f || fabs(ly) > 0.1f)
                                     ? std::max(fabs(lx), fabs(ly)) * 1.2f
                                     : 0.0f;

          float magnitude = sqrt(lx * lx + ly * ly);
          if (magnitude > 1.0f)
            magnitude = 1.0f;
          mesh.travel_value = magnitude;
          continue;
        } else if (value == "rightstick") {
          float rx = get_axis_value_choice(w, 2, useRaw);
          float ry = get_axis_value_choice(w, 3, useRaw);
          if (mesh.invert) {
            rx = -rx;
            ry = -ry;
          }
          mesh.stick_X = rx * 32767.0f;
          mesh.stick_Y = ry * 32767.0f;
          mesh.highlight_value = (fabs(rx) > 0.1f || fabs(ry) > 0.1f)
                                     ? std::max(fabs(rx), fabs(ry)) * 1.2f
                                     : 0.0f;
          float magnitude = sqrt(rx * rx + ry * ry);
          if (magnitude > 1.0f)
            magnitude = 1.0f;
          mesh.travel_value = magnitude;
          continue;
        }

        // An empty value ("gamepad:" / "joystick:" with nothing after the
        // colon) has no prefix character to read - bail out instead of
        // indexing value[0] on an empty string.
        if (value.empty())
          continue;

        char prefix = value[0];
        int num = 0, hatDir = -1;
        bool isDirection = false;
        int dir = 0;

        if (prefix == 'b') {
          num = std::stoi(value.substr(1));
          bool pressed = get_button_value_choice(w, num, useRaw);
          if (mesh.invert)
            pressed = !pressed;
          mesh.press = pressed ? 1.0f : 0.0f;
          mesh.highlight_value = pressed ? 1.0f : 0.0f;
          mesh.travel_value = mesh.press;
        } else if (prefix == 'a') {
          if (value.back() == '+') {
            isDirection = true;
            dir = 1;
            num = std::stoi(value.substr(1, value.size() - 2));
          } else if (value.back() == '-') {
            isDirection = true;
            dir = -1;
            num = std::stoi(value.substr(1, value.size() - 2));
          } else {
            num = std::stoi(value.substr(1));
          }
          float axisVal = get_axis_value_choice(w, num, useRaw);
          mesh.travel_signed = axisVal;
          if (mesh.invert)
            axisVal = -axisVal;
          mesh.axis_highlight_value = axisVal;
          mesh.travel_value = fabs(axisVal);

          if (isDirection) {
            bool pressed = (dir > 0) ? (axisVal > 0.5f) : (axisVal < -0.5f);
            mesh.press = pressed ? 1.0f : 0.0f;
            mesh.highlight_value = pressed ? 1.0f : 0.0f;
            mesh.axis_highlight_value =
                pressed ? (dir > 0 ? 1.0f : -1.0f) : 0.0f;
            mesh.travel_signed = pressed ? (dir > 0 ? 1.0f : -1.0f) : 0.0f;
          } else {
            // For non‑trigger axes, we want `press` to be 0 so it does not
            // cause a highlight. Triggers (gamepad axes 4 and 5) still need
            // `press` for their pull animation.
            if (type == "gamepad" && (num == 4 || num == 5)) {
              float val = std::max(0.0f, std::min(1.0f, axisVal));
              mesh.pull = val * 32767.0f;
              mesh.press = val; // used for trigger pull animation
            } else {
              mesh.pull = 0.0f;  // not used for non‑triggers
              mesh.press = 0.0f; // do NOT blend highlight via press
            }
            mesh.axis_highlight_value = axisVal;
            mesh.highlight_value = fabs(axisVal);
          }
        } else if (prefix == 'h') {
          size_t dot = value.find('.');
          if (dot != std::string::npos) {
            num = std::stoi(value.substr(1, dot - 1));
            hatDir = std::stoi(value.substr(dot + 1));
            Uint8 hatVal = getHatValue(w, num);
            Uint8 sdlDir = 0;
            switch (hatDir) {
            case 0:
              sdlDir = SDL_HAT_UP;
              break;
            case 1:
              sdlDir = SDL_HAT_RIGHTUP;
              break;
            case 2:
              sdlDir = SDL_HAT_RIGHT;
              break;
            case 3:
              sdlDir = SDL_HAT_RIGHTDOWN;
              break;
            case 4:
              sdlDir = SDL_HAT_DOWN;
              break;
            case 5:
              sdlDir = SDL_HAT_LEFTDOWN;
              break;
            case 6:
              sdlDir = SDL_HAT_LEFT;
              break;
            case 7:
              sdlDir = SDL_HAT_LEFTUP;
              break;
            }
            bool pressed = (hatVal & sdlDir) != 0;
            mesh.press = pressed ? 1.0f : 0.0f;
            mesh.highlight_value = pressed ? 1.0f : 0.0f;
            mesh.travel_value = mesh.press;
          }
        }

        if (type == "gamepad" && value.rfind("touch", 0) == 0) {
          std::string rest = value.substr(5);
          size_t underscore1 = rest.find('_');
          if (underscore1 != std::string::npos) {
            std::string touchStr = rest.substr(0, underscore1);
            std::string rest2 = rest.substr(underscore1 + 1);
            size_t underscore2 = rest2.find('_');
            if (underscore2 == std::string::npos) {
              std::string fingerStr = rest2;
              int touchpadIdx = std::stoi(touchStr);
              int fingerIdx = std::stoi(fingerStr.substr(1));
              if (touchpadIdx >= 0 && touchpadIdx < 4 && fingerIdx >= 0 &&
                  fingerIdx < 2) {
                auto &ts = w.touchpad_data[touchpadIdx][fingerIdx];
                if (ts.down) {
                  float x = ts.x;
                  float y = ts.y;
                  if (mesh.invert) {
                    x = 1.0f - x;
                    y = 1.0f - y;
                  }
                  mesh.touch_X = x;
                  mesh.touch_Y = y;
                  mesh.touch_state = 1;
                  mesh.glow_intensity = 1.0f;

                  anchorTouchpointToTouchpad(w, meshIdx);
                } else {
                  mesh.touch_state = 0;
                  mesh.glow_intensity = 0.0f;
                }
              }
            } else {
              std::string fingerStr = rest2.substr(0, underscore2);
              char axis = rest2.back();
              int touchpadIdx = std::stoi(touchStr);
              int fingerIdx = std::stoi(fingerStr.substr(1));

              int numTouchpads = SDL_GetNumGamepadTouchpads(w.sdl_controller);
              if (touchpadIdx >= numTouchpads)
                continue; // skip this mesh
              int numFingers = SDL_GetNumGamepadTouchpadFingers(
                  w.sdl_controller, touchpadIdx);
              if (fingerIdx >= numFingers)
                continue;

              if (touchpadIdx >= 0 && touchpadIdx < 4 && fingerIdx >= 0 &&
                  fingerIdx < 2) {
                auto &ts = w.touchpad_data[touchpadIdx][fingerIdx];
                if (ts.down) {
                  float val = (axis == 'x') ? ts.x : ts.y;
                  if (mesh.invert)
                    val = 1.0f - val;
                  if (axis == 'x')
                    mesh.touch_X = val;
                  else
                    mesh.touch_Y = val;
                  mesh.touch_state = 1;
                  mesh.glow_intensity = 1.0f;

                  anchorTouchpointToTouchpad(w, meshIdx);
                } else {
                  mesh.touch_state = 0;
                  mesh.glow_intensity = 0.0f;
                }
              }
            }
          }
          continue;
        }
      } else if (type == "mouse") {
        // Determine which delta to use based on binding name
        float dx = 0.0f, dy = 0.0f;
        if (value == "mouse_xy" || value == "mouse_x" || value == "mouse_y") {
          dx = globalMouseDx;
          dy = globalMouseDy;
        } else if (value == "mouse_scroll_xy" || value == "mouse_scroll_x" ||
                   value == "mouse_scroll_y") {
          dx = globalScrollDx;
          dy = globalScrollDy;
        }

        if (value == "mouse_xy" || value == "mouse_scroll_xy") {
          // ---- Scroll wheel: treat like a button ----
          if (value == "mouse_scroll_xy" || value == "mouse_scroll_x" ||
              value == "mouse_scroll_y") {
            // Scroll-wheel bindings previously tried to show
            // direction/magnitude as a stick-style X/Y position
            // (stick_X/stick_Y/pull) with a continuously-scaled
            // highlight. That didn't read well: these bindings are
            // normally used on a button-shaped mesh, not a joystick,
            // and a partial-brightness highlight looked more like a
            // bug than an intentional effect. This now just lights
            // the mesh fully the moment scroll motion is detected,
            // matching the plain on/off highlight every other button
            // binding uses.
            //
            // Scroll events are discrete per-tick deltas rather than
            // a held value, so a scroll tick sets a clean "stay lit
            // until this timestamp" deadline (see
            // scroll_highlight_until's doc comment) rather than an
            // actual accumulated position - without it, a single
            // scroll tick would flash for one frame and be easy to
            // miss. This is an instant on/instant off timer, not a
            // fade, so it reads exactly like any other button's press.
            bool scrolledX =
                value != "mouse_scroll_y" && fabs(globalScrollDx) > 0.001f;
            bool scrolledY =
                value != "mouse_scroll_x" && fabs(globalScrollDy) > 0.001f;
            if (scrolledX || scrolledY)
              w.scroll_highlight_until =
                  glfwGetTime() +
                  (double)w.scroll_highlight_duration_ms / 1000.0;

            bool lit = glfwGetTime() < w.scroll_highlight_until;
            mesh.press = lit ? 1.0f : 0.0f;
            mesh.highlight_value = lit ? 1.0f : 0.0f;
            continue;
          }

          dx *= w.mouse_sensitivity * MOUSE_SCALE;
          dy *= w.mouse_sensitivity * MOUSE_SCALE;
          bool isTouchPoint = mesh.isTouchpoint;
          if (isTouchPoint) {
            // REMOVED: clamping cap – raw input is passed directly
            mesh.touch_X += dx;
            mesh.touch_Y += dy;
            mesh.touch_X = std::max(0.0f, std::min(1.0f, mesh.touch_X));
            mesh.touch_Y = std::max(0.0f, std::min(1.0f, mesh.touch_Y));
            // Threshold deliberately well above sensor-noise level
            // (was 0.0001, tight enough that ordinary mouse jitter
            // could keep exceeding it and continuously refresh this
            // timestamp, meaning idle time - and therefore the
            // recenter-after-idle feature below - would rarely if
            // ever actually accumulate in real use, even though the
            // recenter logic itself is correct once genuinely idle).
            if (fabs(dx) > 0.001f || fabs(dy) > 0.001f)
              w.touchpoint_last_move_time[meshIdx] = glfwGetTime();
            mesh.touch_state = 1;
            mesh.glow_intensity = 1.0f;
            mesh.stick_X = 0.0f;
            mesh.stick_Y = 0.0f;
            mesh.highlight_value =
                (fabs(dx) > 0.01f || fabs(dy) > 0.01f) ? 1.0f : 0.0f;
            // Mouse-bound touchpoints never got the same self-healing
            // parent/position correction real touchscreen input
            // already had (see anchorTouchpointToTouchpad()'s own doc
            // comment) - without this, a "centered" touch offset would
            // only land at the touchpad's true center by coincidence,
            // not by construction.
            anchorTouchpointToTouchpad(w, meshIdx);
          } else {
            dx = std::max(-1.0f, std::min(1.0f, dx));
            dy = std::max(-1.0f, std::min(1.0f, dy));
            if (mesh.invert) {
              dx = -dx;
              dy = -dy;
            }
            mesh.stick_X = dx * 32767.0f;
            mesh.stick_Y = dy * 32767.0f;
            mesh.highlight_value = (fabs(dx) > 0.1f || fabs(dy) > 0.1f)
                                       ? std::max(fabs(dx), fabs(dy)) * 1.2f
                                       : 0.0f;
          }
          continue;
        } else if (value == "mouse_x" || value == "mouse_scroll_x") {
          float val = dx * w.mouse_sensitivity * MOUSE_SCALE;
          bool isTouchPoint = mesh.isTouchpoint;
          if (isTouchPoint) {
            // REMOVED: clamping cap
            if (mesh.invert)
              val = -val;
            mesh.touch_X += val;
            mesh.touch_X = std::max(0.0f, std::min(1.0f, mesh.touch_X));
            if (fabs(val) > 0.001f) // see the dx/dy threshold's comment above
              w.touchpoint_last_move_time[meshIdx] = glfwGetTime();
            mesh.touch_state = 1;
            mesh.glow_intensity = 1.0f;
            mesh.highlight_value = fabs(val) > 0.01f ? 1.0f : 0.0f;
            anchorTouchpointToTouchpad(w, meshIdx);
          } else {
            val = std::max(-1.0f, std::min(1.0f, val));
            if (mesh.invert)
              val = -val;
            mesh.stick_X = val * 32767.0f;
            mesh.highlight_value = fabs(val) > 0.1f ? fabs(val) * 1.2f : 0.0f;
          }
          continue;
        } else if (value == "mouse_y" || value == "mouse_scroll_y") {
          float val = dy * w.mouse_sensitivity * MOUSE_SCALE;
          bool isTouchPoint = mesh.isTouchpoint;
          if (isTouchPoint) {
            // REMOVED: clamping cap
            if (mesh.invert)
              val = -val;
            mesh.touch_Y += val;
            mesh.touch_Y = std::max(0.0f, std::min(1.0f, mesh.touch_Y));
            if (fabs(val) > 0.001f) // see the dx/dy threshold's comment above
              w.touchpoint_last_move_time[meshIdx] = glfwGetTime();
            mesh.touch_state = 1;
            mesh.glow_intensity = 1.0f;
            mesh.highlight_value = fabs(val) > 0.01f ? 1.0f : 0.0f;
            anchorTouchpointToTouchpad(w, meshIdx);
          } else {
            val = std::max(-1.0f, std::min(1.0f, val));
            if (mesh.invert)
              val = -val;
            mesh.stick_Y = val * 32767.0f;
            mesh.highlight_value = fabs(val) > 0.1f ? fabs(val) * 1.2f : 0.0f;
          }
          continue;
        } else {
          // Mouse buttons
          int button = -1;
          if (value == "mouse_left")
            button = 0;
          else if (value == "mouse_right")
            button = 1;
          else if (value == "mouse_middle")
            button = 2;
          else if (value == "mouse_4")
            button = 3;
          else if (value == "mouse_5")
            button = 4;
          else if (value == "mouse_6")
            button = 5;
          else if (value == "mouse_7")
            button = 6;
          else if (value == "mouse_8")
            button = 7;
          if (button >= 0 && button < 8) {
            bool pressed = GlobalKeyboard::isMouseButtonPressed(button);
            if (mesh.invert)
              pressed = !pressed;
            mesh.press = pressed ? 1.0f : 0.0f;
            mesh.highlight_value = pressed ? 1.0f : 0.0f;
            mesh.travel_value = mesh.press;
          }
          continue;
        }
      } else if (type == "keyboard") {
        if (value.empty()) {
          mesh.press = 0.0f;
          mesh.highlight_value = 0.0f;
        } else {
          auto it = keyMap.find(value);
          if (it != keyMap.end()) {
            bool pressed = GlobalKeyboard::isPressed(it->second);
            if (mesh.invert)
              pressed = !pressed;
            mesh.press = pressed ? 1.0f : 0.0f;
            mesh.highlight_value = pressed ? 1.0f : 0.0f;
            mesh.travel_value = mesh.press;
          } else {
            static std::set<std::string> warnedKeys;
            if (warnedKeys.insert(value).second) {
              spdlog::warn("Unknown keyboard key: {}", value);
            }
          }
        }
      }

    } catch (const std::exception &e) {
      // Most likely std::stoi choking on a malformed/unexpected binding
      // string (e.g. "gamepad:b" with no number, or an index that made
      // sense on the platform the model was saved on but not here). Log it
      // once per unique offending binding and move on instead of crashing.
      static std::set<std::string> warnedBadBindings;
      std::string key = mesh.name + "|" + mesh.inputBinding;
      if (warnedBadBindings.insert(key).second) {
        spdlog::warn("Skipping unusable input binding '{}' on mesh '{}': {}",
                     mesh.inputBinding, mesh.name, e.what());
      }
      mesh.press = 0.0f;
      mesh.highlight_value = 0.0f;
      mesh.pull = 0.0f;
      mesh.axis_highlight_value = 0.0f;
    }

    // Additional bindings (see Mesh::extraBindings' own doc comment,
    // model.h) - each resolved independently from its own live input,
    // same as the primary binding just above. Runs regardless of
    // whether the primary binding's own resolution above hit the try
    // or catch path - one binding being malformed shouldn't prevent
    // this mesh's other bindings from working.
    for (MeshBinding &b : mesh.extraBindings) {
      resolveExtraBinding(w, b);
      // A mesh highlights when ANY of its bindings is active, not just
      // the primary one - a mesh whose primary binding is idle but has
      // an active extra binding (e.g. a hat resting while its "left"
      // extra binding is held) should still visibly highlight.
      float activeAmount = fabs(b.travel_signed) > 0.001f
                               ? fabs(b.travel_signed)
                               : b.travel_value;
      if (activeAmount > mesh.highlight_value)
        mesh.highlight_value = activeAmount;
    }
  }
}

void controller_window_input() {
  SDL_PumpEvents();

  float globalMouseDx, globalMouseDy;
  GlobalKeyboard::getMouseDelta(globalMouseDx, globalMouseDy);

  float globalScrollDx, globalScrollDy;
  GlobalKeyboard::getScrollDelta(globalScrollDx, globalScrollDy);

  int globalMouseX, globalMouseY;
  GlobalKeyboard::getMousePosition(globalMouseX, globalMouseY);

  for (auto &w : windows) {
    if (!w.is_import_preview) {
      if (w.network_enabled && w.network_mode == 1) {
        // Receiver: read from network instead of controller
        receiveNetworkState(w);
        continue; // skip the rest of the controller processing
      }
      if (w.model.meshes.empty()) {
        spdlog::warn("Controller window has empty model meshes; skipping "
                     "controller input.");
      } else {
        // Gyro processing (with safety checks)
        if (w.gyro_enabled) {
          if (w.is_gamecontroller && w.sdl_controller) {
            int ret = SDL_GetGamepadSensorData(w.sdl_controller,
                                               SDL_SENSOR_GYRO, w.gyro_data, 3);
            if (ret >= 0) {
              if (isnan(w.gyro_data[0]) || isnan(w.gyro_data[1]) ||
                  isnan(w.gyro_data[2])) {
                spdlog::debug("Gyro data contains NaN, skipping frame");
                goto skip_gyro_processing;
              }
              if (fabs(w.gyro_data[0]) < 1e-6f &&
                  fabs(w.gyro_data[1]) < 1e-6f &&
                  fabs(w.gyro_data[2]) < 1e-6f) {
                goto skip_gyro_processing;
              }
              if (w.gyro_debug_logging) {
                static int gyro_log_counter = 0;
                if (++gyro_log_counter % 60 == 0) { // Log every 60 frames
                  glm::vec3 euler =
                      glm::eulerAngles(glm::quat_cast(w.gyro_matrix));
                  spdlog::debug(
                      "Gyro Euler: yaw={:.3f} pitch={:.3f} roll={:.3f}",
                      glm::degrees(euler.y), glm::degrees(euler.x),
                      glm::degrees(euler.z));
                }
              }
              double current_time = glfwGetTime(); // seconds
              if (w.gyro_toggled) {
                w.gyro_time = current_time;
                w.gyro_toggled = false;
              } else {
                float dt = (float)(current_time - w.gyro_time);
                dt = glm::clamp(dt, 0.0001f, 0.1f);
                const float SCALE = 0.1f;
                float sens = w.gyro_sensitivity * SCALE;
                w.gyro_matrix =
                    glm::rotate(w.gyro_matrix, w.gyro_data[0] * dt * sens,
                                glm::vec3(1, 0, 0));
                w.gyro_matrix =
                    glm::rotate(w.gyro_matrix, w.gyro_data[1] * dt * sens,
                                glm::vec3(0, 1, 0));
                w.gyro_matrix =
                    glm::rotate(w.gyro_matrix, w.gyro_data[2] * dt * sens,
                                glm::vec3(0, 0, 1));
                w.gyro_matrix[3][0] = 0.0f;
                w.gyro_matrix[3][1] = 0.0f;
                w.gyro_matrix[3][2] = 0.0f;
                w.gyro_matrix[3][3] = 1.0f;
                glm::mat3 rot = glm::mat3(w.gyro_matrix);
                glm::vec3 col0 = rot[0];
                glm::vec3 col1 = rot[1];
                glm::vec3 col2 = rot[2];
                col0 = glm::normalize(col0);
                col1 = glm::normalize(col1 - glm::dot(col0, col1) * col0);
                col2 = glm::cross(col0, col1);
                rot = glm::mat3(col0, col1, col2);
                w.gyro_matrix = glm::mat4(rot);
                if (w.reset_gyro_button1 >= 0 && w.reset_gyro_button2 >= 0) {
                  if (get_button_value_choice(w, w.reset_gyro_button1, true) &&
                      get_button_value_choice(w, w.reset_gyro_button2, true)) {
                    w.gyro_matrix = glm::mat4(1.0f);
                    w.network_gyro_reset = true;
                    if (w.gyro_debug_logging)
                      spdlog::debug("Gyro reset via button combo");
                  }
                }
                w.gyro_time = current_time;
                glm::vec3 up_error =
                    glm::cross(glm::vec3(0, 1, 0),
                               glm::vec3(0, 1, 0) * glm::mat3(w.gyro_matrix));
                if (glm::length(up_error) > 0.001f) {
                  w.gyro_matrix =
                      glm::rotate(w.gyro_matrix, w.gyro_correction * 0.0001f,
                                  glm::normalize(up_error));
                }
                glm::vec3 right_error =
                    glm::cross(glm::vec3(1, 0, 0),
                               glm::vec3(1, 0, 0) * glm::mat3(w.gyro_matrix));
                if (glm::length(right_error) > 0.001f) {
                  w.gyro_matrix =
                      glm::rotate(w.gyro_matrix, w.gyro_correction * 0.0001f,
                                  glm::normalize(right_error));
                }
                if (w.reset_gyro_button1 >= 0 && w.reset_gyro_button2 >= 0) {
                  if (get_button_value_choice(w, w.reset_gyro_button1, true) &&
                      get_button_value_choice(w, w.reset_gyro_button2, true)) {
                    w.gyro_matrix = glm::mat4(1.0f);
                    if (w.gyro_debug_logging)
                      spdlog::debug("Gyro reset via button combo");
                  }
                }
                if (w.gyro_debug_logging) {
                  static int log_counter = 0;
                  if (++log_counter % 120 == 0) {
                    glm::vec3 euler =
                        glm::eulerAngles(glm::quat_cast(w.gyro_matrix));
                    spdlog::debug(
                        "Gyro Euler: yaw={:.3f} pitch={:.3f} roll={:.3f}",
                        glm::degrees(euler.y), glm::degrees(euler.x),
                        glm::degrees(euler.z));
                  }
                }
                w.gyro_time = current_time;
              }
            }
          } else if (w.gyro_sensor) {
            float sensor_data[3];
            if (SDL_GetSensorData(w.gyro_sensor, sensor_data, 3) == 0) {
              w.gyro_data[0] = sensor_data[0];
              w.gyro_data[1] = sensor_data[1];
              w.gyro_data[2] = sensor_data[2];
            } else {
              spdlog::debug("Failed to read gyro sensor data: {}",
                            SDL_GetError());
            }
          } else {
            spdlog::warn("Gyro enabled but no valid source; disabling.");
            w.gyro_enabled = false;
            w.gyro_debug_logging = false;
          }
        skip_gyro_processing:;
        }

        // Touchpad data (with bounds checking)
        if (w.is_gamecontroller && w.sdl_controller) {
          int touch_pads = SDL_GetNumGamepadTouchpads(w.sdl_controller);
          // ---- SAFETY: clamp to our array size ----
          if (touch_pads > 4)
            touch_pads = 4;
          for (int t = 0; t < touch_pads; ++t) {
            int numFingers =
                SDL_GetNumGamepadTouchpadFingers(w.sdl_controller, t);
            if (numFingers > 2)
              numFingers = 2;
            for (int f = 0; f < numFingers; ++f) {
              SDL_GetGamepadTouchpadFinger(
                  w.sdl_controller, t, f, &w.touchpad_data[t][f].down,
                  &w.touchpad_data[t][f].x, &w.touchpad_data[t][f].y, nullptr);
            }
          }
        }

        // LOGGING (unchanged)
        if (g_log_controller) {
          if (w.is_gamecontroller && w.sdl_controller) {
            SDL_Joystick *joy = SDL_GetGamepadJoystick(w.sdl_controller);
            if (joy) {
              int numJoyButtons = SDL_GetNumJoystickButtons(joy);
              // ---- SAFETY: clamp to our array size ----
              if (numJoyButtons > 128)
                numJoyButtons = 128;
              for (int b = 0; b < numJoyButtons; ++b) {
                bool pressed = SDL_GetJoystickButton(joy, b);
                if (pressed && !w.last_joy_button_values[b]) {
                  spdlog::info("[b{}] Joystick Button {} pressed", b, b);
                }
                w.last_joy_button_values[b] = pressed;
              }
              for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; ++b) {
                bool pressed = SDL_GetGamepadButton(w.sdl_controller,
                                                    (SDL_GamepadButton)b);
                if (pressed && !w.last_button_values[b]) {
                  std::string name = (b >= 0 && b < 21)
                                         ? button_names[b]
                                         : "Button " + std::to_string(b);
                  spdlog::info("[b{}] {} pressed", b, name);
                }
                w.last_button_values[b] = pressed;
              }
              int numTouchpads = SDL_GetNumGamepadTouchpads(w.sdl_controller);
              if (numTouchpads > 4)
                numTouchpads = 4;
              for (int t = 0; t < numTouchpads; ++t) {
                int numFingers =
                    SDL_GetNumGamepadTouchpadFingers(w.sdl_controller, t);
                if (numFingers > 2)
                  numFingers = 2;
                for (int f = 0; f < numFingers; ++f) {
                  bool down;
                  float x, y;
                  if (SDL_GetGamepadTouchpadFinger(w.sdl_controller, t, f,
                                                   &down, &x, &y,
                                                   nullptr) == 0) {
                    if (down) {
                      spdlog::info(
                          "Touchpad {} finger {} down at ({:.3f}, {:.3f})", t,
                          f, x, y);
                    }
                  }
                }
              }
            }
          } else if (!w.is_gamecontroller && w.sdl_joystick) {
            int numButtons = SDL_GetNumJoystickButtons(w.sdl_joystick);
            // ---- SAFETY: clamp to our array size ----
            if (numButtons > 128)
              numButtons = 128;
            for (int i = 0; i < numButtons; ++i) {
              bool pressed = SDL_GetJoystickButton(w.sdl_joystick, i);
              if (pressed && !w.last_joy_button_values[i]) {
                spdlog::info("[b{}] Generic Button {} pressed", i, i);
              }
              w.last_joy_button_values[i] = pressed;
            }
            int numAxes = SDL_GetNumJoystickAxes(w.sdl_joystick);
            for (int i = 0; i < numAxes; ++i) {
              float val = SDL_GetJoystickAxis(w.sdl_joystick, i) / 32767.0f;
              std::string label = "Generic Axis " + std::to_string(i);
              logAxisChange(w, i, val, label);
            }
            int numHats = SDL_GetNumJoystickHats(w.sdl_joystick);
            for (int i = 0; i < numHats; ++i) {
              Uint8 hatVal = SDL_GetJoystickHat(w.sdl_joystick, i);
              logHatChange(w, i, hatVal);
            }
          }
        }

        if (g_log_keyboard) {
          static std::array<bool, SDL_SCANCODE_COUNT> lastKeyState{};
          static bool keyboardLogInitialized = false;
          for (int i = 0; i < SDL_SCANCODE_COUNT; ++i) {
            bool pressed =
                GlobalKeyboard::isPressed(static_cast<SDL_Scancode>(i));
            if (keyboardLogInitialized && pressed != lastKeyState[i]) {
              const char *name =
                  SDL_GetScancodeName(static_cast<SDL_Scancode>(i));
              spdlog::info("[keyboard] Key '{}' {}", name,
                           pressed ? "pressed" : "released");
            }
            lastKeyState[i] = pressed;
          }
          keyboardLogInitialized = true;
        }

        if (g_log_mouse) {
          static std::array<bool, 8> prevMouseButtons{};
          static bool mouseLogInitialized = false;
          if (!mouseLogInitialized) {
            for (int b = 0; b < 8; ++b)
              prevMouseButtons[b] = GlobalKeyboard::isMouseButtonPressed(b);
            mouseLogInitialized = true;
          }
          for (int b = 0; b < 8; ++b) {
            bool current = GlobalKeyboard::isMouseButtonPressed(b);
            if (current != prevMouseButtons[b]) {
              const char *name = getMouseButtonName(b);
              std::string buttonName;
              if (name) {
                buttonName = name;
              } else {
                buttonName = "Button " + std::to_string(b);
              }
              spdlog::info("[mouse] {} {}", buttonName,
                           current ? "pressed" : "released");
              prevMouseButtons[b] = current;
            }
          }

          // ---- Log mouse movement direction using ASCII arrows ----
          static float last_log_mouse_x = 0.0f, last_log_mouse_y = 0.0f;
          float dx = globalMouseX - last_log_mouse_x;
          float dy = -(globalMouseY -
                       last_log_mouse_y); // Invert Y for screen coordinates
          float distance_sq = dx * dx + dy * dy;
          if (distance_sq > 25.0f) { // 5.0f squared
            const char *direction = "";
            float angle = atan2(dy, dx) * 180.0f / 3.14159265f;

            // Normalize angle to 0-360
            if (angle < 0)
              angle += 360.0f;

            // Determine direction (8 directions)
            if (angle >= 22.5f && angle < 67.5f)
              direction = "NE"; // Up-Right
            else if (angle >= 67.5f && angle < 112.5f)
              direction = "N"; // Up
            else if (angle >= 112.5f && angle < 157.5f)
              direction = "NW"; // Up-Left
            else if (angle >= 157.5f && angle < 202.5f)
              direction = "W"; // Left
            else if (angle >= 202.5f && angle < 247.5f)
              direction = "SW"; // Down-Left
            else if (angle >= 247.5f && angle < 292.5f)
              direction = "S"; // Down
            else if (angle >= 292.5f && angle < 337.5f)
              direction = "SE"; // Down-Right
            else
              direction = "E"; // Right

            spdlog::info("[mouse] moved {}", direction);
            last_log_mouse_x = static_cast<float>(globalMouseX);
            last_log_mouse_y = static_cast<float>(globalMouseY);
          }

          if (fabs(globalScrollDx) > 0.01f || fabs(globalScrollDy) > 0.01f) {
            spdlog::info("[mouse] scroll ({:.1f}, {:.1f})", globalScrollDx,
                         globalScrollDy);
          }
        }

        // Input History capture (1.2.0) - independent of the
        // g_log_controller/keyboard/mouse debug-logging flags above
        // (those gate spdlog output; this gates a per-window feature),
        // hence its own per-window state arrays rather than reusing
        // w.last_button_values/last_joy_button_values, which only get
        // updated when g_log_controller happens to be on. See
        // input_history.cpp.
        captureInputHistory(w);

        // Fill network input snapshot
        if (w.network_enabled && w.network_mode == 0) {
          // Gamepad
          if (w.is_gamecontroller && w.sdl_controller) {
            for (int i = 0; i < 32; ++i)
              w.net_gamepad_buttons[i] = get_button_value_choice(w, i, false);
            for (int i = 0; i < 8; ++i)
              w.net_gamepad_axes[i] = get_axis_value_choice(w, i, false);
          }
          // Joystick
          if (w.sdl_joystick) {
            for (int i = 0; i < 128; ++i)
              w.net_joystick_buttons[i] =
                  SDL_GetJoystickButton(w.sdl_joystick, i);
            for (int i = 0; i < 128; ++i)
              w.net_joystick_axes[i] =
                  SDL_GetJoystickAxis(w.sdl_joystick, i) / 32767.0f;
          }
          // Keyboard/mouse: only what this window's model actually
          // binds is sent - never every key typed or every click, so
          // the network never carries input the overlay doesn't show.
          NetBoundInputs bound = collectNetBoundInputs(w);
          w.net_keyboard_keys.clear();
          for (SDL_Scancode sc : bound.keys) {
            if (GlobalKeyboard::isPressed(sc))
              w.net_keyboard_keys.insert(sc);
          }
          // Mouse - the global deltas were already taken (and zeroed)
          // by getMouseDelta()/getScrollDelta() at the top of this
          // function, so reuse those instead of reading the drained
          // accumulator again (which always returned 0). Accumulate
          // until the next send - see buildNetworkStateJson().
          // Only while a link is up, so motion made before the
          // receiver connects doesn't arrive as one big jump.
          bool link_up = w.network_protocol == 0 ? w.network_handshake_ack
                                                 : w.network_tcp_connected;
          if (link_up) {
            if (bound.mouse_motion) {
              w.net_mouse_dx += globalMouseDx;
              w.net_mouse_dy += globalMouseDy;
            }
            if (bound.mouse_scroll) {
              w.net_scroll_dx += globalScrollDx;
              w.net_scroll_dy += globalScrollDy;
            }
          } else {
            w.net_mouse_dx = w.net_mouse_dy = 0.0f;
            w.net_scroll_dx = w.net_scroll_dy = 0.0f;
          }
          for (int i = 0; i < 8; ++i)
            w.net_mouse_buttons[i] =
                bound.mouse_buttons[i] && GlobalKeyboard::isMouseButtonPressed(i);
        }

        applyMappingToMeshes(w, globalMouseDx, globalMouseDy, globalScrollDx,
                             globalScrollDy);

        // ---- Handle touchpoint idle timeout ----
        // Only check every 60 frames to reduce overhead
        w.touchpoint_check_frame_counter++;
        if (w.touchpoint_check_frame_counter % 60 ==
            0) { // Check every 60 frames (~1 second at 60fps)
          double current_time = glfwGetTime();
          for (int meshIdx = 0; meshIdx < (int)w.model.meshes.size();
               ++meshIdx) {
            Mesh &mesh = w.model.meshes[meshIdx];
            if (mesh.inputBinding.find("mouse:") != 0)
              continue;
            bool isTouchPoint = mesh.isTouchpoint;
            if (!isTouchPoint)
              continue;
            if (g_debug_mode_enabled) {
              int tpAncestor = getTouchpadAncestor(w.model, meshIdx);
              bool hasEntry = w.touchpoint_last_move_time.find(meshIdx) !=
                              w.touchpoint_last_move_time.end();
              spdlog::info("[touchpoint recenter] window='{}' mesh {} ('{}') "
                           "isTouchpoint=true "
                           "touchpadAncestor={} hasMoveTimeEntry={} "
                           "touch=({:.3f},{:.3f}) "
                           "touch_state={}",
                           w.window_title, meshIdx, mesh.name, tpAncestor,
                           hasEntry, mesh.touch_X, mesh.touch_Y,
                           (int)mesh.touch_state);
            }
            auto it = w.touchpoint_last_move_time.find(meshIdx);
            if (it == w.touchpoint_last_move_time.end())
              continue;
            if (g_debug_mode_enabled) {
              spdlog::info("[touchpoint recenter] mesh {} elapsed={:.2f}s "
                           "threshold={:.2f}s",
                           meshIdx, current_time - it->second,
                           (double)w.touchpoint_recenter_seconds);
            }
            // Reset to center after this many seconds of inactivity -
            // see touchpoint_recenter_seconds's doc comment. Gives it
            // a fresh glow pulse (like a real touch) rather than
            // leaving it invisible - the per-frame glow-decay system
            // elsewhere already fades a touchpoint to invisible within
            // a fraction of a second of the last real touch (glow
            // decays by ~87%/frame at 60fps), which is many seconds
            // before this timeout typically fires - so without this,
            // the position genuinely does reset (verified directly),
            // but nobody ever SEES it happen, since it's been
            // invisible for seconds already by the time it does.
            if (current_time - it->second >
                (double)w.touchpoint_recenter_seconds) {
              // "No touchpad to go back to" case: do nothing at all,
              // exactly as described - not just leaving position/
              // touch_state alone, but skipping the glow
              // pulse/visibility change too, since there's nothing
              // meaningful to show a recenter toward.
              int touchpadAncestor = getTouchpadAncestor(w.model, meshIdx);
              if (touchpadAncestor == -1) {
                bool anyTouchpadExists = false;
                for (auto &m2 : w.model.meshes)
                  if (m2.isTouchpad) {
                    anyTouchpadExists = true;
                    break;
                  }
                if (!anyTouchpadExists) {
                  if (g_debug_mode_enabled)
                    spdlog::info(
                        "[touchpoint recenter] mesh {} ('{}') has no touchpad "
                        "anywhere in this model - doing nothing",
                        meshIdx, mesh.name);
                  continue;
                }
              }
              if (g_debug_mode_enabled) {
                spdlog::info(
                    "[touchpoint recenter] FIRING for mesh {} ('{}') - "
                    "setting touch=(0.5,0.5) touch_state=1",
                    meshIdx, mesh.name);
              }
              // Reset to center - touch_state deliberately stays at 1
              // (not reset to 0) so the touchpad-offset transform in
              // model.cpp keeps actively computing a position from
              // touch_X/touch_Y (which the math below guarantees comes
              // out to exactly zero offset when they're 0.5 - centered
              // by construction, regardless of whatever this mesh's own
              // independent base position/pivot happens to be).
              // touch_state=0 skips that whole calculation entirely,
              // falling back to the mesh's own untouched base
              // transform - which is what a real touchpad's "finger
              // lifted" case intentionally does elsewhere, but there's
              // no guarantee that base position happens to coincide
              // with the touchpad's actual center, so it's the wrong
              // choice specifically for "snap to center".
              mesh.touch_X = 0.5f;
              mesh.touch_Y = 0.5f;
              mesh.touch_state = 1;
              mesh.glow_intensity = 1.0f;
              mesh.highlight_value = 1.0f;
              mesh.visible = true;
              // Also re-anchors parenting/position, same self-healing
              // every other touch event now gets (see
              // anchorTouchpointToTouchpad()'s doc comment) - belt and
              // suspenders alongside the touch_X/Y reset above, so a
              // stray non-zero mesh.position can't throw off "center"
              // even here.
              anchorTouchpointToTouchpad(w, meshIdx);
              // Push the deadline forward so this doesn't re-fire (and
              // re-pulse the glow) every single check from here on -
              // only once per genuine idle period, the same as it
              // only fires once per idle period conceptually meant to.
              it->second = current_time;
            }
          }
        }

        // Scroll-wheel highlight is now a clean instant on/off timer
        // (see scroll_highlight_until's doc comment and its own
        // handling above) - no per-frame decay to apply here anymore.

        // Propagate stick motion
        for (int stickPart : {5, 6}) {
          Mesh *stickMesh = nullptr;
          int stickIndex = -1;
          for (int i = 0; i < (int)w.model.meshes.size(); ++i) {
            if (w.model.meshes[i].assignedPart == stickPart) {
              stickMesh = &w.model.meshes[i];
              stickIndex = i;
              break;
            }
          }
          if (!stickMesh)
            continue;

          for (auto &child : w.model.meshes) {
            if (child.parentIndex == stickIndex && child.inputBinding.empty()) {
              child.stick_X = stickMesh->stick_X;
              child.stick_Y = stickMesh->stick_Y;
              if (child.assignedPart == 7 || child.assignedPart == 8) {
                float threshold = child.ring_highlight_deadzone * 0.01f;
                float dx = fabs(stickMesh->stick_X / 32767.0f);
                float dy = fabs(stickMesh->stick_Y / 32767.0f);
                child.highlight_value = (dx > threshold || dy > threshold)
                                            ? std::max(dx, dy) * 1.2f
                                            : 0.0f;
              }
            }
          }
        }
      }
    } // end if (!w.is_import_preview)

    // Window-relative mouse for orbit/pivot (now allowed for import preview
    // too)
    const int win_width = w.window_width, win_height = w.window_height;
    if (win_width == 0 || win_height == 0)
      continue;

    double mouse_x, mouse_y;
    glfwGetCursorPos(w.glfw_window, &mouse_x, &mouse_y);

    w.mouse_delta_x = (float)mouse_x - w.mouse_x;
    w.mouse_delta_y = (float)mouse_y - w.mouse_y;
    w.mouse_x = (float)mouse_x;
    w.mouse_y = (float)mouse_y;

    for (int b = 0; b <= GLFW_MOUSE_BUTTON_LAST; ++b)
      w.mouse_buttons_prev[b] = w.mouse_buttons[b];

    for (int b = 0; b <= GLFW_MOUSE_BUTTON_LAST; ++b)
      w.mouse_buttons[b] = (glfwGetMouseButton(w.glfw_window, b) == GLFW_PRESS);

    int left_button =
        w.mouse_buttons[GLFW_MOUSE_BUTTON_LEFT] ? GLFW_PRESS : GLFW_RELEASE;
    int middle_button =
        w.mouse_buttons[GLFW_MOUSE_BUTTON_MIDDLE] ? GLFW_PRESS : GLFW_RELEASE;

    // On-the-fly Click-Through/Drag-to-Move shortcuts - see
    // drag_to_move_shortcut's doc comment in controller_window.h for
    // the full picture. dragToMoveEffective is a local, not w.drag_to_
    // move itself, specifically so a Hold-kind shortcut's temporary
    // override (see updateShortcutToggle()) never corrupts the actual
    // stored setting - only a Discrete-kind shortcut's fresh press
    // does that, and it does so through the function itself, not by
    // this call site assigning the return value back.
    bool dragToMoveShortcutCurrentlyHeld = false;
    bool dragToMoveEffective = updateShortcutToggle(
        w.drag_to_move, w.drag_to_move_shortcut_was_active,
        w.drag_to_move_shortcut, w.glfw_window,
        &dragToMoveShortcutCurrentlyHeld);
    // Middle Mouse Button on a controller window opens a small context
    // menu instead of directly toggling anything (see
    // "middleClickMenuOpen" below) - it used to hardcode toggling
    // Click-Through here the same way Input History's own Middle
    // Mouse Button still does, but that collided with this window's
    // pre-existing Reset View behavior (also middle-click), firing
    // both at once. The menu lets a single middle-click reach either
    // action (plus Drag to Move) without the two ever fighting over
    // the same input again.
    bool clickThroughEffective = updateShortcutToggle(
        w.click_through, w.click_through_shortcut_was_active,
        w.click_through_shortcut, w.glfw_window);
    // While the Drag-to-Move shortcut is physically being held down
    // right now, Click-Through is also forced on for that same
    // duration, regardless of its own persistent setting or shortcut
    // state - reported by a user whose OS-wide "hold this key to drag
    // any window" gesture is bound to the SAME key as their Drag-to-
    // Move shortcut here (Left GUI/Meta, a common WM-level binding on
    // Linux). With Click-Through off, holding that shared key moved
    // nothing - not this app's own drag logic, and not the OS's own
    // gesture either - while Click-Through on plus the same shortcut
    // worked correctly (their own testing showed the app's own drag
    // logic keeps working via glfwGetMouseButton() regardless of
    // Click-Through state, so this costs nothing on that front while
    // unblocking the OS-level one).
    //
    // Deliberately gated on dragToMoveShortcutCurrentlyHeld, NOT
    // dragToMoveEffective - an earlier version of this fix used
    // dragToMoveEffective directly, which is also true whenever Drag
    // to Move is simply, persistently turned on via its own checkbox/
    // tray toggle with no shortcut held at all (updateShortcutToggle()
    // just returns persistentValue as-is when nothing's currently
    // pressed). That silently forced Click-Through on for anyone who
    // just wanted Drag to Move always enabled, with no way to tell
    // from the (still unchecked) Click-Through checkbox why their
    // window had suddenly gone click-through - a real bug, not the
    // intended "only while a shortcut is actively held" behavior.
    clickThroughEffective =
        clickThroughEffective || dragToMoveShortcutCurrentlyHeld;
    if (clickThroughEffective != w.click_through_last_applied) {
      setWindowClickThrough(w.glfw_window, clickThroughEffective);
      w.click_through_last_applied = clickThroughEffective;
    }

    bool pivotHit = false;
    glm::vec3 pivotPos(0.0f);
    if (selected_tab < tabs.size()) {
      unsigned activeID = tabs[selected_tab].ID;
      if (w.ID == activeID && selected_mesh >= 0 &&
          selected_mesh < (int)w.model.meshes.size()) {
        const Mesh &mesh = w.model.meshes[selected_mesh];
        if (mesh.elements > 0) {
          glm::mat4 pivotMat =
              getMeshFinalMatrix(w.model, selected_mesh, w.gyro_matrix);
          pivotPos = glm::vec3(pivotMat[3]);
          glm::vec4 clipPos =
              w.projection_matrix * w.view_matrix * glm::vec4(pivotPos, 1.0f);
          if (clipPos.w > 0.0f) {
            clipPos /= clipPos.w;
            float screenX = (clipPos.x * 0.5f + 0.5f) * win_width;
            float screenY = (1.0f - (clipPos.y * 0.5f + 0.5f)) * win_height;
            double dist = sqrt((mouse_x - screenX) * (mouse_x - screenX) +
                               (mouse_y - screenY) * (mouse_y - screenY));
            if (dist < 20.0)
              pivotHit = true;
          }
        }
      }
    }

    if (left_button == GLFW_PRESS && !dragToMoveEffective) {
      if (pivotHit && !w.pivot_dragging) {
        w.pivot_dragging = true;
        w.pivot_drag_start_screen_x = mouse_x;
        w.pivot_drag_start_screen_y = mouse_y;
        w.pivot_drag_mesh_index = selected_mesh;
        w.pivot_drag_start_world = pivotPos;
      }

      if (w.pivot_dragging) {
        if (w.pivot_drag_mesh_index >= 0 &&
            w.pivot_drag_mesh_index < (int)w.model.meshes.size()) {
          Mesh &mesh = w.model.meshes[w.pivot_drag_mesh_index];
          glm::vec3 camRight = glm::normalize(glm::vec3(
              w.view_matrix[0][0], w.view_matrix[1][0], w.view_matrix[2][0]));
          glm::vec3 camUp = glm::normalize(glm::vec3(
              w.view_matrix[0][1], w.view_matrix[1][1], w.view_matrix[2][1]));
          float distance = glm::length(w.camera_position - pivotPos);
          float scale = distance * 0.001f;
          double dx = mouse_x - w.pivot_drag_start_screen_x;
          double dy = mouse_y - w.pivot_drag_start_screen_y;
          glm::vec3 deltaWorld =
              (float)dx * scale * camRight - (float)dy * scale * camUp;
          mesh.pivot_offset[0] += deltaWorld.x;
          mesh.pivot_offset[1] += deltaWorld.y;
          mesh.pivot_offset[2] += deltaWorld.z;
          w.pivot_drag_start_screen_x = mouse_x;
          w.pivot_drag_start_screen_y = mouse_y;
        }
      } else {
        if (w.mouse_first_click) {
          w.prev_mouse_x = mouse_x;
          w.prev_mouse_y = mouse_y;
          w.mouse_first_click = false;
        }
        double delta_x = mouse_x - w.prev_mouse_x;
        double delta_y = mouse_y - w.prev_mouse_y;
        float sensitivity = 0.5f;
        if (glfwGetKey(w.glfw_window, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS ||
            glfwGetKey(w.glfw_window, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS) {
          w.camera_roll += delta_x * sensitivity;
        } else {
          w.camera_yaw -= delta_x * sensitivity;
          w.camera_pitch += delta_y * sensitivity;
        }
        w.prev_mouse_x = mouse_x;
        w.prev_mouse_y = mouse_y;
      }
    } else if (left_button == GLFW_PRESS && dragToMoveEffective &&
               !g_window_pos_unavailable) {
      // Actually move the window - previously this checkbox only
      // disabled the camera-rotate-on-drag behavior above and had no
      // window-moving logic of its own at all (it likely worked by
      // coincidence before, on a decorated window, by getting out of
      // the way of the native title-bar drag - which never reaches this
      // code anyway, since title bar clicks are non-client-area events).
      //
      // mouse_x/mouse_y are window-relative client coordinates, which
      // change meaning the instant the window itself moves - e.g. if
      // the cursor stays physically still on screen but the window
      // slides out from under it, mouse_x/mouse_y change even though
      // nothing the user did caused that. So the drag is tracked in
      // screen space instead: capture the cursor's screen position
      // (window position + client-relative mouse position) and the
      // window's position, both at the moment the drag starts, then
      // every frame afterward move the window by exactly how far the
      // screen-space cursor position has moved since - applying the
      // full accumulated delta to the start position each time, not
      // frame-to-frame deltas, so small rounding errors can't compound
      // over a long drag.
      int win_x = 0, win_y = 0;
      glfwGetWindowPos(w.glfw_window, &win_x, &win_y);
      double screen_x = win_x + mouse_x;
      double screen_y = win_y + mouse_y;

      if (!w.drag_moving) {
        w.drag_moving = true;
        w.drag_move_anchor_x = screen_x;
        w.drag_move_anchor_y = screen_y;
        w.drag_move_start_win_x = win_x;
        w.drag_move_start_win_y = win_y;
      } else {
        int new_x = w.drag_move_start_win_x +
                    (int)std::lround(screen_x - w.drag_move_anchor_x);
        int new_y = w.drag_move_start_win_y +
                    (int)std::lround(screen_y - w.drag_move_anchor_y);
        glfwSetWindowPos(w.glfw_window, new_x, new_y);
      }
      // Keep pivot/rotate state clean in case Drag to Move gets toggled
      // off mid-interaction.
      w.pivot_dragging = false;
      w.pivot_drag_mesh_index = -1;
      w.mouse_first_click = true;
    } else {
      w.pivot_dragging = false;
      w.pivot_drag_mesh_index = -1;
      w.mouse_first_click = true;
      w.drag_moving = false;
    }

    // Middle Mouse Button: continuous Blender-style pan, every frame
    // the button is held.
    if (middle_button == GLFW_PRESS) {
      float sensitivity = 0.005f;
      w.camera_offset_x -= w.mouse_delta_x * sensitivity;
      w.camera_offset_y += w.mouse_delta_y * sensitivity; // inverted Y
    }

    // Right Mouse Button: opens the context menu on release (a
    // completed click), not on press. Opening on press left the menu
    // open and interactive while the button was still physically
    // held down, and Windows' companion-window message-forwarding
    // layer (unlike a direct GLFW window on Linux/X11) made that
    // window genuinely ambiguous: a hover-then-release while still
    // holding could end up registering as a selection, and the menu
    // could appear to lag since it depended on continued forwarding
    // while held. Opening on release instead means the popup simply
    // doesn't exist yet until the button is already back up - there's
    // no window during which "still holding" can interact with it at
    // all, on either platform, regardless of how forwarding behaves.
    int right_button =
        w.mouse_buttons[GLFW_MOUSE_BUTTON_RIGHT] ? GLFW_PRESS : GLFW_RELEASE;
    if (right_button == GLFW_RELEASE && w.right_button_was_pressed) {
      w.middle_click_menu_open = true;
    }
    w.right_button_was_pressed = (right_button == GLFW_PRESS);

    // Check if window should close
    if (glfwWindowShouldClose(w.glfw_window)) {
      // Only the "quit the whole app" path (below) needs the unsaved-
      // changes check - an import preview window closing itself never
      // quits anything, so it's excluded here entirely. Checked and
      // handled before any teardown below: this window's own
      // controller_imgui_ctx would otherwise get destroyed even
      // though the window isn't actually closing, breaking its
      // rendering (including the confirmation popup itself, if this
      // were the window driving it) for as long as the user is still
      // deciding.
      if (!w.is_import_preview && anyUnsavedChanges()) {
        glfwSetWindowShouldClose(w.glfw_window, false);
        g_pending_quit_confirmation = true;
        continue;
      }
      // Tear down this window's own Middle Mouse Button menu context
      // before the GLFW window/GL context it lives in goes away - see
      // input_history.cpp's own teardown of input_history_imgui_ctx
      // for the same sequence and reasoning (ImGui_ImplOpenGL3/Glfw
      // shutdown, then DestroyContext, both before the window itself
      // is destroyed).
      {
        GLFWwindow *previousContext = glfwGetCurrentContext();
        ImGuiContext *previousImgui = ImGui::GetCurrentContext();
        makeContextCurrentSafe(w.glfw_window);
        ImGui::SetCurrentContext(w.controller_imgui_ctx);
        if (w.controller_imgui_backend_ready) {
          ImGui_ImplOpenGL3_Shutdown();
          ImGui_ImplGlfw_Shutdown();
        }
        ImGui::DestroyContext(w.controller_imgui_ctx);
        w.controller_imgui_ctx = nullptr;
        w.controller_imgui_backend_ready = false;
        if (previousImgui)
          ImGui::SetCurrentContext(previousImgui);
        if (previousContext)
          makeContextCurrentSafe(previousContext);
      }
      if (w.is_import_preview) {
        // For import preview windows, just close the window and remove its
        // tab
        unsigned id = w.ID;
        // Close the window and remove from windows vector
        destroyWindowSafe(w.glfw_window);
        // Remove from windows vector
        for (unsigned i = 0; i < windows.size(); ++i) {
          if (windows[i].ID == id) {
            windows.erase(windows.begin() + i);
            break;
          }
        }
        // Remove the tab
        removeTab(id);
        // Mark the preview as closed
        w.is_import_preview = false;
        w.import_preview.is_open = false;
        break;
      } else {
        // For normal controller windows, quit the entire program
        gQuit = true;
        break;
      }
    }
  } // end for windows
}

// ----------------------------------------------------------------------
//  GLOBAL FUNCTIONS
// ----------------------------------------------------------------------

void controller_sdl_events(SDL_Event *event) {
  if (event->type == SDL_EVENT_GAMEPAD_ADDED) {
    spdlog::info("Game controller added. Reopening...");
  }
  if (event->type == SDL_EVENT_GAMEPAD_REMOVED) {
    SDL_JoystickID id = event->gdevice.which;
    for (auto &w : windows) {
      if (w.sdl_controller) {
        SDL_Joystick *joy = SDL_GetGamepadJoystick(w.sdl_controller);
        if (joy && SDL_GetJoystickID(joy) == id) {
          SDL_CloseGamepad(w.sdl_controller);
          w.sdl_controller = nullptr;
          w.is_gamecontroller = false;
          // Also clear any sensor references
          w.gyro_sensor = nullptr;
          w.accel_sensor = nullptr;
          w.gyro_enabled = false;
          spdlog::info("Game controller removed and closed.");
          break;
        }
      } else if (w.sdl_joystick) {
        if (SDL_GetJoystickID(w.sdl_joystick) == id) {
          SDL_CloseJoystick(w.sdl_joystick);
          w.sdl_joystick = nullptr;
          w.gyro_sensor = nullptr;
          w.accel_sensor = nullptr;
          w.gyro_enabled = false;
          spdlog::info("Joystick removed and closed.");
          break;
        }
      }
    }
  }
  if (event->type == SDL_EVENT_JOYSTICK_ADDED) {
    spdlog::info("Joystick added.");
  }
  if (event->type == SDL_EVENT_JOYSTICK_REMOVED) {
    // Similar cleanup for raw joysticks (if your app uses them)
    SDL_JoystickID id = event->jdevice.which;
    for (auto &w : windows) {
      if (!w.is_gamecontroller && w.sdl_joystick) {
        if (SDL_GetJoystickID(w.sdl_joystick) == id) {
          SDL_CloseJoystick(w.sdl_joystick);
          w.sdl_joystick = nullptr;
          w.gyro_sensor = nullptr;
          w.accel_sensor = nullptr;
          w.gyro_enabled = false;
          spdlog::info("Raw joystick removed and closed.");
          break;
        }
      }
    }
  }
  if (event->type == SDL_EVENT_SENSOR_UPDATE) {
    // Keep as is – but avoid using sensors if the device is already closed
    for (auto &w : windows) {
      if (w.gyro_sensor &&
          event->sensor.which == SDL_GetSensorID(w.gyro_sensor)) {
        spdlog::debug("Gyro update: x={:.3f} y={:.3f} z={:.3f}",
                      event->sensor.data[0], event->sensor.data[1],
                      event->sensor.data[2]);
      }
      if (w.accel_sensor &&
          event->sensor.which == SDL_GetSensorID(w.accel_sensor)) {
        spdlog::debug("Accel update: x={:.3f} y={:.3f} z={:.3f}",
                      event->sensor.data[0], event->sensor.data[1],
                      event->sensor.data[2]);
      }
    }
  }
}

void controller_window_scroll_callback(GLFWwindow *window, double xoffset,
                                       double yoffset) {
  for (auto &w : windows) {
    if (w.glfw_window == window) {
      if (w.scroll_to_resize) {
        int ww = 0, hh = 0;
        glfwGetWindowSize(window, &ww, &hh);
        const GLFWvidmode *mode = get_vid_mode();
        if (yoffset > 0) {
          ww = (int)(ww * 1.05f);
          hh = (int)(hh * 1.05f);
          if (ww > mode->width)
            ww = mode->width;
          if (hh > mode->height)
            hh = mode->height;
        } else if (yoffset < 0) {
          ww = (int)(ww * 0.95f);
          hh = (int)(hh * 0.95f);
          if (ww < 10)
            ww = 10;
          if (hh < 10)
            hh = 10;
        }
        glfwSetWindowSize(window, ww, hh);
      } else {
        if (!w.freelook) {
          float zoom_speed = 0.2f;
          w.camera_distance -= yoffset * zoom_speed;
          if (w.camera_distance < 0.5f)
            w.camera_distance = 0.5f;
          if (w.camera_distance > 20.0f)
            w.camera_distance = 20.0f;
        }
      }
      break;
    }
  }
}

void createPivotCircle(controller_window &w) {
  if (w.pivot_vao)
    return;
  const int segments = w.pivot_segments;
  std::vector<float> verts;
  for (int i = 0; i <= segments; ++i) {
    float angle = 2.0f * 3.14159265f * (float)i / (float)segments;
    verts.push_back(0.1f * cosf(angle));
    verts.push_back(0.1f * sinf(angle));
    verts.push_back(0.0f);
  }
  glGenVertexArrays(1, &w.pivot_vao);
  glGenBuffers(1, &w.pivot_vbo);
  glBindVertexArray(w.pivot_vao);
  glBindBuffer(GL_ARRAY_BUFFER, w.pivot_vbo);
  glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(float), verts.data(),
               GL_STATIC_DRAW);
  glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, (void *)0);
  glEnableVertexAttribArray(0);
  glBindVertexArray(0);
}

void make_grid(controller_window &w) {
  std::vector<glm::vec3> vertices;
  std::vector<glm::uvec4> indices;
  int slices = 20;
  for (int j = 0; j <= slices; ++j) {
    for (int i = 0; i <= slices; ++i) {
      float x = (float)i / (float)slices;
      float y = 0;
      float z = (float)j / (float)slices;
      vertices.push_back(glm::vec3(x, y, z));
    }
  }
  for (int j = 0; j < slices; ++j) {
    for (int i = 0; i < slices; ++i) {
      int row1 = j * (slices + 1);
      int row2 = (j + 1) * (slices + 1);
      indices.push_back(
          glm::uvec4(row1 + i, row1 + i + 1, row1 + i + 1, row2 + i + 1));
      indices.push_back(glm::uvec4(row2 + i + 1, row2 + i, row2 + i, row1 + i));
    }
  }
  glGenVertexArrays(1, &w.grid_vao);
  glBindVertexArray(w.grid_vao);
  glGenBuffers(1, &w.grid_vbo);
  glBindBuffer(GL_ARRAY_BUFFER, w.grid_vbo);
  glBufferData(GL_ARRAY_BUFFER, vertices.size() * sizeof(glm::vec3),
               glm::value_ptr(vertices[0]), GL_STATIC_DRAW);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, nullptr);
  glGenBuffers(1, &w.grid_ibo);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, w.grid_ibo);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, indices.size() * sizeof(glm::uvec4),
               glm::value_ptr(indices[0]), GL_STATIC_DRAW);
  glBindVertexArray(0);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  w.grid_length = (GLuint)indices.size() * 4;
}

void lightingSpecification(controller_window &w) {
  glGenVertexArrays(1, &w.lighting_vao);
  glGenBuffers(1, &w.lighting_vertex_data);
  glGenBuffers(1, &w.lighting_normal_data);
  glGenBuffers(1, &w.lighting_texture_data);
  glBindVertexArray(w.lighting_vao);
  glBindBuffer(GL_ARRAY_BUFFER, w.lighting_vertex_data);
  glBufferData(GL_ARRAY_BUFFER, CUBE_VERTICES_SIZE * sizeof(GLfloat),
               cube_vertices, GL_STATIC_DRAW);
  glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, (void *)0);
  glEnableVertexAttribArray(0);
  glBindBuffer(GL_ARRAY_BUFFER, w.lighting_normal_data);
  glBufferData(GL_ARRAY_BUFFER, CUBE_NORMALS_SIZE * sizeof(GLfloat),
               cube_normals, GL_STATIC_DRAW);
  glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 0, (void *)0);
  glEnableVertexAttribArray(1);
  glBindBuffer(GL_ARRAY_BUFFER, w.lighting_texture_data);
  glBufferData(GL_ARRAY_BUFFER, CUBE_TEX_COORDS_SIZE * sizeof(GLfloat),
               cube_tex_coords, GL_STATIC_DRAW);
  glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 0, (void *)0);
  glEnableVertexAttribArray(2);
  glBindVertexArray(0);
}

void createShader(GLuint &shader_id, const char *vs_source,
                  const char *fs_source) {
  shader_id = CreateShaderProgram(vs_source, fs_source);
}

void update_camera(controller_window &w, GLuint &shader, int window_width,
                   int window_height) {
  glUseProgram(shader);
  if (w.freelook) {
    w.freelook_direction.x =
        cos(glm::radians(w.freelook_pitch)) * sin(glm::radians(w.freelook_yaw));
    w.freelook_direction.y = sin(glm::radians(w.freelook_pitch));
    w.freelook_direction.z =
        cos(glm::radians(w.freelook_pitch)) * cos(glm::radians(w.freelook_yaw));
    glm::vec3 front = w.freelook_position + w.freelook_direction;
    w.view_matrix =
        glm::lookAt(w.freelook_position, front, glm::vec3(0.0f, 1.0f, 0.0f));
  } else {
    // Orbit camera
    w.camera_position.x = cos(glm::radians(w.camera_pitch)) *
                          sin(glm::radians(w.camera_yaw)) * w.camera_distance;
    w.camera_position.y = sin(glm::radians(w.camera_pitch)) * w.camera_distance;
    w.camera_position.z = cos(glm::radians(w.camera_pitch)) *
                          cos(glm::radians(w.camera_yaw)) * w.camera_distance;

    glm::vec3 front =
        glm::normalize(glm::vec3(0.0, 0.0, 0.0) - w.camera_position);
    glm::vec3 right =
        glm::normalize(glm::cross(front, glm::vec3(0.0f, 1.0f, 0.0f)));
    glm::vec3 up = glm::cross(right, front);
    glm::mat4 roll_mat = glm::mat4(1.0f);
    roll_mat = glm::rotate(roll_mat, glm::radians(w.camera_roll), front);
    up = glm::vec3(roll_mat * glm::vec4(up, 1.0));

    // Apply pan offset (translate camera position and target)
    glm::vec3 offset = right * w.camera_offset_x + up * w.camera_offset_y;
    glm::vec3 eye = w.camera_position + offset;
    glm::vec3 target = glm::vec3(0.0f, 0.0f, 0.0f) + offset;

    w.view_matrix = glm::lookAt(eye, target, up);
  }
  shaderUniformMat4(shader, "view", w.view_matrix);
  // Guard against a 0 framebuffer dimension (can happen briefly during
  // an iconify/restore transition) producing Inf/NaN in the aspect
  // ratio below - degenerate frames should just render as a 1:1
  // fallback for that one frame, not propagate NaN into the shader.
  int safe_width = window_width > 0 ? window_width : 1;
  int safe_height = window_height > 0 ? window_height : 1;
  w.projection_matrix = glm::perspective(
      glm::radians(45.0f), (float)safe_width / safe_height, 0.1f, 200.0f);
  shaderUniformMat4(shader, "projection", w.projection_matrix);
  glUseProgram(0);
}

bool isControllerWindowMinimized(const controller_window &w) {
  bool minimized = w.glfw_iconified;
#if defined(_WIN32)
  minimized = minimized || w.transparent_overlay.minimized;
#endif
  return minimized;
}

void drawControllerWindows() {
  for (controller_window &w : windows) {
    if (glfwWindowShouldClose(w.glfw_window))
      continue;
#if defined(_WIN32)
    if (w.companion_first_frame_pending) {
      w.companion_first_frame_pending = false;
      continue;
    }
#endif
    if (!isControllerWindowMinimized(w)) {
      makeContextCurrentSafe(w.glfw_window);
      // vsync (glfwSwapInterval) is never used for controller windows -
      // always 0, set once when the window's context is created (see
      // createControllerWindow()); it's per-context state, so there's no
      // need to re-apply it every frame. Three separate incremental attempts at
      // narrowing the trigger condition (click-through only, then also
      // transparent overlay, then considering window-focus state) each turned
      // out to be too narrow: on NVIDIA specifically, glfwSwapBuffers can stall
      // waiting for a vsync signal the driver is deprioritizing for this window
      // while a fullscreen/borderless game has GPU priority - and since gamepad
      // polling and rendering share a single thread (see Input()/Draw() in
      // main.cpp), that freezes input reads too. AMD doesn't exhibit this.
      // Rather than keep chasing which exact combination of settings triggers
      // it, vsync is simply never used here; frame pacing instead comes from
      // the sleep-based cap in MainLoop() (main.cpp), which never blocks on
      // anything GPU/driver-related.
      w.deltaTime = glfwGetTime() - w.lastTime;
      w.lastTime = glfwGetTime();

      // Network sending (if sender)
      if (w.network_enabled && w.network_mode == 0 && w.network_send_rate > 0) {
        double now = glfwGetTime();
        double interval = 1.0 / w.network_send_rate;
        if (now - w.network_last_send_time >= interval) {
          w.network_last_send_time = now;
          sendNetworkState(w);
        }
      } else if (w.network_enabled && w.network_mode == 0 &&
                 w.network_send_rate == 0) {
        // max speed – send every frame
        sendNetworkState(w);
      }

      int width = 0, height = 0;
      // glViewport needs actual framebuffer PIXELS, not window size in
      // points. On a Retina/HiDPI display (2x content scale) those differ
      // by 2x per axis, so using glfwGetWindowSize here was only covering
      // 1 / (scale^2) of the real drawable area - e.g. 1/4 of the screen
      // on a standard 2x Retina Mac.
      width = w.framebuffer_width;
      height = w.framebuffer_height;
      glViewport(0, 0, width, height);

      // X11 only: draw into the offscreen multisampled target, resolved
      // into the window's own framebuffer before presenting (below).
      const bool use_msaa_target = w.msaa_offscreen && width > 0 &&
                                   height > 0 &&
                                   ensureMsaaTarget(w, width, height);
      glBindFramebuffer(GL_FRAMEBUFFER, use_msaa_target ? w.msaa_fbo : 0);

      update_camera(w, w.shader, width, height);
      update_camera(w, w.light_source_shader, width, height);
      update_camera(w, w.grid_shader, width, height);

      glEnable(GL_DEPTH_TEST);
      glEnable(GL_BLEND);
      // Color blends the usual straight-alpha way, but the window's own
      // alpha uses ONE / ONE_MINUS_SRC_ALPHA ("over"): with plain
      // glBlendFunc the framebuffer alpha came out as a*a, so a
      // half-transparent pixel (an Alpha Mask shadow's soft edge, a
      // 50%-alpha part) over the transparent background was only 25%
      // opaque on screen. With this the framebuffer holds proper
      // premultiplied color + alpha, which is what compositors (and
      // blitOverlayFrame() on Windows) expect.
      glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE,
                          GL_ONE_MINUS_SRC_ALPHA);

      if (w.wireframe)
        glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
      else
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

      glClearColor(w.bg_color[0] * w.bg_color[3], w.bg_color[1] * w.bg_color[3],
                   w.bg_color[2] * w.bg_color[3], w.bg_color[3]);
      glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

      if (w.grid) {
        glBindVertexArray(w.grid_vao);
        glUseProgram(w.grid_shader);
        glEnableVertexAttribArray(0);
        glm::mat4 grid_model = glm::mat4(1.0f);
        // Smaller grid, placed slightly below the model
        grid_model = glm::translate(grid_model, glm::vec3(-5.0f, -0.5f, -5.0f));
        grid_model = glm::scale(grid_model, glm::vec3(10.0f, 0.0f, 10.0f));
        shaderUniformMat4(w.grid_shader, "model", grid_model);
        shaderUniformVec3(w.grid_shader, "gridColor",
                          glm::vec3(0.8f, 0.8f, 0.8f));

        // *** THIS IS THE MISSING LINE THAT MAKES IT VISIBLE ***
        shaderUniformFloat(w.grid_shader, "alpha", 1.0f);

        glDrawElements(GL_LINES, w.grid_length, GL_UNSIGNED_INT, NULL);
      }

      glBindVertexArray(w.lighting_vao);
      glUseProgram(w.light_source_shader);
      for (point_light p : w.point_lights) {
        if (!p.hide) {
          shaderUniformVec3(w.light_source_shader, "lightColor",
                            glm::vec3(p.color[0], p.color[1], p.color[2]));
          glm::mat4 light_source_model = glm::mat4(1.0f);
          light_source_model = glm::translate(light_source_model, p.position);
          light_source_model = glm::scale(light_source_model, glm::vec3(0.2f));
          shaderUniformMat4(w.light_source_shader, "model", light_source_model);
          glDrawArrays(GL_TRIANGLES, 0, 36);
        }
      }
      for (spot_light s : w.spot_lights) {
        if (!s.hide) {
          shaderUniformVec3(w.light_source_shader, "lightColor",
                            glm::vec3(s.color[0], s.color[1], s.color[2]));
          glm::mat4 light_source_model = glm::mat4(1.0f);
          light_source_model = glm::translate(light_source_model, s.position);
          light_source_model =
              glm::rotate(light_source_model, glm::radians(s.pitch),
                          glm::vec3(1.0f, 0.0f, 0.0f));
          light_source_model =
              glm::rotate(light_source_model, glm::radians(s.yaw),
                          glm::vec3(0.0f, 1.0f, 0.0f));
          light_source_model =
              glm::scale(light_source_model, glm::vec3(0.1f, 0.1f, 0.3f));
          shaderUniformMat4(w.light_source_shader, "model", light_source_model);
          glDrawArrays(GL_TRIANGLES, 0, 36);
        }
      }

      // ---- Draw model ----
      glUseProgram(w.shader);

      if (w.freelook)
        shaderUniformVec3(w.shader, "viewPos", w.freelook_position);
      else
        shaderUniformVec3(w.shader, "viewPos", w.camera_position);

      shaderUniformFloat(w.shader, "time", glfwGetTime());

      shaderUniformInt(w.shader, "direct_lights", w.direct_lights.size());
      for (unsigned i = 0; i < w.direct_lights.size(); ++i) {
        std::string name = "dirLights[";
        name.append(std::to_string(i));
        name.append("]");
        shaderUniformVec3(w.shader,
                          std::string(name).append(".direction").c_str(),
                          w.direct_lights[i].direction);
        shaderUniformVec3(
            w.shader, std::string(name).append(".ambient").c_str(),
            glm::vec3(w.direct_lights[i].color[0] * w.direct_lights[i].ambient,
                      w.direct_lights[i].color[1] * w.direct_lights[i].ambient,
                      w.direct_lights[i].color[2] *
                          w.direct_lights[i].ambient));
        shaderUniformVec3(
            w.shader, std::string(name).append(".diffuse").c_str(),
            glm::vec3(w.direct_lights[i].color[0] * w.direct_lights[i].diffuse,
                      w.direct_lights[i].color[1] * w.direct_lights[i].diffuse,
                      w.direct_lights[i].color[2] *
                          w.direct_lights[i].diffuse));
        shaderUniformVec3(
            w.shader, std::string(name).append(".specular").c_str(),
            glm::vec3(w.direct_lights[i].color[0] * w.direct_lights[i].specular,
                      w.direct_lights[i].color[1] * w.direct_lights[i].specular,
                      w.direct_lights[i].color[2] *
                          w.direct_lights[i].specular));
      }

      shaderUniformInt(w.shader, "point_lights", w.point_lights.size());
      for (unsigned i = 0; i < w.point_lights.size(); ++i) {
        std::string name = "pointLights[";
        name.append(std::to_string(i));
        name.append("]");
        shaderUniformFloat(
            w.shader, std::string(name).append(".constant").c_str(),
            w.point_lights[i].constant - w.point_lights[i].intensity);
        shaderUniformFloat(w.shader,
                           std::string(name).append(".linear").c_str(),
                           w.point_lights[i].linear);
        shaderUniformFloat(w.shader,
                           std::string(name).append(".quadratic").c_str(),
                           w.point_lights[i].quadratic);
        shaderUniformVec3(w.shader,
                          std::string(name).append(".position").c_str(),
                          w.point_lights[i].position);
        shaderUniformVec3(w.shader,
                          std::string(name).append(".ambient").c_str(),
                          w.point_lights[i].ambient);
        shaderUniformVec3(w.shader,
                          std::string(name).append(".diffuse").c_str(),
                          w.point_lights[i].diffuse);
        shaderUniformVec3(w.shader,
                          std::string(name).append(".specular").c_str(),
                          w.point_lights[i].specular);
      }

      shaderUniformInt(w.shader, "spot_lights", w.spot_lights.size());
      for (unsigned i = 0; i < w.spot_lights.size(); ++i) {
        std::string name = "spotLights[";
        name.append(std::to_string(i));
        name.append("]");
        shaderUniformVec3(w.shader,
                          std::string(name).append(".position").c_str(),
                          w.spot_lights[i].position);
        shaderUniformVec3(w.shader,
                          std::string(name).append(".direction").c_str(),
                          w.spot_lights[i].direction);
        shaderUniformFloat(w.shader,
                           std::string(name).append(".cutoff").c_str(),
                           glm::cos(glm::radians(w.spot_lights[i].cutoff)));
        shaderUniformFloat(
            w.shader, std::string(name).append(".outer_cutoff").c_str(),
            glm::cos(glm::radians(w.spot_lights[i].cutoff +
                                  (w.spot_lights[i].outer_cutoff * 0.2f))));
        shaderUniformFloat(
            w.shader, std::string(name).append(".constant").c_str(),
            w.spot_lights[i].constant - w.spot_lights[i].intensity);
        shaderUniformFloat(w.shader,
                           std::string(name).append(".linear").c_str(),
                           w.spot_lights[i].linear);
        shaderUniformFloat(w.shader,
                           std::string(name).append(".quadratic").c_str(),
                           w.spot_lights[i].quadratic);
        shaderUniformVec3(w.shader,
                          std::string(name).append(".ambient").c_str(),
                          w.spot_lights[i].ambient);
        shaderUniformVec3(w.shader,
                          std::string(name).append(".diffuse").c_str(),
                          w.spot_lights[i].diffuse);
        shaderUniformVec3(w.shader,
                          std::string(name).append(".specular").c_str(),
                          w.spot_lights[i].specular);
      }

      int highlight =
          w.is_import_preview ? w.import_preview.selected_mesh_index : -1;
      if (w.is_import_preview) {
        if (highlight != w.last_highlight_index) {
          spdlog::debug("Preview highlight index: {}", highlight);
          w.last_highlight_index = highlight;
        }
      }
      w.model.motion_matrix = w.gyro_matrix;

      for (int meshIdx = 0; meshIdx < (int)w.model.meshes.size(); ++meshIdx) {
        Mesh &mesh = w.model.meshes[meshIdx];
        if (mesh.isTouchpoint) {
          // Decay the glow intensity – it will fade out naturally when no new
          // input arrives
          mesh.glow_intensity *= (1.0f - w.deltaTime * 8.0f);
          if (mesh.glow_intensity < 0.001f)
            mesh.glow_intensity = 0.0f;

          // Apply the glow intensity to the material
          if (mesh.glow_intensity > 0.001f) {
            mesh.material.color[0] = 1.0f;
            mesh.material.color[1] = 1.0f;
            mesh.material.color[2] = 1.0f;
            mesh.material.alpha = mesh.glow_intensity;
            mesh.visible = true;
          } else {
            mesh.visible = false;
          }
        }

        // ---- Smooth travel animation (optional, 1.1.1) ----
        // travel_value/travel_signed are set instantly from input
        // earlier this frame (see the input-handling code further up)
        // and stay that way - anything that wants the true current
        // input state (network sync included) still reads those
        // directly. What actually gets rendered is
        // travel_value_display/travel_signed_display, updated here:
        // eased toward the raw target when smooth travel is enabled for
        // this mesh, or just snapped straight to it otherwise (so
        // behavior is completely unchanged for every mesh that doesn't
        // use this feature).
        //
        // The easing itself is frame-rate-independent exponential
        // smoothing rather than a fixed-duration start/end tween: on
        // rapid repeated input (button mashing, a stick being wiggled)
        // there's no "previous tween" to cancel or restart, it just
        // keeps easing toward whatever the current target is, every
        // frame. smooth_travel_duration is calibrated so the display
        // value is ~99% of the way to the target after that many
        // seconds of a held, unchanging input.
        //
        // !isAnalogTravelMesh(mesh): a runtime safety net alongside the
        // settings UI hiding this control for stick/trigger meshes (see
        // isAnalogTravelMesh() in model.h/.cpp) - those meshes' travel
        // tracks the physical input's live position every frame, so
        // easing it would make the rendered part visibly lag behind
        // the real stick/trigger instead of just looking like a nice
        // animation. This catches smooth_travel_enabled ending up set
        // on one of them anyway (an older save, an unusual custom
        // model) without needing every call site to remember to check.
        if (mesh.smooth_travel_enabled && !isAnalogTravelMesh(mesh) &&
            mesh.smooth_travel_duration > 0.0001f) {
          float rate =
              1.0f - powf(0.01f, w.deltaTime / mesh.smooth_travel_duration);
          rate = glm::clamp(rate, 0.0f, 1.0f);
          mesh.travel_value_display +=
              (mesh.travel_value - mesh.travel_value_display) * rate;
          mesh.travel_signed_display +=
              (mesh.travel_signed - mesh.travel_signed_display) * rate;
          // Snap the last little bit rather than asymptotically crawling
          // toward it forever - avoids a mesh sitting at, say, 0.0004
          // past "resting" indefinitely, which fabs(...) > 0.001f checks
          // elsewhere would otherwise treat as still slightly pressed.
          if (fabs(mesh.travel_value - mesh.travel_value_display) < 0.0005f)
            mesh.travel_value_display = mesh.travel_value;
          if (fabs(mesh.travel_signed - mesh.travel_signed_display) < 0.0005f)
            mesh.travel_signed_display = mesh.travel_signed;
        } else {
          mesh.travel_value_display = mesh.travel_value;
          mesh.travel_signed_display = mesh.travel_signed;
        }

        // Same easing, applied independently to each extra binding
        // (see Mesh::extraBindings' own doc comment, model.h, and
        // MeshBinding's own travel_value_display field comment for
        // why each needs its own, separate copy of this) - a hat
        // moving from one direction to an adjacent one eases the
        // newly-active binding in while the one going inactive eases
        // back out, rather than every binding on the mesh snapping
        // together.
        for (MeshBinding &b : mesh.extraBindings) {
          if (b.smooth_travel_enabled && !isAnalogTravelMesh(mesh) &&
              b.smooth_travel_duration > 0.0001f) {
            float rate = 1.0f - powf(0.01f,
                                     w.deltaTime / b.smooth_travel_duration);
            rate = glm::clamp(rate, 0.0f, 1.0f);
            b.travel_value_display +=
                (b.travel_value - b.travel_value_display) * rate;
            b.travel_signed_display +=
                (b.travel_signed - b.travel_signed_display) * rate;
            if (fabs(b.travel_value - b.travel_value_display) < 0.0005f)
              b.travel_value_display = b.travel_value;
            if (fabs(b.travel_signed - b.travel_signed_display) < 0.0005f)
              b.travel_signed_display = b.travel_signed;
          } else {
            b.travel_value_display = b.travel_value;
            b.travel_signed_display = b.travel_signed;
          }
        }
      }

      // Pass global highlight color (will be overridden per mesh if custom)
      glm::vec4 globalHighlight =
          glm::vec4(w.highlight_color[0], w.highlight_color[1],
                    w.highlight_color[2], w.highlight_color[3]);
      glm::vec3 camPos = w.freelook ? w.freelook_position : w.camera_position;
      drawModel(w.model, w.shader, highlight, globalHighlight, w.view_matrix,
                w.projection_matrix, camPos, w.global_shader_name,
                w.highlight_blend_mode);
      renderGlow(w.glow_renderer, w.glow, w.model, globalHighlight,
                 w.view_matrix, w.projection_matrix, width, height);

      // ---- Draw Pivot Circle, Axis, and Text Overlay (always on top) ----
      // Disable depth test so they appear on top
      glDisable(GL_DEPTH_TEST);

      if (selected_tab < tabs.size()) {
        unsigned activeID = tabs[selected_tab].ID;
        if (w.ID == activeID && selected_mesh >= 0 &&
            selected_mesh < (int)w.model.meshes.size()) {
          const Mesh &mesh = w.model.meshes[selected_mesh];
          if (mesh.elements > 0) {
            glm::mat4 pivotMat =
                getMeshFinalMatrix(w.model, selected_mesh, w.gyro_matrix);
            glm::vec3 pivotPos = glm::vec3(pivotMat[3]);

            // ---- Pivot Circle ----
            createPivotCircle(w);
            glUseProgram(w.grid_shader);
            shaderUniformMat4(
                w.grid_shader, "model",
                glm::translate(glm::mat4(1.0f), pivotPos) *
                    glm::scale(glm::mat4(1.0f), glm::vec3(0.1f, 0.1f, 0.1f)));
            shaderUniformVec3(w.grid_shader, "gridColor",
                              glm::vec3(1.0f, 0.6f, 0.0f));
            glBindVertexArray(w.pivot_vao);
            glDrawArrays(GL_LINE_LOOP, 0, w.pivot_segments + 1);
            glBindVertexArray(0);
            glUseProgram(0);

            // ---- Axis Indicator ----
            createAxisIndicator(w);
            glUseProgram(w.shader);
            glUseProgram(w.light_source_shader);
            glm::mat4 axisModel = glm::translate(glm::mat4(1.0f), pivotPos);
            shaderUniformMat4(w.light_source_shader, "model", axisModel);
            shaderUniformMat4(w.light_source_shader, "view", w.view_matrix);
            shaderUniformMat4(w.light_source_shader, "projection",
                              w.projection_matrix);
            glBindVertexArray(w.axis_vao);
            // X axis (red)
            shaderUniformVec3(w.light_source_shader, "lightColor",
                              glm::vec3(1.0f, 0.0f, 0.0f));
            glDrawArrays(GL_LINES, 0, 2);
            // Y axis (green)
            shaderUniformVec3(w.light_source_shader, "lightColor",
                              glm::vec3(0.0f, 1.0f, 0.0f));
            glDrawArrays(GL_LINES, 2, 2);
            // Z axis (blue)
            shaderUniformVec3(w.light_source_shader, "lightColor",
                              glm::vec3(0.0f, 0.0f, 1.0f));
            glDrawArrays(GL_LINES, 4, 2);
            glBindVertexArray(0);
            glUseProgram(0);
          }
        }
      }

      // ---- Show Touch Area (only for the selected mesh) ----
      if (w.show_touch_area) {
        unsigned activeID = tabs[selected_tab].ID;
        if (w.ID == activeID && selected_mesh >= 0 &&
            selected_mesh < (int)w.model.meshes.size()) {
          const Mesh &touchpad = w.model.meshes[selected_mesh];
          if (touchpad.isTouchpad && touchpad.elements > 0) {
            createTouchAreaRect(w);
            glUseProgram(w.grid_shader);
            shaderUniformFloat(w.grid_shader, "alpha", 0.5f);

            float tw = touchpad.touch_width;
            float th = touchpad.touch_height;
            if (tw < 0.01f)
              tw = 1.0f;
            if (th < 0.01f)
              th = 1.0f;

            // Build local transform first, then apply touchpad world matrix
            glm::mat4 localTransform = glm::mat4(1.0f);
            localTransform = glm::translate(
                localTransform,
                glm::vec3(touchpad.touch_offset[0], touchpad.touch_offset[1],
                          touchpad.touch_offset[2]));
            localTransform = glm::rotate(
                localTransform, glm::radians(touchpad.touch_rotation[1]),
                glm::vec3(0, 1, 0));
            localTransform = glm::rotate(
                localTransform, glm::radians(touchpad.touch_rotation[0]),
                glm::vec3(1, 0, 0));
            localTransform = glm::rotate(
                localTransform, glm::radians(touchpad.touch_rotation[2]),
                glm::vec3(0, 0, 1));
            localTransform =
                glm::scale(localTransform, glm::vec3(tw, 0.02f, th));

            glm::mat4 touchpadWorld =
                getModelMatrixWithoutGyro(w.model, selected_mesh);
            glm::mat4 rectModel = touchpadWorld * localTransform;

            shaderUniformMat4(w.grid_shader, "model", rectModel);
            shaderUniformVec3(w.grid_shader, "gridColor",
                              glm::vec3(1.0f, 0.0f, 1.0f));

            glBindVertexArray(w.touch_area_vao);
            glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
            glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
            shaderUniformFloat(w.grid_shader, "alpha", 1.0f);
            glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
            glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
            glBindVertexArray(0);
            shaderUniformFloat(w.grid_shader, "alpha", 0.5f);

            glUseProgram(0);
          }
        }
      }

      glUseProgram(0);

      // ---- Middle Mouse Button context menu ----
      // Rendered in this window's own second ImGui context (see
      // controller_imgui_ctx's doc comment, controller_window.h) on
      // top of the 3D scene just drawn above, before the Windows
      // companion copy/swap below - so it's included in what actually
      // ends up visible either way.
      // Only runs while the menu has just been requested or is still
      // open: an idle ImGui frame here costs a full UI frame plus the
      // backend's window/cursor queries, every frame, for nothing
      // visible.
      if (w.controller_imgui_ctx && w.controller_imgui_backend_ready &&
          (w.middle_click_menu_open || w.middle_click_menu_visible)) {
        ImGuiContext *previousImgui = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(w.controller_imgui_ctx);
        // Starting up again after being idle: drop the input queued up
        // meanwhile (including the click that opened the menu), so none
        // of it lands on the freshly opened menu.
        if (!w.middle_click_menu_visible) {
          ImGui::GetIO().ClearEventsQueue();
          // ...but keep the current mouse position, which is where the
          // menu opens.
          double mx = 0.0, my = 0.0;
          glfwGetCursorPos(w.glfw_window, &mx, &my);
          ImGui::GetIO().AddMousePosEvent((float)mx, (float)my);
        }
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

#if defined(_WIN32)
        // ImGui_ImplGlfw_NewFrame() above just set io.MousePos by
        // polling glfwGetCursorPos() on this window - which, on
        // Win32, calls the real GetCursorPos() and maps it through
        // ScreenToClient() against THIS window's own screen rect.
        // That's correct for a window the user can actually see and
        // click on directly, but this one is deliberately hidden
        // (glfwHideWindow, see createCompanionWindow's own doc
        // comment) - its own screen rect has no reason to track the
        // visible companion window's rect with pixel-perfect,
        // zero-latency precision every single frame, and any drift
        // between them - even briefly, e.g. mid-drag or right after a
        // resize - was exactly what produced hover never registering
        // and the popup opening at a position that didn't match
        // where the user actually right-clicked. Recomputed directly
        // against the companion window - the one the cursor is
        // actually over - instead of trusting the hidden window's
        // own idea of where it is on screen.
        if (w.transparent_overlay.hwnd) {
          POINT pt;
          if (GetCursorPos(&pt)) {
            ScreenToClient((HWND)w.transparent_overlay.hwnd, &pt);
            // Plain io.MousePos assignment rather than the newer
            // AddMousePosEvent() input-queue API - universally
            // compatible across ImGui versions, and this is the one
            // spot in the whole codebase setting mouse position this
            // way at all, so there's no existing precedent here to
            // confirm which API generation this project's ImGui
            // actually is.
            ImGui::GetIO().MousePos = ImVec2((float)pt.x, (float)pt.y);
          }
        }
#endif

        if (w.middle_click_menu_open) {
          ImGui::OpenPopup("MiddleClickMenu");
          // ImGui's own popup-open state (driven by the OpenPopup
          // call above) takes over from here - this flag only needed
          // to survive long enough to trigger that once.
          w.middle_click_menu_open = false;
        }
        w.middle_click_menu_visible = ImGui::BeginPopup("MiddleClickMenu");
        if (w.middle_click_menu_visible) {
          if (ImGui::Selectable("Reset View")) {
            w.camera_yaw = 0.0f;
            w.camera_pitch = 89.999f;
            w.camera_distance = 3.5f;
            w.camera_roll = 0.0f;
            w.camera_offset_x = 0.0f;
            w.camera_offset_y = 0.0f;
          }
          ImGui::Separator();
          // Toggles, not one-way enables - the same menu item flips
          // the current state either way, matching what the checkbox
          // in Settings does.
          if (ImGui::Selectable(w.click_through ? "Disable Click-Through"
                                                : "Enable Click-Through")) {
            w.click_through = !w.click_through;
            // Apply immediately (the same call the checkbox handler
            // in Settings makes) rather than waiting for the next
            // frame's effective-value diff in controller_window_input -
            // otherwise there's a one-frame window where the stored
            // bool and the OS-level click-through state disagree.
            setWindowClickThrough(w.glfw_window, w.click_through);
            w.click_through_last_applied = w.click_through;
          }
          if (ImGui::Selectable(w.drag_to_move ? "Disable Drag to Move"
                                               : "Enable Drag to Move")) {
            w.drag_to_move = !w.drag_to_move;
          }
          ImGui::EndPopup();
        }
        ImGui::Render();
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        if (previousImgui)
          ImGui::SetCurrentContext(previousImgui);
      }

      if (use_msaa_target) {
        // Resolve the multisampled frame into the window's own
        // framebuffer (alpha included, so transparency is kept).
        glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, w.msaa_fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glBlitFramebuffer(0, 0, width, height, 0, 0, width, height,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
      }

#if defined(_WIN32)
      if (w.transparent_overlay.hwnd) {
        // The companion window is what's actually visible - copy this
        // frame into it instead of presenting to the (hidden) GLFW
        // window. See CompanionWindow's doc comment for why this
        // exists. glReadPixels (inside updateCompanionWindow) must
        // run before the swap: it reads the back buffer that was just
        // rendered into, and swapping first would leave it reading
        // stale/undefined content instead.
        updateCompanionWindow(w.transparent_overlay, w.always_on_top,
                              w.overlay_update_interval);
      }
#endif
      glfwSwapBuffers(w.glfw_window);
    }
  }
}

// ----------------------------------------------------------------------
//  RESOURCE CLEANUP
// ----------------------------------------------------------------------
// Releases every GPU resource and controller/sensor handle owned by a
// controller window before it's torn down.
//
// Previously, closing a window via the UI (close_window() ->
// removeControllerWindow()) only called glfwDestroyWindow() - it left the
// SDL_GameController/SDL_Joystick handle open, any active gyro/accel
// sensors open, and every shader program, VAO/VBO/EBO, and texture
// belonging to that window's grid/lighting/touch-area/pivot/axis geometry
// AND every mesh in its model leaked (both on the GPU and on SDL's side).
// Only a full app exit (SDL_Quit()) ever implicitly cleaned any of that
// up. Opening and closing windows repeatedly within one session leaked a
// little more each time. Called from both removeControllerWindow()
// (user-initiated close) and destroyWindows() (app exit).
static void releaseControllerWindowResources(controller_window &w) {
  shutdownNetwork(w);
  // Closes the log file and destroys the Input History window's own
  // GLFW window/ImGui context (if any) - independent of this window's
  // own glfw_window/context below, so this must not be skipped by the
  // `if (!w.glfw_window) return;` guard further down.
  cleanupInputHistory(w);
#if defined(_WIN32)
  // Must happen before the GLFW window is destroyed below -
  // destroyCompanionWindow() calls glfwShowWindow() on it.
  destroyCompanionWindow(w.transparent_overlay);
#endif
  if (w.sdl_controller) {
    SDL_CloseGamepad(w.sdl_controller);
    w.sdl_controller = nullptr;
  } else if (w.sdl_joystick) {
    SDL_CloseJoystick(w.sdl_joystick);
    w.sdl_joystick = nullptr;
  }
  w.gyro_sensor = nullptr;
  w.accel_sensor = nullptr;
  w.gyro_enabled = false;

  if (!w.glfw_window)
    return;

  // GL objects belong to this window's own context. Deleting from the
  // wrong current context is a silent no-op, so make this window's
  // context current first - the same pattern used when it's created and
  // drawn (see createControllerWindow() / drawControllerWindows()).
  //
  // previousContext is saved and restored at the end of this function -
  // same reasoning, same pattern as destroyInputHistoryWindow()'s own
  // previousContext/previousImgui (input_history.cpp) and the ImGui-
  // context save/restore just below this comment, which already does
  // exactly this for the nested ImGui shutdown but stopped short of
  // doing it for the GLFW/GL context switch here too. Without it, a
  // controller window closed mid-frame from the Settings window's own
  // tab bar (removeControllerWindow(), called while drawSettingsWindow()
  // is still actively rendering with its own context current) leaves
  // the GLFW-current context pointing at this now-destroyed window for
  // the rest of that frame - every subsequent GL/ImGui-backend call
  // Settings itself makes that same frame, including its own
  // ImGui_ImplOpenGL3_RenderDrawData() at the end, then operates on a
  // dangling context. That's undefined behavior with no guaranteed
  // symptom - Linux's Mesa-based GLX/EGL tolerated it silently in
  // testing, but a hard crash on close, specifically on Windows, is
  // exactly the kind of platform-dependent result operating on a
  // destroyed context can produce there instead.
  GLFWwindow *previousContext = glfwGetCurrentContext();
  makeContextCurrentSafe(w.glfw_window);

  // Tear down this window's own Middle Mouse Button menu context too -
  // this function runs on app shutdown (via destroyWindows()) as well
  // as an individual window's own close, so it must not be skipped
  // just because the per-frame close-button path above already
  // handles the common case. Safe to call twice if this window was
  // already torn down there (ImGui::DestroyContext/Shutdown-ing an
  // already-null/already-shut-down context is a no-op).
  if (w.controller_imgui_ctx) {
    ImGuiContext *previousImgui = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(w.controller_imgui_ctx);
    if (w.controller_imgui_backend_ready) {
      ImGui_ImplOpenGL3_Shutdown();
      ImGui_ImplGlfw_Shutdown();
    }
    ImGui::DestroyContext(w.controller_imgui_ctx);
    w.controller_imgui_ctx = nullptr;
    w.controller_imgui_backend_ready = false;
    if (previousImgui)
      ImGui::SetCurrentContext(previousImgui);
  }

  destroyMsaaTarget(w);

  GLuint programs[] = {w.grid_shader, w.shader, w.light_source_shader,
                       w.touch_shader};
  for (GLuint p : programs)
    if (p)
      glDeleteProgram(p);
  destroyGlowRenderer(w.glow_renderer);

  auto delBuf = [](GLuint &id) {
    if (id) {
      glDeleteBuffers(1, &id);
      id = 0;
    }
  };
  auto delVao = [](GLuint &id) {
    if (id) {
      glDeleteVertexArrays(1, &id);
      id = 0;
    }
  };

  delBuf(w.grid_vbo);
  delBuf(w.grid_ibo);
  delVao(w.grid_vao);

  delBuf(w.lighting_vertex_data);
  delBuf(w.lighting_normal_data);
  delBuf(w.lighting_texture_data);
  delVao(w.lighting_vao);

  delBuf(w.touch_area_vbo);
  delBuf(w.touch_area_ebo);
  delBuf(w.touch_area_wire_ebo);
  delVao(w.touch_area_vao);

  delBuf(w.pivot_vbo);
  delVao(w.pivot_vao);

  delBuf(w.axis_vbo);
  delVao(w.axis_vao);

  for (Mesh &mesh : w.model.meshes) {
    for (Texture &tex : mesh.textures)
      deleteTexture(tex.id); // glDeleteTextures no-ops safely on id==0
    delBuf(mesh.vbo);
    delBuf(mesh.ebo);
    delVao(mesh.vao);
  }
  // Global textures (Model::globalTextures) are their own separate GL
  // handles, not shared with any mesh's own textures - missing this
  // loop leaked every one of them on window close/app exit, silently,
  // since a leaked GPU texture handle produces no visible symptom
  // until it accumulates across many sessions.
  for (Texture &tex : w.model.globalTextures)
    deleteTexture(tex.id);

  // Restore whatever context was actually current before this
  // function switched away - see previousContext's own doc comment
  // above for why this matters. previousContext can be null (no
  // context was current at all, e.g. very early in startup before
  // any window exists yet) - makeContextCurrentSafe(nullptr) is valid
  // and explicitly clears the current context, which is the correct
  // thing to restore to in that case.
  makeContextCurrentSafe(previousContext);
}

void destroyWindows() {
  for (controller_window &w : windows) {
    releaseControllerWindowResources(w);
    destroyWindowSafe(w.glfw_window);
  }
}

unsigned getFrameCapHz() {
  unsigned lowest = 0;
  for (const controller_window &w : windows) {
    unsigned cap = w.frame_cap > 0 ? w.frame_cap : 60;
    if (lowest == 0 || cap < lowest)
      lowest = cap;
  }
  return lowest > 0 ? lowest : 60;
}

void minimizeControllerWindow(controller_window &w) {
#if defined(_WIN32)
  // Deliberately does NOT call glfwIconifyWindow() when a companion
  // window is active - see CompanionWindow::minimized's
  // declaration in controller_window.h for why that combination
  // corrupts GLFW's own iconified tracking. The real GLFW window is
  // already hidden (see createCompanionWindow()) and has no taskbar
  // presence to iconify anyway; all "minimize" actually needs to do is
  // hide the companion (the only visible window) and let
  // updateCompanionWindow() skip its work while overlay_minimized is
  // set, which it already checks instead of GLFW_ICONIFIED.
  if (w.transparent_overlay.hwnd) {
    w.transparent_overlay.minimized = true;
    ShowWindow((HWND)w.transparent_overlay.hwnd, SW_HIDE);
    return;
  }
#endif
  glfwIconifyWindow(w.glfw_window);
}

void maximizeControllerWindow(controller_window &w) {
  glfwMaximizeWindow(w.glfw_window);
#if defined(_WIN32)
  if (w.transparent_overlay.hwnd)
    glfwHideWindow(w.glfw_window);
#endif
}

void restoreControllerWindow(controller_window &w) {
#if defined(_WIN32)
  // Reversing our own minimized state never touches the real GLFW
  // window's visibility at all (it was never shown), so there's no
  // decoration flash here the way there briefly is coming back from a
  // real glfwMaximizeWindow()/glfwRestoreWindow() cycle below.
  if (w.transparent_overlay.hwnd && w.transparent_overlay.minimized) {
    w.transparent_overlay.minimized = false;
    ShowWindow((HWND)w.transparent_overlay.hwnd, SW_SHOWNOACTIVATE);
    return;
  }
#endif
  glfwRestoreWindow(w.glfw_window);
#if defined(_WIN32)
  if (w.transparent_overlay.hwnd)
    glfwHideWindow(w.glfw_window);
#endif
}

void removeControllerWindow(unsigned ID) {
  for (unsigned i = 0; i < windows.size(); ++i) {
    if (windows[i].ID == ID) {
      releaseControllerWindowResources(windows[i]);
      destroyWindowSafe(windows[i].glfw_window);
      windows.erase(windows.begin() + i);
      break;
    }
  }
}

controller_window *getControllerWindow(unsigned ID) {
  for (unsigned i = 0; i < windows.size(); ++i) {
    if (windows[i].ID == ID) {
      return &windows[i];
    }
  }
  return nullptr;
}

controller_window *getLastWindow() { return &windows.back(); }