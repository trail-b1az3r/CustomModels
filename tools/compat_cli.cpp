// Host tool: makes a converted bundle loadable by the original CustomModels.
//   compat_cli BUNDLE saber|note [maxTextureSize]
#include "compat/QuestCompat.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s BUNDLE saber|note [maxTextureSize]\n", argv[0]);
        return 2;
    }
    auto options = CustomModels::Compat::OptionsForOriginalMod(argv[2]);
    if (argc > 3)
        options.maxTextureSize = std::atoi(argv[3]);
    // test hook: RENAME=from:to,CLASSES=213 (applies renames to another class)
    if (auto renames = std::getenv("RENAME")) {
        std::string spec = renames;
        auto colon = spec.find(':');
        options.gameObjectRenames[spec.substr(0, colon)] = spec.substr(colon + 1);
    }
    if (auto classes = std::getenv("CLASSES"))
        options.renameClassIDs = {std::atoi(classes)};
    auto result = CustomModels::Compat::MakeQuestCompatible(argv[1], options);
    std::printf("%s: %s\n", result.ok ? "ok" : "FAILED", result.message.c_str());
    for (auto const& name : result.missing)
        std::printf("missing: %s\n", name.c_str());
    std::printf("root found: %d, parts on root: %d\n", result.rootFound, result.partsOnRoot);
    return result.ok ? 0 : 1;
}
