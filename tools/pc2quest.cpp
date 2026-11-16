// Desktop converter: PC .saber/.bloq/.pixie -> Quest .whacker/.cyoob, the
// same conversion the mod runs on the headset (Vivify shader translation, then
// the original-mod compatibility pass). The result loads in this mod and in
// the original CustomModels.
//
//   pc2quest [-o OUTPUT_DIR] MODEL.saber [MODEL.bloq ...]
//
// Built from tests/CMakeLists.txt when libzip is available.

#include "VivifyBundleConvert.hpp"
#include "compat/QuestCompat.hpp"

#include <zip.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static std::string Escape(std::string const& s) {
    std::string out;
    for (char c : s) {
        if (c == '\\' || c == '"')
            out.push_back('\\');
        if (static_cast<unsigned char>(c) >= 0x20)
            out.push_back(c);
    }
    return out;
}

static bool WriteZip(fs::path const& output, std::string const& packageJson, fs::path const& bundle) {
    int error = 0;
    auto archive = zip_open(output.string().c_str(), ZIP_CREATE | ZIP_TRUNCATE, &error);
    if (!archive)
        return false;
    auto package = zip_source_buffer(archive, packageJson.data(), packageJson.size(), 0);
    auto model = zip_source_file(archive, bundle.string().c_str(), 0, -1);
    if (!package || !model || zip_file_add(archive, "package.json", package, ZIP_FL_ENC_UTF_8) < 0) {
        zip_discard(archive);
        return false;
    }
    auto index = zip_file_add(archive, "model.bundle", model, ZIP_FL_ENC_UTF_8);
    if (index < 0) {
        zip_discard(archive);
        return false;
    }
    zip_set_file_compression(archive, index, ZIP_CM_DEFLATE, 6);
    return zip_close(archive) == 0;
}

int main(int argc, char** argv) {
    fs::path outputDir;
    std::vector<fs::path> inputs;
    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "-o" && i + 1 < argc)
            outputDir = argv[++i];
        else
            inputs.emplace_back(arg);
    }
    if (inputs.empty()) {
        std::fprintf(stderr, "usage: %s [-o OUTPUT_DIR] MODEL.saber [MODEL.bloq ...]\n", argv[0]);
        return 2;
    }

    int failures = 0;
    for (auto const& input : inputs) {
        auto extension = input.extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return std::tolower(c); });
        bool const saber = extension == ".saber";
        if (!saber && extension != ".bloq" && extension != ".pixie") {
            std::printf("%s: skipped (not .saber/.bloq/.pixie)\n", input.string().c_str());
            continue;
        }
        auto folder = outputDir.empty() ? input.parent_path() : outputDir;
        auto output = folder / (input.stem().string() + (saber ? ".whacker" : ".cyoob"));
        auto bundle = folder / (input.stem().string() + ".tmp.bundle");

        Vivify::BundleConvert::ShaderConversionOptions options;
        options.geometryRightEyeCopy = true;  // as src/converter.cpp
        auto conversion = Vivify::BundleConvert::ConvertShadersToGles(input.string(), bundle.string(), options);
        if (conversion.status == Vivify::BundleConvert::Status::AlreadyAndroid) {
            std::error_code ec;
            fs::copy_file(input, bundle, fs::copy_options::overwrite_existing, ec);
        } else if (!conversion.ok()) {
            std::printf("%s: FAILED: %s\n", input.string().c_str(), conversion.message.c_str());
            failures++;
            continue;
        }

        auto compat = CustomModels::Compat::MakeQuestCompatible(
            bundle.string(), CustomModels::Compat::OptionsForOriginalMod(saber ? "saber" : "note")
        );
        bool const legacy = compat.ok && compat.rootFound && (saber || compat.partsOnRoot);

        std::string const config =
            std::string(saber ? R"({"hasTrail":true,"keepFakeGlow":false)"
                              : R"({"hasDebris":false,"hasBomb":false,"hasSlider":false,"showArrows":false,"isMirrorable":true)") +
            ",\"isLegacy\":" + (legacy ? "true" : "false") + ",\"fromPc\":true,\"questCompat\":" +
            std::to_string(CustomModels::Compat::kRevision) + ",\"pcSource\":\"" + Escape(input.filename().string()) + "\"}";
        std::string const package = "{\n  \"androidFileName\": \"model.bundle\",\n  \"descriptor\": {\n    \"author\": \"- PC model -\",\n"
                                    "    \"objectName\": \"" + Escape(input.stem().string()) + "\",\n"
                                    "    \"description\": \"Converted from PC bundle\",\n    \"coverImage\": \"\"\n  },\n"
                                    "  \"config\": " + config + "\n}\n";

        bool const written = WriteZip(output, package, bundle);
        std::error_code ec;
        fs::remove(bundle, ec);
        if (!written) {
            std::printf("%s: FAILED: could not write %s\n", input.string().c_str(), output.string().c_str());
            failures++;
            continue;
        }
        std::printf("%s -> %s: %d/%d shaders translated; %s%s\n", input.filename().string().c_str(), output.string().c_str(),
                    conversion.shadersTranslated, conversion.shadersSeen, compat.message.c_str(),
                    legacy ? "; loads in the original CustomModels too" : "; this mod only");
    }
    return failures == 0 ? 0 : 1;
}
