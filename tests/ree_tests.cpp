// Unit tests for the ReeSabers preset model (src/ree/ReeModel.cpp).
#include "ree/ReeModel.hpp"

#include <cmath>
#include <cstdio>
#include <string>

using namespace CustomModels::Ree;

static int failures = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);   \
            failures++;                                                \
        }                                                              \
    } while (0)

// A small preset in the ReeSabers 0.3.18 layout: a blade, a trail inside a
// rotated group, a clone of the blade, and a sparks module (not drawn).
static char const* const kPreset = R"({
  "ModVersion": "0.3.18", "Version": 1,
  "LocalTransform": {"Position": {"x": 0, "y": 0, "z": 0}, "Rotation": {"x": 0, "y": 0, "z": 0}, "Scale": {"x": 1, "y": 1, "z": 1}},
  "Modules": [
    {"ModuleId": "reezonate.blur-saber", "Version": 2, "Config": {
      "Name": "Blade", "Enabled": true,
      "MeshSettings": {"zOffsetFrom": 0, "zOffsetTo": 1, "radius": 0.02,
        "saberProfile": {"interpolationType": 0, "controlPoints": [{"time": 0, "value": 1}, {"time": 1, "value": 0.5}]},
        "startCap": true, "endCap": false, "verticalResolution": 4, "horizontalResolution": 6},
      "MaterialSettings": {"maskSettings": {"bladeMappings": {
        "colorOverValue": {"controlPoints": [{"time": 0, "value": {"r": 0.5, "g": 1, "b": 1, "a": 1}}]},
        "alphaOverValue": {"controlPoints": [{"time": 0, "value": 0.5}]}}}},
      "TexturesSettings": {"mainTextureId": "None"},
      "ForceColorOverride": false}, "Children": []},
    {"ModuleId": "reezonate.empty", "Version": 1, "Config": {
      "Name": "Flipped", "Enabled": true,
      "LocalTransform": {"Position": {"x": 0, "y": 0, "z": 0}, "Rotation": {"x": 180, "y": 0, "z": 0}, "Scale": {"x": 1, "y": 1, "z": 1}}},
     "Children": [
      {"ModuleId": "reezonate.simple-trail", "Version": 1, "Config": {
        "Name": "Trail", "Enabled": true,
        "MeshSettings": {"TrailLength": 0.2},
        "MaterialSettings": {"width": 0.25, "offset": 1, "generalSettings": {"customTextureId": "trail.png"}},
        "ForceColorOverride": true,
        "ColorOverride": {"hue": 0, "saturation": 1, "value": 1}}, "Children": []}]},
    {"ModuleId": "reezonate.clone", "Version": 1, "Config": {"Name": "Copy", "Enabled": true, "Reference": {"Absolute": "0"}}, "Children": []},
    {"ModuleId": "reezonate.sparks-vfx", "Version": 1, "Config": {"Name": "Sparks", "Enabled": true}, "Children": []}
  ],
  "BinaryAssets": {"Textures": [{"AssetName": "trail.png", "Data": "aGVsbG8="}], "Geometry": []}
})";

int main() {
    Preset preset;
    std::string error;
    CHECK(ParsePreset(kPreset, preset, error));
    CHECK(preset.modVersion == "0.3.18");
    CHECK(preset.modules.size() == 4);
    CHECK(preset.skipped.size() == 1 && preset.skipped[0] == "reezonate.sparks-vfx");
    CHECK(preset.textures.count("trail.png") == 1 && preset.textures["trail.png"] == "hello");

    auto const& blade = preset.modules[0];
    CHECK(blade.kind == Kind::Blade);
    CHECK(std::fabs(blade.color.tint.r - 0.5f) < 1e-6 && std::fabs(blade.color.tint.a - 0.5f) < 1e-6);
    CHECK(!blade.color.useFixed);

    // the clone became a group holding a copy of the blade
    auto const& clone = preset.modules[2];
    CHECK(clone.kind == Kind::Group && clone.children.size() == 1 && clone.children[0].kind == Kind::Blade);

    // blade mesh: 5 rings of 7 vertices (seam duplicated) + 1 start cap
    auto mesh = BuildBladeMesh(blade.blade);
    CHECK(mesh.vertices.size() == 5 * 7 + 1);
    CHECK(mesh.triangles.size() == (4 * 6 * 2 + 6) * 3);
    for (int index : mesh.triangles)
        CHECK(index >= 0 && index < (int) mesh.vertices.size());
    // radius follows the profile: 0.02 at the base, 0.01 at the tip
    CHECK(std::fabs(std::hypot(mesh.vertices[0].x, mesh.vertices[0].y) - 0.02f) < 1e-5);
    CHECK(std::fabs(std::hypot(mesh.vertices[4 * 7].x, mesh.vertices[4 * 7].y) - 0.01f) < 1e-5);
    CHECK(std::fabs(mesh.vertices[4 * 7].z - 1) < 1e-5);

    // the trail sits under a group rotated 180 degrees about X: +Z becomes -Z
    auto trails = CollectTrails(preset);
    CHECK(trails.size() == 1);
    if (!trails.empty()) {
        CHECK(std::fabs(trails[0].top.z + 1) < 1e-4);
        CHECK(std::fabs(trails[0].bottom.z + 0.75f) < 1e-4);
        CHECK(std::fabs(trails[0].length - 0.2f) < 1e-6);
        CHECK(trails[0].color.useFixed && trails[0].color.fixed.r == 1 && trails[0].color.fixed.g == 0);
        CHECK(trails[0].texture == "trail.png");
    }

    Curve curve;
    curve.points = {{0, 0}, {1, 2}};
    CHECK(std::fabs(curve.Evaluate(0.5f) - 1) < 1e-5);
    curve.interpolation = 2;
    CHECK(curve.Evaluate(0.5f) == 0);
    CHECK(Base64Decode("data:image/png;base64,aGk=") == "hi");

    CHECK(!ParsePreset("{\"not\": \"a preset\"}", preset, error));

    std::printf(failures ? "FAILED (%d)\n" : "ree tests: all passed\n", failures);
    return failures != 0;
}
