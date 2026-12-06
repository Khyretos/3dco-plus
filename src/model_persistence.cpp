#include "model_persistence.h"
#include "mesh_import_utils.h"

using json = nlohmann::json;

void loadModelMetadata(Model &m, const json &data) {
  // Unconditional assignment (defaulting to empty), not "only if the
  // key exists" - the same Model object gets reused across a
  // loadModel() call for a different model, not freshly constructed
  // each time (switching models via the dropdown calls loadModel()
  // again on the same current_window->model), so a conditional set
  // here left whatever the PREVIOUS model's source/description
  // happened to be sitting in memory, displayed as if it belonged to
  // the new model, for any model whose own JSON simply doesn't have
  // that key at all (never described, or saved before this field
  // existed) - most visible as description never actually going
  // blank switching from a described model to an undescribed one.
  m.source = data.value("source", "");
  m.description = data.value("description", "");

  // Reset to Material's own struct defaults first, then conditionally
  // apply what this model's own JSON actually has - same reused-Model
  // reasoning as source/description just above. Previously this both
  // skipped the whole block entirely when a model's JSON has no
  // "global_material" key at all (never customized, or saved before
  // this feature existed), and even within the block defaulted each
  // field to ITS OWN CURRENT VALUE via gm.value("ambient",
  // m.globalMaterial.ambient) rather than a real default - so a model
  // with no global material of its own, loaded right after one that
  // did customize it, silently inherited that other model's values
  // instead of this model's own (implicit, default) material.
  m.globalMaterial = Material();
  if (data.contains("global_material") && data["global_material"].is_object()) {
    const auto &gm = data["global_material"];
    m.globalMaterial.ambient = gm.value("ambient", m.globalMaterial.ambient);
    m.globalMaterial.diffuse = gm.value("diffuse", m.globalMaterial.diffuse);
    m.globalMaterial.specular = gm.value("specular", m.globalMaterial.specular);
    m.globalMaterial.shininess =
        gm.value("shininess", m.globalMaterial.shininess);
    m.globalMaterial.alpha = gm.value("alpha", m.globalMaterial.alpha);
    if (gm.contains("color") && gm["color"].is_array() &&
        gm["color"].size() >= 3) {
      m.globalMaterial.color[0] = gm["color"][0].get<float>();
      m.globalMaterial.color[1] = gm["color"][1].get<float>();
      m.globalMaterial.color[2] = gm["color"][2].get<float>();
    }
  }
}

bool resolveUseCustomToggle(const json &meshJson, const char *currentKey,
                            const char *legacyKey) {
  if (meshJson.contains(currentKey))
    return meshJson.value(currentKey, true);
  if (meshJson.contains(legacyKey))
    return !meshJson.value(legacyKey, false);
  return true;
}

std::vector<const Texture *>
selectEffectiveTextures(bool useCustomTextures,
                        const std::vector<Texture> &meshTextures,
                        const std::vector<Texture> *globalTextures,
                        size_t maxTextures) {
  std::vector<const Texture *> effectiveTextures;
  if (useCustomTextures) {
    for (const Texture &t : meshTextures)
      effectiveTextures.push_back(&t);
  } else if (globalTextures) {
    for (const Texture &t : *globalTextures)
      effectiveTextures.push_back(&t);
  }
  if (effectiveTextures.size() > maxTextures)
    effectiveTextures.resize(maxTextures);
  return effectiveTextures;
}

std::vector<int>
matchTemplateParts(const std::vector<std::pair<std::string, std::string>> &parts,
                   const json &templateInfo) {
  std::vector<int> result(parts.size(), -1);
  if (!templateInfo.contains("parts") || !templateInfo["parts"].is_array())
    return result;
  const json &tparts = templateInfo["parts"];
  std::vector<bool> used(tparts.size(), false);
  // Four passes, strictest first, so a part never steals another
  // part's exact match: exact file name, exact display name (both case-
  // insensitive), then the same two with spaces/underscores/punctuation
  // ignored. Keyboards need the exact passes ("~_button" vs "__button").
  for (int pass = 0; pass < 4; ++pass) {
    const bool loose = pass >= 2;
    const bool byName = pass % 2 == 1;
    auto key = [loose](const std::string &s) {
      return loose ? mesh_import::normalizeName(s) : mesh_import::exactKey(s);
    };
    for (size_t i = 0; i < parts.size(); ++i) {
      if (result[i] >= 0)
        continue;
      for (size_t t = 0; t < tparts.size(); ++t) {
        if (used[t] || !tparts[t].is_object())
          continue;
        std::string want = key(tparts[t].value(byName ? "name" : "filename", ""));
        if (want.empty())
          continue;
        bool hit = false;
        for (const std::string *mine : {&parts[i].first, &parts[i].second})
          if (key(*mine) == want)
            hit = true;
        if (hit) {
          result[i] = (int)t;
          used[t] = true;
          break;
        }
      }
    }
  }
  return result;
}

int applyTemplateParts(json &target, const json &templateInfo,
                       const std::vector<std::string> &keepKeys) {
  if (!target.contains("parts") || !target["parts"].is_array())
    return 0;
  json &tparts = target["parts"];
  std::vector<std::pair<std::string, std::string>> names;
  for (auto &p : tparts)
    names.emplace_back(p.value("filename", ""), p.value("name", ""));
  std::vector<int> match = matchTemplateParts(names, templateInfo);

  // template part index -> target part index, for re-pointing parents
  std::vector<int> back(templateInfo.contains("parts") &&
                                templateInfo["parts"].is_array()
                            ? templateInfo["parts"].size()
                            : 0,
                        -1);
  for (size_t i = 0; i < match.size(); ++i)
    if (match[i] >= 0)
      back[match[i]] = (int)i;

  int matched = 0;
  for (size_t i = 0; i < tparts.size(); ++i) {
    if (match[i] < 0)
      continue;
    json merged = templateInfo["parts"][match[i]];
    const json &mine = tparts[i];
    merged["filename"] = mine.value("filename", "");
    merged["textures"] = mine.contains("textures") ? mine["textures"] : json::array();
    merged["use_custom_textures"] = mine.value("use_custom_textures", false);
    int tparent = merged.value("parent", -1);
    merged["parent"] =
        (tparent >= 0 && tparent < (int)back.size()) ? back[tparent] : -1;
    for (const auto &k : keepKeys) {
      if (mine.contains(k))
        merged[k] = mine[k];
      else
        merged.erase(k);
    }
    tparts[i] = merged;
    ++matched;
  }
  return matched;
}
