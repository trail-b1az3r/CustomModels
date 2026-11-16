#pragma once

// ReeSabers presets as sabers and trails (see ree/ReeModel.hpp for what is
// supported). Presets go in CustomModels/ReeSabers (.json or .reesaber), and
// .reesaber files are also picked up in Sabers.

#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/Material.hpp"
#include "UnityEngine/Mesh.hpp"
#include "UnityEngine/Texture2D.hpp"
#include "json.hpp"
#include "ree/ReeModel.hpp"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace CustomModels {
    struct Trail;
}

namespace CustomModels::Ree {
    bool IsPresetFile(std::string const& path);

    // A list entry for a preset, without reading all of it.
    bool MakeManifest(std::string const& path, Manifest& out);

    // A parsed preset with the Unity objects made from it. They live as long
    // as this does and are destroyed with it.
    struct Loaded {
        std::string file;
        Preset preset;
        std::map<std::string, UnityEngine::Texture2D*> textures;
        std::map<Node const*, UnityEngine::Mesh*> meshes;
        std::map<Node const*, UnityEngine::Material*> materials;
        std::vector<UnityEngine::Material*> trailMaterials;

        UnityEngine::Texture2D* Texture(std::string const& name);
        ~Loaded();
    };

    std::shared_ptr<Loaded> Load(std::string const& path, std::string& error);

    // One side's saber model (named "LeftSaber"/"RightSaber" by the caller).
    UnityEngine::GameObject* BuildSaber(Loaded& loaded);

    // The preset's trails, for one side.
    void MakeTrails(Loaded& loaded, bool left, std::vector<CustomModels::Trail>& out);
}
