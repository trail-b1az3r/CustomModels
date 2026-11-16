// Host tool: runs the same bundle conversion the mod runs on the headset.
//   convert_bundle SOURCE DEST
#include "VivifyBundleConvert.hpp"

#include <cstdio>

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s SOURCE DEST\n", argv[0]);
        return 2;
    }
    Vivify::BundleConvert::ShaderConversionOptions options;
    options.geometryRightEyeCopy = true;  // matches src/converter.cpp
    auto result = Vivify::BundleConvert::ConvertShadersToGles(argv[1], argv[2], options);
    std::printf("%s: %s (%d/%d shaders, %d refused)\n", std::string(Vivify::BundleConvert::StatusText(result.status)).c_str(),
                result.message.c_str(), result.shadersTranslated, result.shadersSeen, result.shadersRefused);
    for (auto const& refusal : result.refusals)
        std::printf("  refused: %s\n", refusal.c_str());
    for (auto const& refusal : result.variantRefusals)
        std::printf("  variant: %s\n", refusal.c_str());
    return result.ok() ? 0 : 1;
}
