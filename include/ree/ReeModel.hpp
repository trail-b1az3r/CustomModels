#pragma once

// ReeSabers presets (ReeSabers 0.3.x: preset JSON, or a .reesaber zip holding
// preset.json and textures/) turned into data this mod can build sabers from.
//
// A preset is a tree of modules. Supported:
//   reezonate.blur-saber    a blade: a lathed mesh along the saber (+Z) whose
//                           radius follows the preset's profile curve
//   reezonate.simple-trail  a trail between two points along the saber
//   reezonate.empty         a group, for its transform and children
//   reezonate.vanilla-saber the game's own saber model
//   reezonate.clone         another module drawn again at the clone's transform
// Skipped, with their children kept: reezonate.sparks-vfx (a particle effect)
// and reezonate.dynamic-joint (physics; its children are kept rigid).
//
// ReeSabers' motion blur, fresnel/environment lighting and drivers have no
// equivalent here; blades use the saber colour times the preset's tint.
//
// Free of Unity so it can be tested on a host.

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace CustomModels::Ree {

    struct Vec3 {
        float x = 0, y = 0, z = 0;
    };

    struct Color4 {
        float r = 1, g = 1, b = 1, a = 1;
    };

    struct Transform {
        Vec3 position;
        Vec3 rotation;  // Euler degrees, Unity order (Z, X, Y)
        Vec3 scale = {1, 1, 1};
    };

    struct Curve {
        // 0 linear, 1 smooth, 2 stepped
        int interpolation = 0;
        std::vector<std::pair<float, float>> points;
        float Evaluate(float time, float fallback = 1) const;
    };

    // Which colour a part takes: the saber's colour times `tint`, or `fixed`.
    struct ColorChoice {
        bool useFixed = false;
        Color4 fixed;
        Color4 tint;
    };

    struct Blade {
        float zFrom = -0.17f;
        float zTo = 1;
        float radius = 0.012f;
        Curve profile;
        bool startCap = true;
        bool endCap = true;
        int verticalResolution = 20;
        int horizontalResolution = 10;
        std::string texture;
    };

    struct Trail {
        float length = 0.35f;  // seconds
        float width = 0.3f;    // along the saber, down from `offset`
        float offset = 1;      // along the saber
        std::string texture;
    };

    enum class Kind { Blade, Trail, Group, VanillaSaber, Clone, Skipped };

    struct Node {
        Kind kind = Kind::Group;
        std::string module;
        std::string name;
        bool enabled = true;
        Transform transform;
        ColorChoice color;
        Blade blade;
        Trail trail;
        std::vector<Node> children;
        std::string cloneOf;  // reezonate.clone: index path ("0", "2/1")
    };

    struct Preset {
        std::string modVersion;
        Transform root;
        std::vector<Node> modules;
        // texture name -> encoded image (PNG/JPG)
        std::map<std::string, std::string> textures;
        std::vector<std::string> skipped;  // module ids that are not drawn
    };

    // Parses preset JSON. `textures` adds images found outside the JSON (the
    // textures/ folder of a .reesaber).
    bool ParsePreset(std::string const& json, Preset& out, std::string& error);

    struct Mesh {
        std::vector<Vec3> vertices;
        std::vector<float> uvs;  // u, v pairs
        std::vector<int> triangles;
    };

    Mesh BuildBladeMesh(Blade const& blade);

    // A trail in saber space, resolved through every transform above it.
    struct TrailPlacement {
        Vec3 top;
        Vec3 bottom;
        float length = 0.35f;
        ColorChoice color;
        std::string texture;
    };

    std::vector<TrailPlacement> CollectTrails(Preset const& preset);

    // A colour from ReeSabers' HSV override.
    Color4 FromHsv(float hue, float saturation, float value);

    std::string Base64Decode(std::string const& text);
}
