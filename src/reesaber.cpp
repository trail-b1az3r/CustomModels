#include "reesaber.hpp"

#include "UnityEngine/Color.hpp"
#include "UnityEngine/HideFlags.hpp"
#include "UnityEngine/ImageConversion.hpp"
#include "UnityEngine/MeshFilter.hpp"
#include "UnityEngine/MeshRenderer.hpp"
#include "UnityEngine/TextureFormat.hpp"
#include "UnityEngine/Transform.hpp"
#include "UnityEngine/Vector2.hpp"
#include "UnityEngine/Vector3.hpp"
#include "defaults.hpp"
#include "main.hpp"
#include "metacore/shared/operators.hpp"
#include "saber.hpp"
#include "zip.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <sstream>

namespace CustomModels::Ree {
namespace {

std::string Lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

UnityEngine::Color ToColor(Color4 const& c) {
    return {c.r, c.g, c.b, c.a};
}

void Apply(UnityEngine::Transform* transform, Ree::Transform const& t) {
    transform->localPosition = {t.position.x, t.position.y, t.position.z};
    transform->localEulerAngles = {t.rotation.x, t.rotation.y, t.rotation.z};
    transform->localScale = {t.scale.x, t.scale.y, t.scale.z};
}

template <class T>
void Keep(T* object) {
    object->hideFlags = object->hideFlags | UnityEngine::HideFlags::DontUnloadUnusedAsset;
}

UnityEngine::Mesh* MakeMesh(Node const& node) {
    auto data = BuildBladeMesh(node.blade);
    bool const textured = !node.blade.texture.empty();

    ArrayW<UnityEngine::Vector3> vertices(data.vertices.size());
    ArrayW<UnityEngine::Vector2> uvs(data.vertices.size());
    ArrayW<UnityEngine::Color> colors(data.vertices.size());
    // The tint goes in the vertex colours; the material colour is the saber
    // colour (or the preset's fixed colour), and the shader multiplies them.
    auto const tint = node.color.useFixed ? UnityEngine::Color(1, 1, 1, node.color.fixed.a) : ToColor(node.color.tint);
    for (size_t i = 0; i < data.vertices.size(); i++) {
        auto const& v = data.vertices[i];
        vertices[i] = {v.x, v.y, v.z};
        // The trail material reads the trail's age from u and its width from
        // v. Untextured blades sit at the newest, centre of the trail, which is
        // its brightest, evenly lit part.
        uvs[i] = textured ? UnityEngine::Vector2(data.uvs[i * 2], data.uvs[i * 2 + 1]) : UnityEngine::Vector2(0, 0.5);
        colors[i] = tint;
    }
    ArrayW<int> triangles(data.triangles.size());
    for (size_t i = 0; i < data.triangles.size(); i++)
        triangles[i] = data.triangles[i];

    auto mesh = UnityEngine::Mesh::New_ctor();
    mesh->name = "ReeBlade";
    mesh->vertices = vertices;
    mesh->uv = uvs;
    mesh->colors = colors;
    mesh->triangles = triangles;
    mesh->RecalculateNormals();
    mesh->RecalculateBounds();
    mesh->UploadMeshData(true);
    Keep(mesh);
    return mesh;
}

UnityEngine::Material* MakeMaterial(Loaded& loaded, ColorChoice const& color, std::string const& texture, char const* name) {
    auto material = UnityEngine::Material::New_ctor(GetDefaultTrailMaterial());
    // "_cmcolor" tells ColorVisuals to give it the saber's colour
    material->name = color.useFixed ? std::string(name) : std::string(name) + "_cmcolor";
    if (color.useFixed)
        material->color = ToColor(color.fixed);
    if (!texture.empty()) {
        if (auto tex = loaded.Texture(texture))
            material->mainTexture = tex;
    }
    Keep(material);
    return material;
}

void Build(Loaded& loaded, Node const& node, UnityEngine::Transform* parent) {
    if (!node.enabled)
        return;
    auto object = UnityEngine::GameObject::New_ctor(node.name.empty() ? node.module : node.name);
    object->transform->SetParent(parent, false);
    Apply(object->transform, node.transform);

    if (node.kind == Kind::Blade) {
        auto& mesh = loaded.meshes[&node];
        if (!mesh)
            mesh = MakeMesh(node);
        auto& material = loaded.materials[&node];
        if (!material)
            material = MakeMaterial(loaded, node.color, node.blade.texture, "ReeBlade");
        object->AddComponent<UnityEngine::MeshFilter*>()->sharedMesh = mesh;
        object->AddComponent<UnityEngine::MeshRenderer*>()->sharedMaterial = material;
    } else if (node.kind == Kind::VanillaSaber) {
        if (auto saber = GetDefaultSaber())
            saber->transform->SetParent(object->transform, false);
    }
    for (auto const& child : node.children)
        Build(loaded, child, object->transform);
}

}  // namespace

bool IsPresetFile(std::string const& path) {
    std::filesystem::path const file(path);
    auto const extension = Lower(file.extension().string());
    if (extension == ".reesaber")
        return true;
    return extension == ".json" && Lower(file.parent_path().filename().string()) == "reesabers";
}

bool MakeManifest(std::string const& path, Manifest& out) {
    try {
        auto stem = std::filesystem::path(path).stem().string();
        static std::string const json =
            R"({"androidFileName":"","descriptor":{"author":"ReeSabers preset","objectName":"","description":"ReeSabers preset","coverImage":""},"config":{"hasTrail":true}})";
        ReadFromString(json, out);
        out.descriptor.objectName = stem;
        return true;
    } catch (std::exception const& e) {
        logger.warn("skipping preset {}: {}", path, e.what());
        return false;
    }
}

UnityEngine::Texture2D* Loaded::Texture(std::string const& name) {
    if (auto it = textures.find(name); it != textures.end())
        return it->second;
    UnityEngine::Texture2D* texture = nullptr;
    auto data = preset.textures.find(name);
    if (data == preset.textures.end()) {
        // .reesaber textures may be referenced without their extension
        for (auto it = preset.textures.begin(); it != preset.textures.end(); it++) {
            if (std::filesystem::path(it->first).stem().string() == std::filesystem::path(name).stem().string()) {
                data = it;
                break;
            }
        }
    }
    if (data != preset.textures.end() && !data->second.empty()) {
        texture = UnityEngine::Texture2D::New_ctor(2, 2, UnityEngine::TextureFormat::RGBA32, true);
        auto bytes = ArrayW<uint8_t>(data->second.size());
        std::copy(data->second.begin(), data->second.end(), bytes.begin());
        if (UnityEngine::ImageConversion::LoadImage(texture, bytes, true)) {
            texture->name = name;
            Keep(texture);
        } else {
            logger.warn("could not decode preset texture {}", name);
            UnityEngine::Object::Destroy(texture);
            texture = nullptr;
        }
    } else
        logger.warn("preset texture {} not found", name);
    textures[name] = texture;
    return texture;
}

Loaded::~Loaded() {
    for (auto& [_, mesh] : meshes) {
        if (mesh)
            UnityEngine::Object::Destroy(mesh);
    }
    for (auto& [_, material] : materials) {
        if (material)
            UnityEngine::Object::Destroy(material);
    }
    for (auto material : trailMaterials) {
        if (material)
            UnityEngine::Object::Destroy(material);
    }
    for (auto& [_, texture] : textures) {
        if (texture)
            UnityEngine::Object::Destroy(texture);
    }
}

std::shared_ptr<Loaded> Load(std::string const& path, std::string& error) {
    auto loaded = std::make_shared<Loaded>();
    loaded->file = path;
    std::string json;
    std::map<std::string, std::string> zipTextures;
    if (Lower(std::filesystem::path(path).extension().string()) == ".reesaber") {
        for (auto const& name : ListZipFiles(path)) {
            auto lower = Lower(name);
            if (lower.ends_with(".json") && json.empty())
                json = ReadFileFromZip(path, name);
            else if (lower.ends_with(".png") || lower.ends_with(".jpg") || lower.ends_with(".jpeg"))
                zipTextures[std::filesystem::path(name).filename().string()] = ReadFileFromZip(path, name);
        }
    } else {
        std::ifstream in(path, std::ios::binary);
        std::stringstream buffer;
        buffer << in.rdbuf();
        json = buffer.str();
    }
    if (json.empty()) {
        error = "no preset JSON found";
        return nullptr;
    }
    if (!ParsePreset(json, loaded->preset, error))
        return nullptr;
    for (auto& [name, data] : zipTextures)
        loaded->preset.textures.emplace(name, std::move(data));
    for (auto const& module : loaded->preset.skipped)
        logger.info("preset {}: {} is not supported and is not drawn", path, module);
    return loaded;
}

UnityEngine::GameObject* BuildSaber(Loaded& loaded) {
    auto root = UnityEngine::GameObject::New_ctor("ReeSaber");
    auto container = UnityEngine::GameObject::New_ctor("Preset")->transform;
    container->SetParent(root->transform, false);
    Apply(container, loaded.preset.root);
    for (auto const& module : loaded.preset.modules)
        Build(loaded, module, container);
    return root;
}

void MakeTrails(Loaded& loaded, bool left, std::vector<CustomModels::Trail>& out) {
    int id = 0;
    for (auto const& placement : CollectTrails(loaded.preset)) {
        CustomModels::TrailInfo info;
        info.trailId = id++;
        if (placement.color.useFixed) {
            info.colorType = 2;
            info.trailColor = ToColor(placement.color.fixed);
            info.multiplierColor = UnityEngine::Color::get_white();
        } else {
            info.colorType = left ? 0 : 1;
            info.trailColor = UnityEngine::Color::get_white();
            info.multiplierColor = ToColor(placement.color.tint);
        }
        // the trail duration is settings.Length() * length / 45 seconds
        info.length = std::max(1, static_cast<int>(std::lround(placement.length * 45)));
        info.whiteStep = 0;

        UnityEngine::Material* material = GetDefaultTrailMaterial();
        if (!placement.texture.empty()) {
            if (auto texture = loaded.Texture(placement.texture)) {
                material = UnityEngine::Material::New_ctor(material);
                material->mainTexture = texture;
                Keep(material);
            }
        }
        loaded.trailMaterials.push_back(material);
        out.push_back({info, material, {placement.top.x, placement.top.y, placement.top.z},
                       {placement.bottom.x, placement.bottom.y, placement.bottom.z}});
    }
}

}  // namespace CustomModels::Ree
