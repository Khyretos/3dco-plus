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
// Reads a highlight colour stored as [r, g, b] (alpha = 1) or
// [r, g, b, a]. Older settings.json files and hand-written info.json
// files only have three numbers; dropping the alpha (or rejecting the
// whole colour) was part of GitHub #11. Returns false and leaves dest
// untouched when the key is missing or is not a 3/4-number array.
bool readHighlightColor(const nlohmann::json &obj, const char *key,
                        float dest[4]);

// The per-mesh highlight override as settings.json stores it, one
// entry per mesh, by index. A mesh the window never overrode
// (custom_highlight_window_set false) gets an empty object, so the
// model's info.json stays in charge of it.
nlohmann::json saveMeshHighlightOverride(const Mesh &mesh);

// Applies one settings.json entry written by saveMeshHighlightOverride()
// (or by an older version, which wrote every mesh with only RGB).
// - Entry names a different mesh: ignored.
// - New entry ("window_override": true): applied in full, alpha too.
// - Old entry: applied only when it turns the override on. An old
//   "use_custom_highlight": false was written for every mesh by
//   default, so it must not switch off an override set in info.json.
void applyMeshHighlightOverride(Mesh &mesh, const nlohmann::json &entry);

// Texture "type" values, matching the Type combo in
// settings_window.cpp's drawTextureEditor() and the shader's own
// textures[i].type checks (shaders.cpp). Only the one this file's
// helpers need by name is listed here.
constexpr int TEXTURE_TYPE_ALPHA_MASK = 7;
constexpr int TEXTURE_TYPE_COUNT = 8;

// Texture::alphaMaskMode values - see that field's own comment in
// model.h.
constexpr int ALPHA_MASK_BRIGHTNESS = 0;
constexpr int ALPHA_MASK_INVERTED = 1;
constexpr int ALPHA_MASK_ALPHA_CHANNEL = 2;
constexpr int ALPHA_MASK_MODE_COUNT = 3;

// Reads every saved setting of one texture entry (a per-part
// "textures" item or a "global_textures" item of info.json) into t,
// using the same defaults for missing keys that a freshly added
// texture starts with. Path and the GL id are left to the caller
// (resolving the path and loading the image need the filesystem and a
// GL context). Out-of-range type/alphaMaskMode values (a model saved
// by a newer version) fall back to Diffuse / brightness instead of
// reaching the shader as an unknown value.
void readTextureFields(Texture &t, const nlohmann::json &j);

// True when a mesh needs the blended pass of drawModel(): its material
// alpha is below 1, or one of the textures it actually draws with is an
// Alpha Mask. Such meshes are drawn after every opaque one, farthest
// first, without writing depth - so a see-through part (a fake shadow
// plane, a floating logo) never hides what is behind it.
bool meshIsTranslucent(float materialAlpha,
                       const std::vector<const Texture *> &effectiveTextures);

// Reads a saved highlight blend mode (highlight_blend.h) from obj[key]:
// the per-mesh "custom_highlight_blend_mode" in a model's info.json and
// in settings.json, and the global "highlight_blend_mode" in
// settings.json. Missing, not a number, or a mode this build doesn't
// know -> Add (0), the default. Always returns a value to assign, never
// "leave whatever was there", for the same reuse reason as
// loadModelMetadata() above.
int readHighlightBlendMode(const nlohmann::json &obj, const char *key);

#endif // MODEL_PERSISTENCE_H
