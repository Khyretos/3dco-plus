// Runs the app's real importModelFile() (src/model_import.cpp) on one tiny
// model of every file type the import dialogs offer.
//
// Why: assimp does the reading, its version is pinned in packaging/docker,
// and the builds switch on only the importers listed there. An update that
// drops an importer, renames parts, or changes scale, position or UVs would
// otherwise only show up when someone imports a model.
//
// Every sample is the same triangle, 2 wide and 1 high, with UV (0, 0.25)
// on its top corner. Where the format has objects, the object is called
// "left_ring", its mesh data "stick", and it is moved 10 along X.

#include "doctest.h"
#include "model.h"

#include <assimp/Importer.hpp>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct TempDir {
  fs::path path;
  TempDir() {
    path = fs::temp_directory_path() / "3dco_test_model_import";
    fs::remove_all(path);
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
  std::string write(const std::string &name, const std::string &data) const {
    fs::path p = path / name;
    std::ofstream(p, std::ios::binary) << data;
    return p.string();
  }
};

template <typename T> void put(std::string &out, T v) {
  char b[sizeof(T)];
  std::memcpy(b, &v, sizeof(T));
  out.append(b, sizeof(T));
}

// Positions, UVs, indices: 36 + 24 + 6 bytes, padded to 68.
std::string gltfBuffer() {
  std::string b;
  for (float f : {0.f, 0.f, 0.f, 2.f, 0.f, 0.f, 0.f, 1.f, 0.f})
    put(b, f);
  for (float f : {0.f, 0.f, 1.f, 0.f, 0.f, 0.25f})
    put(b, f);
  for (uint16_t i : {0, 1, 2})
    put(b, i);
  b.append(2, '\0');
  return b;
}

std::string gltfJson(const std::string &uri) {
  return R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],
"nodes":[{"name":"left_ring","mesh":0,"translation":[10,0,0]}],
"meshes":[{"name":"stick","primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1},"indices":2}]}],
"accessors":[
{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[2,1,0]},
{"bufferView":1,"componentType":5126,"count":3,"type":"VEC2"},
{"bufferView":2,"componentType":5123,"count":3,"type":"SCALAR"}],
"bufferViews":[
{"buffer":0,"byteOffset":0,"byteLength":36},
{"buffer":0,"byteOffset":36,"byteLength":24},
{"buffer":0,"byteOffset":60,"byteLength":6}],
"buffers":[{)" +
         uri + R"("byteLength":68}]})";
}

const char *kObj = "o left_ring\n"
                   "v 10 0 0\nv 12 0 0\nv 10 1 0\n"
                   "vt 0 0\nvt 1 0\nvt 0 0.25\n"
                   "f 1/1 2/2 3/3\n";

const char *kStl = "solid left_ring\n"
                   "facet normal 0 0 1\nouter loop\n"
                   "vertex 10 0 0\nvertex 12 0 0\nvertex 10 1 0\n"
                   "endloop\nendfacet\nendsolid left_ring\n";

const char *kDae = R"(<?xml version="1.0" encoding="utf-8"?>
<COLLADA xmlns="http://www.collada.org/2005/11/COLLADASchema" version="1.4.1">
<asset><unit name="meter" meter="1"/><up_axis>Y_UP</up_axis></asset>
<library_geometries><geometry id="g" name="stick"><mesh>
<source id="p"><float_array id="pa" count="9">0 0 0 2 0 0 0 1 0</float_array>
<technique_common><accessor source="#pa" count="3" stride="3">
<param name="X" type="float"/><param name="Y" type="float"/><param name="Z" type="float"/>
</accessor></technique_common></source>
<source id="t"><float_array id="ta" count="6">0 0 1 0 0 0.25</float_array>
<technique_common><accessor source="#ta" count="3" stride="2">
<param name="S" type="float"/><param name="T" type="float"/>
</accessor></technique_common></source>
<vertices id="v"><input semantic="POSITION" source="#p"/></vertices>
<triangles count="1"><input semantic="VERTEX" source="#v" offset="0"/>
<input semantic="TEXCOORD" source="#t" offset="1" set="0"/>
<p>0 0 1 1 2 2</p></triangles></mesh></geometry></library_geometries>
<library_visual_scenes><visual_scene id="s" name="Scene">
<node id="left_ring" name="left_ring" type="NODE">
<translate>10 0 0</translate><instance_geometry url="#g"/></node>
</visual_scene></library_visual_scenes>
<scene><instance_visual_scene url="#s"/></scene>
</COLLADA>
)";

// Laid out like Blender's FBX export: centimeters, with a x100 scale on the
// object that importModelFile() has to undo.
const char *kFbx = R"(; FBX 7.4.0 project file
FBXHeaderExtension:  {
	FBXHeaderVersion: 1003
	FBXVersion: 7400
}
GlobalSettings:  {
	Version: 1000
	Properties70:  {
		P: "UpAxis", "int", "Integer", "",1
		P: "UpAxisSign", "int", "Integer", "",1
		P: "FrontAxis", "int", "Integer", "",2
		P: "FrontAxisSign", "int", "Integer", "",1
		P: "CoordAxis", "int", "Integer", "",0
		P: "CoordAxisSign", "int", "Integer", "",1
		P: "UnitScaleFactor", "double", "Number", "",1
	}
}
Objects:  {
	Geometry: 1000, "Geometry::stick", "Mesh" {
		Vertices: *9 {
			a: 0,0,0,2,0,0,0,1,0
		}
		PolygonVertexIndex: *3 {
			a: 0,1,-3
		}
		GeometryVersion: 124
		LayerElementUV: 0 {
			Version: 101
			Name: "UVMap"
			MappingInformationType: "ByPolygonVertex"
			ReferenceInformationType: "IndexToDirect"
			UV: *6 {
				a: 0,0,1,0,0,0.25
			}
			UVIndex: *3 {
				a: 0,1,2
			}
		}
		Layer: 0 {
			Version: 100
			LayerElement:  {
				Type: "LayerElementUV"
				TypedIndex: 0
			}
		}
	}
	Model: 2000, "Model::left_ring", "Mesh" {
		Version: 232
		Properties70:  {
			P: "Lcl Translation", "Lcl Translation", "", "A",1000,0,0
			P: "Lcl Scaling", "Lcl Scaling", "", "A",100,100,100
		}
	}
}
Connections:  {
	C: "OO",2000,0
	C: "OO",1000,2000
}
)";

