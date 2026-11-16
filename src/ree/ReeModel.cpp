#include "ree/ReeModel.hpp"

#include "beatsaber-hook/shared/rapidjson/include/rapidjson/document.h"

#include <algorithm>
#include <cmath>

namespace CustomModels::Ree {
namespace {

using Value = rapidjson::Value;

Value const* Member(Value const& object, char const* name) {
    if (!object.IsObject())
        return nullptr;
    auto it = object.FindMember(name);
    return it == object.MemberEnd() ? nullptr : &it->value;
}

float Number(Value const& object, char const* name, float fallback) {
    auto value = Member(object, name);
    return value && value->IsNumber() ? value->GetFloat() : fallback;
}

int Integer(Value const& object, char const* name, int fallback) {
    auto value = Member(object, name);
    return value && value->IsNumber() ? static_cast<int>(value->GetDouble()) : fallback;
}

bool Boolean(Value const& object, char const* name, bool fallback) {
    auto value = Member(object, name);
    return value && value->IsBool() ? value->GetBool() : fallback;
}

std::string String(Value const& object, char const* name) {
    auto value = Member(object, name);
    return value && value->IsString() ? std::string(value->GetString(), value->GetStringLength()) : "";
}

Vec3 ReadVec3(Value const* value, Vec3 fallback) {
    if (!value)
        return fallback;
    return {Number(*value, "x", fallback.x), Number(*value, "y", fallback.y), Number(*value, "z", fallback.z)};
}

Color4 ReadColor(Value const* value) {
    if (!value)
        return {};
    return {Number(*value, "r", 1), Number(*value, "g", 1), Number(*value, "b", 1), Number(*value, "a", 1)};
}

Transform ReadTransform(Value const* value) {
    Transform transform;
    if (!value)
        return transform;
    transform.position = ReadVec3(Member(*value, "Position"), {});
    transform.rotation = ReadVec3(Member(*value, "Rotation"), {});
    transform.scale = ReadVec3(Member(*value, "Scale"), {1, 1, 1});
    return transform;
}

Curve ReadCurve(Value const* value) {
    Curve curve;
    if (!value)
        return curve;
    curve.interpolation = Integer(*value, "interpolationType", 0);
    if (auto points = Member(*value, "controlPoints"); points && points->IsArray()) {
        for (auto const& point : points->GetArray()) {
            if (auto v = Member(point, "value"); v && v->IsNumber())
                curve.points.emplace_back(Number(point, "time", 0), v->GetFloat());
        }
    }
    std::sort(curve.points.begin(), curve.points.end());
    return curve;
}

// first control point of a mapping's colour and alpha curves
Color4 MappingTint(Value const* mappings) {
    Color4 tint;
    if (!mappings)
        return tint;
    if (auto colors = Member(*mappings, "colorOverValue")) {
        if (auto points = Member(*colors, "controlPoints"); points && points->IsArray() && !points->Empty())
            tint = ReadColor(Member((*points)[0], "value"));
    }
    if (auto alphas = Member(*mappings, "alphaOverValue")) {
        if (auto points = Member(*alphas, "controlPoints"); points && points->IsArray() && !points->Empty())
            tint.a *= Number((*points)[0], "value", 1);
    }
    return tint;
}

ColorChoice ReadColorChoice(Value const& config, Color4 tint) {
    ColorChoice choice;
    choice.tint = tint;
    if (Boolean(config, "ForceColorOverride", false)) {
        if (auto override = Member(config, "ColorOverride")) {
            choice.useFixed = true;
            choice.fixed = FromHsv(Number(*override, "hue", 0), Number(*override, "saturation", 1), Number(*override, "value", 1));
            choice.fixed.r *= tint.r;
            choice.fixed.g *= tint.g;
            choice.fixed.b *= tint.b;
            choice.fixed.a = tint.a;
        }
    }
    return choice;
}

std::string TextureName(std::string const& id) {
    return id == "None" ? "" : id;
}

Node ReadNode(Value const& module, Preset& preset) {
    Node node;
    node.module = String(module, "ModuleId");
    Value const empty(rapidjson::kObjectType);
    auto configValue = Member(module, "Config");
    Value const& config = configValue && configValue->IsObject() ? *configValue : empty;
    node.name = String(config, "Name");
    node.enabled = Boolean(config, "Enabled", true);
    node.transform = ReadTransform(Member(config, "LocalTransform"));

    if (node.module == "reezonate.blur-saber") {
        node.kind = Kind::Blade;
        if (auto mesh = Member(config, "MeshSettings")) {
            node.blade.zFrom = Number(*mesh, "zOffsetFrom", node.blade.zFrom);
            node.blade.zTo = Number(*mesh, "zOffsetTo", node.blade.zTo);
            node.blade.radius = Number(*mesh, "radius", node.blade.radius);
            node.blade.profile = ReadCurve(Member(*mesh, "saberProfile"));
            node.blade.startCap = Boolean(*mesh, "startCap", true);
            node.blade.endCap = Boolean(*mesh, "endCap", true);
            node.blade.verticalResolution = std::clamp(Integer(*mesh, "verticalResolution", 20), 1, 256);
            node.blade.horizontalResolution = std::clamp(Integer(*mesh, "horizontalResolution", 10), 3, 64);
        }
        Color4 tint;
        if (auto material = Member(config, "MaterialSettings"))
            if (auto mask = Member(*material, "maskSettings"))
                tint = MappingTint(Member(*mask, "bladeMappings"));
        node.color = ReadColorChoice(config, tint);
        if (auto textures = Member(config, "TexturesSettings"))
            node.blade.texture = TextureName(String(*textures, "mainTextureId"));
    } else if (node.module == "reezonate.simple-trail") {
        node.kind = Kind::Trail;
        if (auto mesh = Member(config, "MeshSettings"))
            node.trail.length = Number(*mesh, "TrailLength", node.trail.length);
        Color4 tint;
        if (auto material = Member(config, "MaterialSettings")) {
            node.trail.width = Number(*material, "width", node.trail.width);
            node.trail.offset = Number(*material, "offset", node.trail.offset);
            if (auto general = Member(*material, "generalSettings"))
                node.trail.texture = TextureName(String(*general, "customTextureId"));
            if (auto mask = Member(*material, "maskSettings"))
                tint = MappingTint(Member(*mask, "lengthMappings"));
        }
        node.color = ReadColorChoice(config, tint);
    } else if (node.module == "reezonate.empty") {
        node.kind = Kind::Group;
    } else if (node.module == "reezonate.vanilla-saber") {
        node.kind = Kind::VanillaSaber;
    } else if (node.module == "reezonate.clone") {
        node.kind = Kind::Clone;
        if (auto reference = Member(config, "Reference"))
            node.cloneOf = String(*reference, "Absolute");
    } else {
        node.kind = Kind::Skipped;
        preset.skipped.push_back(node.module);
    }

    if (auto children = Member(module, "Children"); children && children->IsArray()) {
        for (auto const& child : children->GetArray())
            node.children.push_back(ReadNode(child, preset));
    }
    return node;
}

Node const* FindByPath(std::vector<Node> const& modules, std::string const& path) {
    std::vector<Node> const* level = &modules;
    Node const* found = nullptr;
    size_t start = 0;
    while (start <= path.size()) {
        auto stop = path.find('/', start);
        auto part = path.substr(start, stop == std::string::npos ? std::string::npos : stop - start);
        if (part.empty() || part.find_first_not_of("0123456789") != std::string::npos)
            return nullptr;
        size_t const index = std::stoul(part);
        if (index >= level->size())
            return nullptr;
        found = &(*level)[index];
        level = &found->children;
        if (stop == std::string::npos)
            break;
        start = stop + 1;
    }
    return found;
}

// A clone becomes a group holding a copy of what it references. Copies are
// resolved from the parsed tree, so a clone of a clone (or of an ancestor)
// stops after a few levels instead of recursing forever.
void ResolveClones(std::vector<Node>& nodes, std::vector<Node> const& modules, int depth) {
    for (auto& node : nodes) {
        if (node.kind == Kind::Clone) {
            node.kind = Kind::Group;
            if (depth < 4) {
                if (auto target = FindByPath(modules, node.cloneOf)) {
                    Node copy = *target;
                    copy.transform = {};
                    node.children.push_back(std::move(copy));
                }
            }
        }
        ResolveClones(node.children, modules, depth + 1);
    }
}

// ---- transforms ----

struct Matrix {
    float m[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};  // rows, last column = translation

