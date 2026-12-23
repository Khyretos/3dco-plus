// Reads a 3D model file (OBJ, FBX, glTF, Collada, STL, .blend) into
// Model::imported_meshes using assimp. Kept apart from model.cpp because it
// touches no GL, so tests/test_model_import.cpp can run the real import on
// small sample files and catch an assimp update that changes the result.
#include "model.h"
#include "mesh_import_utils.h"

#include <assimp/Importer.hpp>
#include <assimp/config.h>
#include <assimp/postprocess.h>
#include <assimp/scene.h>
#include <cctype>
#include <filesystem>
#include <functional>
#include <spdlog/spdlog.h>
#include <string>
#include <vector>

// ------------------------------------------------------------------
// CUSTOM MODEL IMPORT (using Assimp) and MAPPING
// ------------------------------------------------------------------

void importModelFile(Model &m, const std::string &filepath) {
  Assimp::Importer importer;
  // The app never plays a model's animations, and assimp's FBX animation
  // code can be made to eat all memory by a crafted file (CVE-2026-134867,
  // not fixed upstream as of 6.0.6), so don't run it at all.
  importer.SetPropertyBool(AI_CONFIG_IMPORT_FBX_READ_ANIMATIONS, false);
  const aiScene *scene = importer.ReadFile(
      filepath, aiProcess_Triangulate | aiProcess_GenSmoothNormals |
                    aiProcess_FlipUVs | aiProcess_CalcTangentSpace);
  if (!scene || !scene->mRootNode) {
    std::string assimpError = importer.GetErrorString();
    spdlog::error("Failed to import model: {}", assimpError);

    // .blend files hit a genuinely long-standing, recurring class of
    // bug in Assimp's own hand-written Blender parser - it maintains
    // its own reader for Blender's internal DNA/SDNA binary layout,
    // which has to be kept in sync with every Blender version's
    // internal structural changes, and it's fallen behind repeatedly
    // over the last decade+ (the exact same "Number of X is larger
    // than the corresponding array" family of error has been reported
    // against UV-unwrapped Blender meshes since at least 2014 -
    // assimp/assimp#325 - and still reproduces against current
    // Blender 4.x saves and the current Assimp release). This isn't
    // something a quick fix here can paper over, so rather than leave
    // a cryptic Assimp error as the only thing the user sees, point
    // at the actually-reliable path: Blender's own OBJ/FBX/glTF
    // exporters, which this app's import (and the rest of its model
    // pipeline) handles correctly and are what the built-in library's
    // own models use.
    std::string ext = std::filesystem::path(filepath).extension().string();
    for (auto &c : ext)
      c = (char)tolower((unsigned char)c);
    if (ext == ".blend") {
      spdlog::error(
          "Direct .blend import is unreliable for many Blender files "
          "(this is a long-standing limitation in the Assimp library's "
          "own Blender parser, not something specific to this file) - "
          "try exporting from Blender as OBJ, FBX, or glTF instead "
          "(File > Export in Blender) and importing that instead. "
          "Assimp's error was: {}",
          assimpError);
    }
    return;
  }

  m.imported_meshes.clear();

  // FBX files carry their unit in metadata: UnitScaleFactor is how many
  // centimeters one file unit is (1 = cm, 100 = m). Blender's FBX
  // exporter writes cm and puts a matching x100 scale on every object,
  // so applying the node transforms below without this turns a
  // 2-unit-wide controller into a 200-unit one. Godot and Unity convert
  // FBX to meters the same way.
  float unitScale = 1.0f;
  {
    std::string ext = std::filesystem::path(filepath).extension().string();
    for (auto &c : ext)
      c = (char)tolower((unsigned char)c);
    // Stored as float or double depending on the assimp build.
    double usf = 0.0;
    float usfF = 0.0f;
    if (ext == ".fbx" && scene->mMetaData) {
      if (!scene->mMetaData->Get("UnitScaleFactor", usf) &&
          scene->mMetaData->Get("UnitScaleFactor", usfF))
        usf = usfF;
    }
    if (usf > 0.0)
      unitScale = (float)(usf / 100.0);
  }
  aiMatrix4x4 rootMatrix;
  aiMatrix4x4::Scaling(aiVector3D(unitScale, unitScale, unitScale), rootMatrix);

  // Recursively collect all meshes from the scene.
  //
  // Two things here used to be wrong, and both made a model exported
  // from Blender come in differently from how it looked there:
  //  - Each mesh was named after its mesh data block, not its object.
  //    In Blender those differ as soon as an object is renamed (the
  //    DualSense's "left_ring" object holds a mesh called "stick", its
  //    "a_button" holds "X_Button"), so the names you typed never
  //    showed up in the import list. The object (node) name is used now
  //    when the node holds a single mesh.
  //  - The node transforms (each object's position, rotation, scale)
  //    were thrown away, so any part placed by its object transform
  //    rather than by its vertices landed at the origin or turned 90
  //    degrees (glTF stores Blender's object rotation this way). They
  //    are baked into the vertices now, the same as what an OBJ export
  //    already contains.
  std::function<void(aiNode *, const aiMatrix4x4 &)> processNode =
      [&](aiNode *node, const aiMatrix4x4 &parentMatrix) {
        aiMatrix4x4 world = parentMatrix * node->mTransformation;
        aiMatrix3x3 normalMatrix(world);
        normalMatrix.Inverse().Transpose();
        // A mirrored transform (negative scale) flips which side of each
        // triangle faces out; swap the winding back so back-face culling
        // doesn't hide the part.
        bool mirrored = aiMatrix3x3(world).Determinant() < 0.0f;
        std::string nodeName = node->mName.C_Str();

        for (unsigned int i = 0; i < node->mNumMeshes; ++i) {
          aiMesh *mesh = scene->mMeshes[node->mMeshes[i]];
          ImportedMesh imported;
          std::string meshName = mesh->mName.length ? mesh->mName.C_Str() : "";
          if (node->mNumMeshes == 1 && !nodeName.empty())
            imported.name = nodeName;
          else if (!nodeName.empty() && !meshName.empty())
            imported.name = nodeName + " " + meshName;
          else
            imported.name = !meshName.empty() ? meshName : nodeName;
          imported.assigned_part = -1;

          // Copy vertex data
          for (unsigned int v = 0; v < mesh->mNumVertices; ++v) {
            aiVector3D p = world * mesh->mVertices[v];
            imported.positions.push_back(glm::vec3(p.x, p.y, p.z));
            if (mesh->HasNormals()) {
              aiVector3D n = normalMatrix * mesh->mNormals[v];
              n.Normalize();
              imported.normals.push_back(glm::vec3(n.x, n.y, n.z));
            } else
              imported.normals.push_back(glm::vec3(0, 1, 0));
            if (mesh->HasTextureCoords(0))
              imported.texcoords.push_back(glm::vec2(
                  mesh->mTextureCoords[0][v].x, mesh->mTextureCoords[0][v].y));
            else
              imported.texcoords.push_back(glm::vec2(0, 0));
          }
          // Copy indices
          for (unsigned int f = 0; f < mesh->mNumFaces; ++f) {
            aiFace face = mesh->mFaces[f];
            // Points and loose edges survive Triangulate as 1- and
            // 2-index faces; pushing them would shift every triangle
            // after them out of step.
            if (face.mNumIndices != 3)
              continue;
            imported.indices.push_back(face.mIndices[0]);
            imported.indices.push_back(face.mIndices[mirrored ? 2 : 1]);
            imported.indices.push_back(face.mIndices[mirrored ? 1 : 2]);
          }
          m.imported_meshes.push_back(imported);
        }
        for (unsigned int i = 0; i < node->mNumChildren; ++i)
          processNode(node->mChildren[i], world);
      };
  processNode(scene->mRootNode, rootMatrix);

  // Rows in the import list and the files they're saved to are keyed
  // by name, so two meshes with the same name would overwrite each
  // other's file. Give repeats a number.
  {
    std::vector<std::string> names;
    for (auto &im : m.imported_meshes)
      names.push_back(im.name);
    names = mesh_import::makeUniqueNames(names);
    for (size_t i = 0; i < names.size(); ++i)
      m.imported_meshes[i].name = names[i];
  }

  m.has_imported_meshes = !m.imported_meshes.empty();
  if (m.has_imported_meshes)
    spdlog::info("Imported {} meshes from {}", m.imported_meshes.size(),
                 filepath);
}
