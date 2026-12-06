// Tests for src/path_input.h: what the file dialogs' address bar does
// with typed or pasted text. No ImGui, no file system access.

#include "doctest.h"
#include "path_input.h"

namespace fs = std::filesystem;
using path_input::clean;
using path_input::fromUtf8;
using path_input::resolve;
using path_input::toUtf8;

TEST_CASE("clean: whitespace, newlines and quotes") {
  CHECK(clean("  /home/me/model.obj \n") == "/home/me/model.obj");
  CHECK(clean("\"C:\\Users\\me\\model.obj\"") == "C:\\Users\\me\\model.obj");
  CHECK(clean("'/tmp/a b.png'") == "/tmp/a b.png");
  CHECK(clean("\n\n/first/line.obj\n/second/line.obj\n") ==
        "/first/line.obj");
  CHECK(clean("\"unmatched") == "\"unmatched");
  CHECK(clean("   ").empty());
  CHECK(clean("").empty());
}

TEST_CASE("clean: file:// URIs") {
  CHECK(clean("file:///home/me/My%20Models/pad.obj") ==
        "/home/me/My Models/pad.obj");
  CHECK(clean("FILE:///home/me/x.png") == "/home/me/x.png");
  CHECK(clean("file://localhost/home/me/x.png") == "/home/me/x.png");
  CHECK(clean("file:///C:/Users/me/x.png") == "C:/Users/me/x.png");
  CHECK(clean("file://server/share/x.png") == "//server/share/x.png");
  CHECK(clean("file:///tmp/caf%C3%A9.obj") == "/tmp/caf\xC3\xA9.obj");
  CHECK(clean("file:///tmp/x.obj#frag") == "/tmp/x.obj");
  // a bad escape stays as it is
  CHECK(clean("file:///tmp/100%zz") == "/tmp/100%zz");
  // plain paths keep their % signs
  CHECK(clean("/tmp/100%20done") == "/tmp/100%20done");
}

#ifndef _WIN32
TEST_CASE("resolve: absolute, relative, home (POSIX)") {
  const fs::path pwd = "/home/me/models";
  const fs::path home = "/home/me";

  CHECK(resolve("/usr/share", pwd, home) == fs::path("/usr/share"));
  CHECK(resolve("/usr/share/", pwd, home) == fs::path("/usr/share"));
  CHECK(resolve("/", pwd, home) == fs::path("/"));
  CHECK(resolve("pads/x.obj", pwd, home) ==
        fs::path("/home/me/models/pads/x.obj"));
  CHECK(resolve("..", pwd, home) == fs::path("/home/me"));
  CHECK(resolve("../a/./b", pwd, home) == fs::path("/home/me/a/b"));
  CHECK(resolve("~", pwd, home) == fs::path("/home/me"));
  CHECK(resolve("~/Downloads/a.png", pwd, home) ==
        fs::path("/home/me/Downloads/a.png"));
  // "~name" is a file or folder called that, not a home folder
  CHECK(resolve("~other", pwd, home) == fs::path("/home/me/models/~other"));
  CHECK(resolve("  \"file:///home/me/a%20b.obj\"\n", pwd, home) ==
        fs::path("/home/me/a b.obj"));
  CHECK(resolve("", pwd, home) == pwd);
}
#else
TEST_CASE("resolve: drives, slashes, home (Windows)") {
  const fs::path pwd = L"C:\\Users\\me\\models";
  const fs::path home = L"C:\\Users\\me";

  CHECK(resolve("D:\\Assets\\pad.obj", pwd, home) ==
        fs::path(L"D:\\Assets\\pad.obj"));
  CHECK(resolve("D:/Assets/pad.obj", pwd, home) ==
        fs::path(L"D:\\Assets\\pad.obj"));
  CHECK(resolve("\"D:\\Assets\\\"", pwd, home) == fs::path(L"D:\\Assets"));
  CHECK(resolve("C:\\", pwd, home) == fs::path(L"C:\\"));
  CHECK(resolve("pads\\x.obj", pwd, home) ==
        fs::path(L"C:\\Users\\me\\models\\pads\\x.obj"));
  CHECK(resolve("~\\Downloads", pwd, home) ==
        fs::path(L"C:\\Users\\me\\Downloads"));
  CHECK(resolve("file:///D:/My%20Assets/a.png", pwd, home) ==
        fs::path(L"D:\\My Assets\\a.png"));
}
#endif

TEST_CASE("UTF-8 names survive the round trip") {
  const std::string name = "/tmp/caf\xC3\xA9 \xE6\xA8\xA1\xE5\x9E\x8B.obj";
  CHECK(toUtf8(fromUtf8(name)) == name);
}