enum class Uv { None, FromBottom, FromTop };

void checkTriangle(const std::string &file, Uv uv) {
  CAPTURE(file);
  Model m;
  importModelFile(m, file);
  REQUIRE(m.imported_meshes.size() == 1);
  const ImportedMesh &mesh = m.imported_meshes[0];
  CHECK(mesh.name == "left_ring");
  REQUIRE(mesh.indices.size() == 3);
  REQUIRE(mesh.positions.size() == 3);
  REQUIRE(mesh.normals.size() == 3);
  REQUIRE(mesh.texcoords.size() == 3);

  const float want[3][3] = {{10, 0, 0}, {12, 0, 0}, {10, 1, 0}};
  // The app wants V counted from the top of the image. glTF files already
  // store it that way; the others count from the bottom and get flipped.
  const float wantU[3] = {0, 1, 0};
  const float fileV[3] = {0, 0, 0.25f};
  for (int c = 0; c < 3; ++c) {
    CAPTURE(c);
    unsigned int i = mesh.indices[c];
    REQUIRE(i < 3);
    CHECK(mesh.positions[i].x == doctest::Approx(want[c][0]));
    CHECK(mesh.positions[i].y == doctest::Approx(want[c][1]));
    CHECK(mesh.positions[i].z == doctest::Approx(want[c][2]));
    CHECK(mesh.normals[i].z == doctest::Approx(1.0f));
    if (uv != Uv::None) {
      float v = uv == Uv::FromTop ? fileV[c] : 1.0f - fileV[c];
      CHECK(mesh.texcoords[i].x == doctest::Approx(wantU[c]));
      CHECK(mesh.texcoords[i].y == doctest::Approx(v));
    }
  }
}

} // namespace

TEST_CASE("every file type in the import dialogs has an importer") {
  // Same list as SetTypeFilters() for the model dialogs in
  // settings_window.cpp.
  Assimp::Importer importer;
  for (const char *ext :
       {".obj", ".fbx", ".gltf", ".glb", ".blend", ".dae", ".stl"}) {
    CAPTURE(ext);
    CHECK(importer.IsExtensionSupported(ext));
  }
}

TEST_CASE("OBJ") {
  TempDir d;
  checkTriangle(d.write("a.obj", kObj), Uv::FromBottom);
}

TEST_CASE("STL") {
  TempDir d;
  checkTriangle(d.write("a.stl", kStl), Uv::None);
}

TEST_CASE("Collada") {
  TempDir d;
  checkTriangle(d.write("a.dae", kDae), Uv::FromBottom);
}

TEST_CASE("FBX, with Blender's x100 object scale undone") {
  TempDir d;
  checkTriangle(d.write("a.fbx", kFbx), Uv::FromBottom);
}

TEST_CASE("glTF with a separate .bin") {
  TempDir d;
  d.write("a.bin", gltfBuffer());
  checkTriangle(d.write("a.gltf", gltfJson("\"uri\":\"a.bin\",")),
                Uv::FromTop);
}

TEST_CASE("GLB") {
  TempDir d;
  std::string json = gltfJson(""), bin = gltfBuffer(), out;
  json.append((4 - json.size() % 4) % 4, ' ');
  put<uint32_t>(out, 0x46546C67); // "glTF"
  put<uint32_t>(out, 2);
  put<uint32_t>(out, uint32_t(12 + 8 + json.size() + 8 + bin.size()));
  put<uint32_t>(out, uint32_t(json.size()));
  put<uint32_t>(out, 0x4E4F534A); // "JSON"
  out += json;
  put<uint32_t>(out, uint32_t(bin.size()));
  put<uint32_t>(out, 0x004E4942); // "BIN"
  out += bin;
  checkTriangle(d.write("a.glb", out), Uv::FromTop);
}

TEST_CASE("a broken file gives no meshes instead of crashing") {
  TempDir d;
  Model m;
  importModelFile(m, d.write("bad.fbx", "not an fbx"));
  CHECK(m.imported_meshes.empty());
}