    Vec3 Apply(Vec3 v) const {
        return {m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z + m[0][3], m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z + m[1][3],
                m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z + m[2][3]};
    }
    Matrix operator*(Matrix const& o) const {
        Matrix r;
        for (int i = 0; i < 3; i++) {
            for (int j = 0; j < 4; j++) {
                r.m[i][j] = m[i][0] * o.m[0][j] + m[i][1] * o.m[1][j] + m[i][2] * o.m[2][j] + (j == 3 ? m[i][3] : 0);
            }
        }
        return r;
    }
};

Matrix FromTransform(Transform const& t) {
    constexpr float toRadians = 3.14159265358979f / 180;
    float const cx = std::cos(t.rotation.x * toRadians), sx = std::sin(t.rotation.x * toRadians);
    float const cy = std::cos(t.rotation.y * toRadians), sy = std::sin(t.rotation.y * toRadians);
    float const cz = std::cos(t.rotation.z * toRadians), sz = std::sin(t.rotation.z * toRadians);
    // Unity applies Z, then X, then Y: R = Ry * Rx * Rz
    float const r[3][3] = {
        {cy * cz + sy * sx * sz, -cy * sz + sy * sx * cz, sy * cx},
        {cx * sz, cx * cz, -sx},
        {-sy * cz + cy * sx * sz, sy * sz + cy * sx * cz, cy * cx},
    };
    Matrix out;
    float const s[3] = {t.scale.x, t.scale.y, t.scale.z};
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++)
            out.m[i][j] = r[i][j] * s[j];
    }
    out.m[0][3] = t.position.x;
    out.m[1][3] = t.position.y;
    out.m[2][3] = t.position.z;
    return out;
}

