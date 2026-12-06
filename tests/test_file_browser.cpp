// Drives the real file dialog (third_party/imgui/imfilebrowser.h) with
// Dear ImGui and no window: types or pastes into its address bar and
// presses Enter, the same input a person gives, then checks where the
// dialog went and what it picked. Uses real folders and files in a
// temp folder, including spaces and non-ASCII names, so the same test
// checks Windows paths when built there.

#include "doctest.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imfilebrowser.h"

#include <cstdio>
#include <fstream>
#include <random>

namespace fs = std::filesystem;

namespace {

struct Harness {
  Harness() {
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1000, 700);
    io.DeltaTime = 1.0f / 60.0f;
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    // No renderer: say we handle textures ourselves and ignore them.
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  }
  ~Harness() { ImGui::DestroyContext(); }

  void frame(ImGui::FileBrowser &fb) {
    ImGui::NewFrame();
    ImGui::Begin("host");
    fb.Display();
    ImGui::End();
    ImGui::Render();
  }
  void frames(ImGui::FileBrowser &fb, int n) {
    for (int i = 0; i < n; ++i)
      frame(fb);
  }

  // Focus the address bar of the open dialog.
  void focusAddressBar(ImGui::FileBrowser &fb) {
    ImGuiContext &g = *ImGui::GetCurrentContext();
    REQUIRE(!g.OpenPopupStack.empty());
    ImGuiWindow *popup = g.OpenPopupStack.back().Window;
    REQUIRE(popup != nullptr);
    ImGuiID id = popup->GetID("##address_bar");
    ImGui::ActivateItemByID(id);
    frames(fb, 2);
    REQUIRE(g.ActiveId == id);
  }

  void key(ImGui::FileBrowser &fb, ImGuiKey k, bool ctrl = false) {
    ImGuiIO &io = ImGui::GetIO();
    if (ctrl)
      io.AddKeyEvent(ImGuiMod_Ctrl, true);
    io.AddKeyEvent(k, true);
    frame(fb);
    io.AddKeyEvent(k, false);
    if (ctrl)
      io.AddKeyEvent(ImGuiMod_Ctrl, false);
    frame(fb);
  }

  void typeAndEnter(ImGui::FileBrowser &fb, const std::string &utf8) {
    focusAddressBar(fb);
    key(fb, ImGuiKey_A, true); // select all, typing replaces it
    ImGui::GetIO().AddInputCharactersUTF8(utf8.c_str());
    frame(fb);
    key(fb, ImGuiKey_Enter);
    frames(fb, 2);
  }

  void pasteAndEnter(ImGui::FileBrowser &fb, const std::string &utf8) {
    ImGui::SetClipboardText(utf8.c_str());
    focusAddressBar(fb);
    key(fb, ImGuiKey_A, true);
    key(fb, ImGuiKey_V, true);
    key(fb, ImGuiKey_Enter);
    frames(fb, 2);
  }
};

// Percent-encode a path as a file:// URI, like a file manager does.
std::string fileUri(const fs::path &p) {
  std::string g = path_input::toUtf8(p);
  for (char &c : g)
    if (c == '\\')
      c = '/';
  std::string out = "file://";
  if (!g.empty() && g[0] != '/')
    out += '/'; // file:///C:/...
  static const char *hex = "0123456789ABCDEF";
  for (unsigned char c : g) {
    if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' ||
        c == '~' || c == ':') {
      out += static_cast<char>(c);
    } else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

struct TempTree {
  fs::path root, models, file, png;
  TempTree() {
    std::random_device rd;
    root = fs::temp_directory_path() /
           ("3dco-fb-test-" + std::to_string(rd()));
    // "My Models café" in UTF-8
    models = root / path_input::fromUtf8("My Models caf\xC3\xA9");
    fs::create_directories(models);
    file = models / "pad.obj";
    png = models / "icon.png";
    std::ofstream(file) << "v 0 0 0\n";
    std::ofstream(png) << "x";
  }
  ~TempTree() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};

void setupDialog(ImGui::FileBrowser &fb, const fs::path &start) {
  fb.SetTitle("Import 3D Model");
  fb.SetTypeFilters({".obj", ".fbx", ".gltf", ".glb"});
  fb.SetPwd(start);
  fb.Open();
}

} // namespace

TEST_CASE("address bar: typed folder, typed file, paste, errors") {
  TempTree t;
  Harness h;
  ImGui::FileBrowser fb;
  setupDialog(fb, t.root);
  h.frames(fb, 2);
  REQUIRE(fb.IsOpened());

  SUBCASE("typed folder opens it") {
    h.typeAndEnter(fb, path_input::toUtf8(t.models));
    CHECK(fs::equivalent(fb.GetPwd(), t.models));
    CHECK(fb.IsOpened());
    CHECK_FALSE(fb.HasSelected());
  }

  SUBCASE("typed folder with trailing separator and quotes") {
    h.typeAndEnter(fb, "\"" + path_input::toUtf8(t.models) + "/\"");
    CHECK(fs::equivalent(fb.GetPwd(), t.models));
  }

  SUBCASE("typed relative folder") {
    h.typeAndEnter(fb, path_input::toUtf8(t.models.filename()));
    CHECK(fs::equivalent(fb.GetPwd(), t.models));
    h.typeAndEnter(fb, "..");
    CHECK(fs::equivalent(fb.GetPwd(), t.root));
  }

  SUBCASE("typed file is picked and the dialog closes") {
    h.typeAndEnter(fb, path_input::toUtf8(t.file));
    CHECK(fb.HasSelected());
    CHECK(fs::equivalent(fb.GetSelected(), t.file));
    CHECK_FALSE(fb.IsOpened());
  }

  SUBCASE("pasted quoted path with a newline (Windows Copy as path)") {
    h.pasteAndEnter(fb, "\"" + path_input::toUtf8(t.file) + "\"\r\n");
    CHECK(fb.HasSelected());
    CHECK(fs::equivalent(fb.GetSelected(), t.file));
  }

  SUBCASE("pasted file:// URI (file managers)") {
    h.pasteAndEnter(fb, fileUri(t.file));
    CHECK(fb.HasSelected());
    CHECK(fs::equivalent(fb.GetSelected(), t.file));
  }

  SUBCASE("missing path keeps the folder and picks nothing") {
    h.typeAndEnter(fb, path_input::toUtf8(t.root / "nope" / "x.obj"));
    CHECK(fs::equivalent(fb.GetPwd(), t.root));
    CHECK_FALSE(fb.HasSelected());
    CHECK(fb.IsOpened());
  }

  SUBCASE("wrong file type opens its folder but picks nothing") {
    h.typeAndEnter(fb, path_input::toUtf8(t.png));
    CHECK(fs::equivalent(fb.GetPwd(), t.models));
    CHECK_FALSE(fb.HasSelected());
    CHECK(fb.IsOpened());
  }

#ifdef _WIN32
  SUBCASE("Windows: forward slashes and lower-case drive letter") {
    std::string s = path_input::toUtf8(t.file);
    for (char &c : s)
      if (c == '\\')
        c = '/';
    s[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[0])));
    h.typeAndEnter(fb, s);
    CHECK(fb.HasSelected());
    CHECK(fs::equivalent(fb.GetSelected(), t.file));
  }
#endif
}
