// Tests for mesh_import_utils.h and the template helpers in
// model_persistence.cpp, written for the Discord report about a
// DualSense re-made with one shared UV map:
//  - replacing parts one by one left some parts missing,
//  - importing it as a new model left the sticks not tilting.
// The checks below pin the pieces of the fix that don't need a GL
// context: which file a part is saved to, which mesh in a multi-object
// file replaces a part, the 20 degree stick default, and copying a
// bundled model's setup onto same-named imported parts.

#include "doctest.h"
#include "mesh_import_utils.h"
#include "model_persistence.h"

#include <nlohmann/json.hpp>
#include <string>
#include <vector>

using nlohmann::json;
using namespace mesh_import;

TEST_CASE("normalizeName ignores case, separators and .obj") {
  CHECK(normalizeName("Left_Ring.obj") == "leftring");
  CHECK(normalizeName("left ring") == "leftring");
  CHECK(normalizeName("LEFT-RING") == "leftring");
  CHECK(normalizeName("touch_point1") == "touchpoint1");
  CHECK(normalizeName("") == "");
}

TEST_CASE("partFileName keeps the file info.json already names") {
  // The DualSense touchpad is row 24. The old code wrote row 24 to the
  // fixed list's "misc.obj", so the change was lost on restart.
  CHECK(partFileName("touchpad.obj", "touchpad", 24) == "touchpad.obj");
  // Keyboard rows past 35 used to read past the end of that list.
  CHECK(partFileName("6_buttton.obj", "6 button", 70) == "6_buttton.obj");
  CHECK(partFileName("", "left cap", 3) == "left_cap.obj");
  CHECK(partFileName("", "", 7) == "mesh_7.obj");
}

TEST_CASE("pickMeshForPart") {
  SUBCASE("a single mesh is always used") {
    CHECK(pickMeshForPart({"whatever"}, "left_ring.obj", "left ring") == 0);
  }
  SUBCASE("several meshes: the one named like the part") {
    std::vector<std::string> names = {"top_shell", "left_ring", "left_stick"};
    CHECK(pickMeshForPart(names, "left_ring.obj", "left ring") == 1);
    CHECK(pickMeshForPart(names, "", "Left Stick") == 2);
  }
  SUBCASE("several meshes and no match: refuse instead of guessing") {
    CHECK(pickMeshForPart({"stick", "ring.001"}, "left_ring.obj", "left ring") ==
          -1);
  }
  SUBCASE("empty file") {
    CHECK(pickMeshForPart({}, "a.obj", "a") == -1);
  }
}

TEST_CASE("makeUniqueNames numbers repeats and keeps the first") {
  auto out = makeUniqueNames({"cap", "cap", "ring", "cap", ""});
  CHECK(out == std::vector<std::string>{"cap", "cap 2", "ring", "cap 3",
                                        "Unnamed"});
}

TEST_CASE("stick bindings get a tilt angle when left at zero") {
  CHECK(isStickBinding("gamepad:leftstick"));
  CHECK(isStickBinding("joystick:rightstick"));
  CHECK_FALSE(isStickBinding("gamepad:b0"));
  CHECK_FALSE(isStickBinding("leftstick"));
  CHECK(stickMaxForBinding("gamepad:leftstick", 0.0f) ==
        doctest::Approx(kDefaultStickMaxRadians));
  // An angle the user already set is kept.
  CHECK(stickMaxForBinding("gamepad:leftstick", 0.5f) == doctest::Approx(0.5f));
  // Other bindings are left alone.
  CHECK(stickMaxForBinding("gamepad:b0", 0.0f) == doctest::Approx(0.0f));
}

