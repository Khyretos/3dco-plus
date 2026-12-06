#ifndef MODEL_PERSISTENCE_H
#define MODEL_PERSISTENCE_H

#include "model.h"

#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

// Extracted from readInfoJson() (model.cpp) specifically because this
// slice of it - unlike the rest of that function - touches no GL
// state and needs nothing beyond the Model/Material struct
// definitions and nlohmann::json, so it can be compiled and unit
// tested in isolation from the rest of the app (no GLFW/SDL/assimp
// context required).
//
// Handles source, description, and globalMaterial - the exact three
// fields where the same bug shape was found three times in one
// session: a field only ever got *set* when its JSON key existed,
// never *reset* when it didn't, so a model reusing the same in-memory
// Model object (switching models via the dropdown reuses
// current_window->model rather than constructing a fresh one) could
// silently inherit the previous model's values for any field its own
// JSON simply doesn't mention. Deliberately does NOT handle
// global_textures - that part of the original block calls
// loadTexture()/deleteTexture(), which need a real GL context, so it
// stays inline in readInfoJson() rather than being pulled in here.
//
// Always resets every field it owns before conditionally applying
// what's actually in `data` - never left as "whatever m already
// held" - which is the property this function's own tests are built
// to check for.
void loadModelMetadata(Model &m, const nlohmann::json &data);

// Extracted from readInfoJson()'s per-mesh loop (model.cpp). Migrates
// three generations of the same on/off toggle to today's single
// bool: the current "use_custom_material"/"use_custom_textures" keys
// if present; else the older, inverted-sense "use_global_material"/
// "use_global_textures" keys if THOSE are present (from before the
// toggle was reframed the other way around); else true (custom) -
// matching "untagged meshes default to custom" from when this
// feature was first introduced, before either key existed at all.
// Two independent instances of the identical three-way branch in the
// real code (once for material, once for textures) - a single
// function used for both, rather than the same logic hand-written
// twice, so a fix to the migration order only has to happen once.
bool resolveUseCustomToggle(const nlohmann::json &meshJson,
                            const char *currentKey, const char *legacyKey);

// Extracted from drawMesh()'s texture-selection block (model.cpp).
// Despite that block's own nearby comment describing a "per-type
// merge" (a mesh's own Diffuse coexisting with an inherited global
// Normal Map) - that description is stale relative to the code: the
// actual selection has been a plain all-or-nothing toggle since the
// use_custom_textures redesign, not a per-type merge, and the comment
// was never updated to say so. This function - and its own tests -
// exist to make that actual behavior explicit and locked in, rather
// than left to silently drift further from whatever the next reader
// assumes from the comment.
//
// Returns pointers into whichever source list was selected (never
// copies), truncated to maxTextures - mirroring the MAX_TEXTURES cap
// the real shader's texture array enforces.
std::vector<const Texture *>
selectEffectiveTextures(bool useCustomTextures,
                        const std::vector<Texture> &meshTextures,
                        const std::vector<Texture> *globalTextures,
                        size_t maxTextures);


// ---- Copying a bundled model's setup onto an imported one ----
//
// When a model is made by editing a bundled one in Blender (say, giving
// the DualSense one shared UV map) and brought back with "Import New
// Model", every part used to start from zero: no position, no pivot,
// no parent, no input, and a 0 degree stick angle, so the sticks sat
// in the middle of the shell and never tilted. These copy the setup of
// an existing model's part onto each imported part with the same name.

// For each (filename, name) pair, the index of the template part
// (entries of templateInfo["parts"]) with the same name, matched the
// way mesh_import::namesMatch() does; -1 where none matches. Each
// template part is used at most once, first come first served.
std::vector<int>
matchTemplateParts(const std::vector<std::pair<std::string, std::string>> &parts,
                   const nlohmann::json &templateInfo);

// Rewrites target["parts"] in place: every part that matches a
// template part gets all of that template part's settings (position,
// pivot, rotation, travel, input binding, stick/trigger angles,
// colours, ...), keeping its own filename and texture list, and its
// own use_custom_textures so a model-wide texture still reaches it.
// A template parent is carried over only when the parent was matched
// too, pointing at the matching part of `target`. Keys listed in
// keepKeys are also left as `target` had them (the import dialog keeps
// what its own table says for the part, input, parent and angle).
// Returns how many parts matched.
int applyTemplateParts(nlohmann::json &target, const nlohmann::json &templateInfo,
                       const std::vector<std::string> &keepKeys = {});

#endif // MODEL_PERSISTENCE_H