void CollectTrails(Node const& node, Matrix const& parent, std::vector<TrailPlacement>& out) {
    if (!node.enabled)
        return;
    Matrix const world = parent * FromTransform(node.transform);
    if (node.kind == Kind::Trail) {
        TrailPlacement placement;
        placement.top = world.Apply({0, 0, node.trail.offset});
        placement.bottom = world.Apply({0, 0, node.trail.offset - node.trail.width});
        placement.length = node.trail.length;
        placement.color = node.color;
        placement.texture = node.trail.texture;
        out.push_back(placement);
    }
    for (auto const& child : node.children)
        CollectTrails(child, world, out);
}

}  // namespace

float Curve::Evaluate(float time, float fallback) const {
    if (points.empty())
        return fallback;
    if (time <= points.front().first)
        return points.front().second;
    if (time >= points.back().first)
        return points.back().second;
    for (size_t i = 1; i < points.size(); i++) {
        auto const& [t1, v1] = points[i];
        if (time > t1)
            continue;
        auto const& [t0, v0] = points[i - 1];
        if (interpolation == 2)
            return v0;
        float f = t1 > t0 ? (time - t0) / (t1 - t0) : 1;
        if (interpolation == 1)
            f = f * f * (3 - 2 * f);
        return v0 + (v1 - v0) * f;
    }
    return points.back().second;
}

Color4 FromHsv(float hue, float saturation, float value) {
    hue = hue - std::floor(hue);
    float const h = hue * 6;
    int const sector = static_cast<int>(h) % 6;
    float const f = h - std::floor(h);
    float const p = value * (1 - saturation), q = value * (1 - saturation * f), t = value * (1 - saturation * (1 - f));
    switch (sector) {
        case 0: return {value, t, p, 1};
        case 1: return {q, value, p, 1};
        case 2: return {p, value, t, 1};
        case 3: return {p, q, value, 1};
        case 4: return {t, p, value, 1};
        default: return {value, p, q, 1};
    }
}