namespace {
// A trimmed copy of the bundled DualSense's ring/stick/cap trio:
// the ring carries the stick input and sits at the stick's spot, the
// stick and cap are its children.
json dualsenseTemplate() {
  return json::parse(R"({
    "parts": [
      {"filename": "top_shell.obj", "name": "top shell", "assigned_part": 0,
       "position": [0,0,0], "parent": -1, "input_binding": "",
       "stick_max": 0.0, "use_custom_textures": true, "textures": []},
      {"filename": "left_stick.obj", "name": "left stick", "assigned_part": 5,
       "position": [0,0,0], "parent": 2, "input_binding": "",
       "stick_max": 0.349066, "use_custom_textures": true, "textures": []},
      {"filename": "left_ring.obj", "name": "left ring", "assigned_part": 7,
       "position": [-0.32,0.2,-0.02], "parent": -1,
       "input_binding": "gamepad:leftstick", "stick_max": 0.349066,
       "use_custom_textures": true, "textures": []}
    ]})");
}
} // namespace

TEST_CASE("matchTemplateParts pairs imported meshes with template parts") {
  json t = dualsenseTemplate();
  std::vector<std::pair<std::string, std::string>> mine = {
      {"left_ring.obj", "left_ring"},
      {"Extra_Thing.obj", "Extra Thing"},
      {"left_stick.obj", "left_stick"}};
  auto m = matchTemplateParts(mine, t);
  CHECK(m == std::vector<int>{2, -1, 1});
}

TEST_CASE("applyTemplateParts copies setup and re-points parents") {
  // What Save writes for an imported file whose objects are named like
  // the bundled DualSense, in a different order: every part at the
  // origin, no input, no angle.
  json target = json::parse(R"({
    "parts": [
      {"filename": "left_ring.obj", "name": "left_ring", "assigned_part": -1,
       "position": [0,0,0], "parent": -1, "input_binding": "",
       "stick_max": 0.0, "use_custom_textures": false, "textures": []},
      {"filename": "left_stick.obj", "name": "left_stick", "assigned_part": -1,
       "position": [0,0,0], "parent": -1, "input_binding": "",
       "stick_max": 0.0, "use_custom_textures": false, "textures": []},
      {"filename": "logo.obj", "name": "logo", "assigned_part": -1,
       "position": [1,2,3], "parent": -1, "input_binding": "",
       "stick_max": 0.0, "use_custom_textures": false, "textures": []}
    ]})");
  int n = applyTemplateParts(target, dualsenseTemplate());
  CHECK(n == 2);
  const json &ring = target["parts"][0];
  const json &stick = target["parts"][1];
  const json &logo = target["parts"][2];
  // The ring now sits at the stick's spot, carries the stick input and
  // tilts 20 degrees: this is what made the sticks move again.
  CHECK(ring["position"][0].get<float>() == doctest::Approx(-0.32f));
  CHECK(ring["input_binding"] == "gamepad:leftstick");
  CHECK(ring["stick_max"].get<float>() == doctest::Approx(0.349066f));
  // The stick's template parent was template part 2 (the ring), which
  // is part 0 here.
  CHECK(stick["parent"] == 0);
  // Own file and texture setting kept, so a model-wide texture reaches it.
  CHECK(ring["filename"] == "left_ring.obj");
  CHECK(ring["use_custom_textures"] == false);
  // Unmatched parts are untouched.
  CHECK(logo["position"][2].get<float>() == doctest::Approx(3.0f));
}

TEST_CASE("applyTemplateParts keeps the keys it is told to keep") {
  json target = json::parse(R"({
    "parts": [
      {"filename": "left_ring.obj", "name": "my ring", "assigned_part": 8,
       "position": [0,0,0], "parent": -1, "input_binding": "gamepad:rightstick",
       "stick_max": 0.1, "textures": []}
    ]})");
  applyTemplateParts(target, dualsenseTemplate(),
                     {"assigned_part", "input_binding", "stick_max", "name"});
  const json &p = target["parts"][0];
  CHECK(p["input_binding"] == "gamepad:rightstick");
  CHECK(p["assigned_part"] == 8);
  CHECK(p["name"] == "my ring");
  CHECK(p["stick_max"].get<float>() == doctest::Approx(0.1f));
  CHECK(p["position"][1].get<float>() == doctest::Approx(0.2f));
}
