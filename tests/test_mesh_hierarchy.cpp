// Regression tests for the parent-chain helpers in mesh_hierarchy.cpp
// (Forgejo #4). Links the real functions, not copies.
//
// The crash: a mouse model with mousepad, shell, shadow and left_click
// all parented to Touch_Point. Setting Touch_Point's parent to mousepad
// was allowed (wouldCreateCycle() walked up from the child, which never
// meets the new parent), the parents formed a loop, and the matrix code
// recursed until the stack overflowed.

#include "doctest.h"
#include "model.h"

namespace {
// Mesh names and parents from the reporter's video.
Model mouseModel() {
  Model m;
  const char *names[] = {"Touch_Point", "button_3",  "button_4", "button_6",
                         "dpi_+",       "dpi_-",     "left_click",
                         "mousepad",    "right_click", "shadow",
                         "shell",       "wheel_inner", "wheel_outer"};
  for (const char *n : names) {
    Mesh mesh;
    mesh.name = n;
    mesh.parentIndex = -1;
    m.meshes.push_back(std::move(mesh));
  }
  for (int child : {6, 7, 9, 10}) // left_click, mousepad, shadow, shell
    m.meshes[child].parentIndex = 0; // Touch_Point
  return m;
}
} // namespace

TEST_CASE("wouldCreateCycle: parenting Touch_Point to its own child is "
          "refused (the reported crash)") {
  Model m = mouseModel();
  CHECK(wouldCreateCycle(m, 0, 7)); // Touch_Point -> mousepad
  CHECK(wouldCreateCycle(m, 0, 9)); // Touch_Point -> shadow
}

TEST_CASE("wouldCreateCycle: deeper loops are refused too") {
  Model m = mouseModel();
  m.meshes[1].parentIndex = 7; // button_3 under mousepad (under Touch_Point)
  CHECK(wouldCreateCycle(m, 0, 1));
  CHECK(wouldCreateCycle(m, 7, 1));
}

TEST_CASE("wouldCreateCycle: normal parenting is allowed") {
  Model m = mouseModel();
  CHECK_FALSE(wouldCreateCycle(m, 1, 7));  // button_3 -> mousepad
  CHECK_FALSE(wouldCreateCycle(m, 7, 10)); // mousepad -> shell (siblings)
  CHECK_FALSE(wouldCreateCycle(m, 6, 0));  // re-pick its current parent
  CHECK_FALSE(wouldCreateCycle(m, 0, -1)); // None
}

TEST_CASE("wouldCreateCycle: self and bad indices are refused, and an "
          "existing loop doesn't hang it") {
  Model m = mouseModel();
  CHECK(wouldCreateCycle(m, 3, 3));
  CHECK(wouldCreateCycle(m, 3, 99));
  m.meshes[11].parentIndex = 12; // wheel_inner <-> wheel_outer loop
  m.meshes[12].parentIndex = 11;
  CHECK(wouldCreateCycle(m, 2, 11)); // returns instead of looping forever
}

TEST_CASE("sanitizeParentIndices: breaks a loop and keeps good parents") {
  Model m = mouseModel();
  m.meshes[0].parentIndex = 7; // the loop the old check let through
  auto cleared = sanitizeParentIndices(m);
  REQUIRE(cleared.size() == 1);
  CHECK(cleared[0] == "Touch_Point");
  CHECK(m.meshes[0].parentIndex == -1);
  CHECK(m.meshes[7].parentIndex == 0);
  CHECK(m.meshes[10].parentIndex == 0);
  for (int i = 0; i < (int)m.meshes.size(); ++i)
    CHECK_FALSE(wouldCreateCycle(m, i, m.meshes[i].parentIndex));
}

TEST_CASE("sanitizeParentIndices: clears out-of-range and self parents") {
  Model m = mouseModel();
  m.meshes[2].parentIndex = 42;
  m.meshes[3].parentIndex = 3;
  auto cleared = sanitizeParentIndices(m);
  CHECK(cleared.size() == 2);
  CHECK(m.meshes[2].parentIndex == -1);
  CHECK(m.meshes[3].parentIndex == -1);
  CHECK(m.meshes[6].parentIndex == 0);
}