std::string Base64Decode(std::string const& text) {
    auto decode = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+' || c == '-') return 62;
        if (c == '/' || c == '_') return 63;
        return -1;
    };
    std::string out;
    out.reserve(text.size() * 3 / 4);
    uint32_t buffer = 0;
    int bits = 0;
    // a data URL prefix ("data:image/png;base64,") is skipped
    size_t start = text.rfind("base64,");
    start = start == std::string::npos ? 0 : start + 7;
    for (size_t i = start; i < text.size(); i++) {
        int const v = decode(text[i]);
        if (v < 0)
            continue;
        buffer = (buffer << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((buffer >> bits) & 0xFF));
        }
    }
    return out;
}

bool ParsePreset(std::string const& json, Preset& out, std::string& error) {
    rapidjson::Document document;
    document.Parse(json.data(), json.size());
    if (document.HasParseError() || !document.IsObject()) {
        error = "not a valid preset JSON document";
        return false;
    }
    auto modules = Member(document, "Modules");
    if (!modules || !modules->IsArray()) {
        error = "preset has no Modules (is this a ReeSabers preset?)";
        return false;
    }
    out.modVersion = String(document, "ModVersion");
    out.root = ReadTransform(Member(document, "LocalTransform"));
    for (auto const& module : modules->GetArray())
        out.modules.push_back(ReadNode(module, out));
    auto const parsed = out.modules;
    ResolveClones(out.modules, parsed, 0);

    if (auto assets = Member(document, "BinaryAssets")) {
        if (auto textures = Member(*assets, "Textures"); textures && textures->IsArray()) {
            for (auto const& texture : textures->GetArray()) {
                auto name = String(texture, "AssetName");
                auto data = String(texture, "Data");
                if (!name.empty() && !data.empty())
                    out.textures[name] = Base64Decode(data);
            }
        }
    }
    return true;
}

Mesh BuildBladeMesh(Blade const& blade) {
    Mesh mesh;
    int const rings = blade.verticalResolution + 1;
    int const sides = blade.horizontalResolution;
    constexpr float tau = 6.28318530718f;

    for (int i = 0; i < rings; i++) {
        float const t = static_cast<float>(i) / blade.verticalResolution;
        float const z = blade.zFrom + (blade.zTo - blade.zFrom) * t;
        float const r = blade.radius * std::max(0.f, blade.profile.Evaluate(t, 1));
        // the seam vertex is duplicated so the texture wraps cleanly
        for (int j = 0; j <= sides; j++) {
            float const a = tau * j / sides;
            mesh.vertices.push_back({r * std::cos(a), r * std::sin(a), z});
            mesh.uvs.push_back(static_cast<float>(j) / sides);
            mesh.uvs.push_back(t);
        }
    }
    int const stride = sides + 1;
    for (int i = 0; i < blade.verticalResolution; i++) {
        for (int j = 0; j < sides; j++) {
            int const a = i * stride + j, b = a + 1, c = a + stride, d = c + 1;
            // outward-facing, Unity's clockwise winding
            mesh.triangles.insert(mesh.triangles.end(), {a, c, b, b, c, d});
        }
    }
    auto cap = [&](int ring, bool start) {
        float const z = ring == 0 ? blade.zFrom : blade.zTo;
        int const center = static_cast<int>(mesh.vertices.size());
        mesh.vertices.push_back({0, 0, z});
        mesh.uvs.push_back(0.5f);
        mesh.uvs.push_back(ring == 0 ? 0.f : 1.f);
        for (int j = 0; j < sides; j++) {
            int const a = ring * stride + j, b = a + 1;
            if (start)
                mesh.triangles.insert(mesh.triangles.end(), {center, b, a});
            else
                mesh.triangles.insert(mesh.triangles.end(), {center, a, b});
        }
    };
    if (blade.startCap)
        cap(0, true);
    if (blade.endCap)
        cap(blade.verticalResolution, false);
    return mesh;
}

std::vector<TrailPlacement> CollectTrails(Preset const& preset) {
    std::vector<TrailPlacement> out;
    Matrix const root = FromTransform(preset.root);
    for (auto const& module : preset.modules)
        CollectTrails(module, root, out);
    return out;
}

}  // namespace CustomModels::Ree
