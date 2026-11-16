#pragma once

// Makes a converted PC model bundle loadable by the original CustomModels mod
// (Metalit/CustomModels), not only by this one.
//
// The Vivify converter makes a PC bundle loadable on Quest, but three things
// in it are still PC-shaped, and this fork works around them at load time.
// The original mod does not, so a converted model would fail there:
//
//   1. Prefab name. The original loads `_Whacker`/`_Cyoob`, or
//      `_CustomSaber`/`_CustomBloq` for a model marked legacy. A PC note is
//      `_CustomNote`. The AssetBundle's container entry (what LoadAsset looks
//      up) and the root GameObject are renamed.
//   2. Note part names. A legacy note must have LeftArrow/RightArrow/LeftDot/
//      RightDot directly under its root; a PC note calls them NoteLeft/
//      NoteRight/NoteDotLeft/NoteDotRight. Those GameObjects are renamed.
//   3. Textures. PC textures are BC/DXT, which the Quest GPU cannot sample.
//      They are decoded to RGBA32 (downscaled, with a fresh mip chain) and
//      stored inline in the bundle.
//
// The pass works on the bundle file itself, so the result is an ordinary
// Quest model file: it needs nothing from this fork to load.
//
// Free of Unity/il2cpp so it can run off the main thread and on a host.

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace CustomModels::Compat {

    // Bumped when the pass changes what it writes; converted models carry the
    // revision they were made with (config "questCompat") and are upgraded.
    inline constexpr int kRevision = 1;

    struct Options {
        // Name the root prefab should have (e.g. "_CustomSaber", "_CustomBloq").
        // Empty leaves it alone. The prefab is found by these candidate names
        // (lowercase stems), or as the bundle's only prefab.
        std::string rootPrefabName;
        std::vector<std::string> rootPrefabCandidates;
        // GameObject renames, exact name -> new name.
        std::map<std::string, std::string> gameObjectRenames;
        // Class IDs the renames apply to (GameObject = 1). Tests point this at
        // other named classes, since the edit is driven by the type tree.
        std::vector<int32_t> renameClassIDs = {1};
        // Decode block-compressed textures to RGBA32.
        bool decodeTextures = true;
        // Largest side of a decoded texture. RGBA32 is 4-8x the size of BC,
        // so this keeps texture-heavy models within a headset's memory.
        int maxTextureSize = 512;
    };

    struct Result {
        bool ok = false;
        std::string message;
        int texturesDecoded = 0;
        int texturesSkipped = 0;
        int gameObjectsRenamed = 0;
        int containerEntriesRenamed = 0;
        // names from gameObjectRenames that were looked for but not found
        std::vector<std::string> missing;
        // The root prefab was identified, and every renamed part (by its new
        // name) is a direct child of it. The original mod's legacy note path
        // dereferences Find(name) on the root without a null check, so a note
        // is only marked legacy for it when this holds.
        bool rootFound = false;
        bool partsOnRoot = false;
        // the archive was Unity 6's format 8 and was written as format 7
        bool archiveDowngraded = false;
    };

    // Rewrites the UnityFS bundle at `path` in place (through a temporary
    // file). On failure the original file is left untouched.
    Result MakeQuestCompatible(std::string const& path, Options const& options);

    // Unity 6 (and 2022+) write UnityFS format 8, which Beat Saber's Unity
    // 2021 runtime may refuse; the layout written here is the same in format
    // 7. Rewrites the archive at `path` as format 7 if it is format 8, without
    // touching its contents. Returns whether it did.
    bool NormalizeArchive(std::string const& path, std::string& message);

    // The options that make a converted PC model of the given kind load in
    // the original mod. kind: "saber" or "note".
    Options OptionsForOriginalMod(std::string const& kind);
}
