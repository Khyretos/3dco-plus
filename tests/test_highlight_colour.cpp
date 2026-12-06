// Tests for GitHub #11 (Forgejo #2): highlight colour alpha and the
// per-mesh custom highlight override.
//  - readHighlightColor(): RGB and RGBA arrays both load, alpha kept.
//  - applyMeshHighlightOverride()/saveMeshHighlightOverride(): an old
//    settings.json "use_custom_highlight": false (written for every
//    mesh) no longer switches off an override set in info.json, and the
//    alpha now survives a save/load round trip.
//  - isUnmodifiedOldBuiltinShader(): untouched old copies of built-in
//    shaders get updated, user-edited ones do not.

#include "doctest.h"
#include "model_persistence.h"
#include "shader_upgrade.h"

using json = nlohmann::json;

TEST_CASE("readHighlightColor: RGBA keeps alpha, RGB means alpha 1") {
  float c[4] = {9, 9, 9, 9};
  CHECK(readHighlightColor(json::parse(R"({"k":[1,0,0,0.5]})"), "k", c));
  CHECK(c[0] == 1.0f);
  CHECK(c[3] == 0.5f);
  CHECK(readHighlightColor(json::parse(R"({"k":[0,1,0]})"), "k", c));
  CHECK(c[1] == 1.0f);
  CHECK(c[3] == 1.0f);
}

TEST_CASE("readHighlightColor: missing or bad arrays leave dest alone") {
  float c[4] = {0.1f, 0.2f, 0.3f, 0.4f};
  CHECK_FALSE(readHighlightColor(json::parse(R"({})"), "k", c));
  CHECK_FALSE(readHighlightColor(json::parse(R"({"k":[1,0]})"), "k", c));
  CHECK_FALSE(readHighlightColor(json::parse(R"({"k":[1,0,0,1,1]})"), "k", c));
  CHECK_FALSE(readHighlightColor(json::parse(R"({"k":[1,"x",0]})"), "k", c));
  CHECK(c[0] == 0.1f);
  CHECK(c[3] == 0.4f);
}

TEST_CASE("old settings.json false entry does not undo info.json override "
          "- the reported bug") {
  Mesh mesh;
  mesh.name = "thumbstick_left";
  // As read from info.json:
  mesh.use_custom_highlight = true;
  mesh.custom_highlight_color[3] = 0.5f;
  // As every older version wrote it for every mesh:
  applyMeshHighlightOverride(mesh, json::parse(
      R"({"use_custom_highlight":false,"custom_highlight_color":[1,0,0],
          "custom_highlight_blend_mode":0})"));
  CHECK(mesh.use_custom_highlight);
  CHECK(mesh.custom_highlight_color[3] == 0.5f);
  CHECK_FALSE(mesh.custom_highlight_window_set);
}

TEST_CASE("old settings.json true entry still applies (RGB, alpha 1)") {
  Mesh mesh;
  applyMeshHighlightOverride(mesh, json::parse(
      R"({"use_custom_highlight":true,"custom_highlight_color":[0,0,1],
          "custom_highlight_blend_mode":1})"));
  CHECK(mesh.use_custom_highlight);
  CHECK(mesh.custom_highlight_color[2] == 1.0f);
  CHECK(mesh.custom_highlight_color[3] == 1.0f);
  CHECK(mesh.custom_highlight_blend_mode == 1);
  CHECK(mesh.custom_highlight_window_set);
}

TEST_CASE("window override round-trips with alpha, including switching off") {
  Mesh a;
  a.name = "cap";
  a.custom_highlight_window_set = true;
  a.use_custom_highlight = true;
  a.custom_highlight_color[0] = 0.25f;
  a.custom_highlight_color[3] = 0.5f;
  a.custom_highlight_blend_mode = 1;
  Mesh b;
  b.name = "cap";
  applyMeshHighlightOverride(b, saveMeshHighlightOverride(a));
  CHECK(b.use_custom_highlight);
  CHECK(b.custom_highlight_color[0] == 0.25f);
  CHECK(b.custom_highlight_color[3] == 0.5f);
  CHECK(b.custom_highlight_blend_mode == 1);

  // The user unticked it in the window: that must stick, even over
  // an info.json that has it on.
  a.use_custom_highlight = false;
  Mesh c;
  c.name = "cap";
  c.use_custom_highlight = true;
  applyMeshHighlightOverride(c, saveMeshHighlightOverride(a));
  CHECK_FALSE(c.use_custom_highlight);
}

TEST_CASE("meshes the window never touched save as empty and change nothing") {
  Mesh a;
  json e = saveMeshHighlightOverride(a);
  CHECK(e.is_object());
  CHECK(e.empty());
  Mesh b;
  b.use_custom_highlight = true;
  applyMeshHighlightOverride(b, e);
  CHECK(b.use_custom_highlight);
}

TEST_CASE("entry for a different mesh name is ignored") {
  Mesh a;
  a.name = "x";
  a.custom_highlight_window_set = true;
  a.use_custom_highlight = true;
  Mesh b;
  b.name = "y";
  applyMeshHighlightOverride(b, saveMeshHighlightOverride(a));
  CHECK_FALSE(b.use_custom_highlight);
}

TEST_CASE("old untouched built-in shader copies are updated, edited ones not") {
  const std::string cur =
      "void main(){\n  c = mix(c, highlight_color.rgb, highlight_value * "
      "highlight_color.a);\n}\n";
  const std::string old =
      "void main(){\n  c = mix(c, highlight_color.rgb, highlight_value);\n}\n";
  CHECK(isUnmodifiedOldBuiltinShader(old, cur));
  std::string oldCrlf = "void main(){\r\n  c = mix(c, highlight_color.rgb, "
                        "highlight_value);\r\n}\r\n";
  CHECK(isUnmodifiedOldBuiltinShader(oldCrlf, cur));
  CHECK_FALSE(isUnmodifiedOldBuiltinShader(cur, cur));
  CHECK_FALSE(isUnmodifiedOldBuiltinShader(old + "// my edit\n", cur));
  // A shader with no highlight line has no older version to match.
  CHECK_FALSE(isUnmodifiedOldBuiltinShader("a", "b"));
}
