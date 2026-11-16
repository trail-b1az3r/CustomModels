# Custom Models

The continuation of the popular mod Qosmetics for Beat Saber 1.40+. Allows the selection of user-created custom models for sabers, notes, and walls, along with small tweaks such as scale and trail length.

## How to install and use

The mod can be installed through MBF on available versions. QMOD files can also be downloaded directly from the releases tab. Unlike Qosmetics, all the features are contained in the single mod, with no additional modules needing to be downloaded.

No custom models are available by default, but can instead be downloaded from the Qosmetics discord server ([invite link](https://discord.gg/JNuFC7XMTk)). `.whacker`, `.box`, and `.cyoob` files are currently supported, as are PC `.saber`/`.bloq`/`.pixie` models (converted automatically) and ReeSabers presets (`.reesaber`, or preset `.json`), along with the legacy formats `.qsaber`, `.qwall`, and `.qbloq`. **All of those files can be uploaded directly into MBF after installing the mod**, or can be manually placed into the following locations:

| File extension                | Folder                                                             |
| ----------------------------- | ------------------------------------------------------------------ |
| `.whacker`                    | `/sdcard/ModData/com.beatgames.beatsaber/Mods/CustomModels/Sabers` |
| `.saber`                      | `/sdcard/ModData/com.beatgames.beatsaber/Mods/CustomModels/Sabers` |
| `.bloq`, `.pixie`             | `/sdcard/ModData/com.beatgames.beatsaber/Mods/CustomModels/Notes`  |
| `.reesaber`, preset `.json`   | `/sdcard/ModData/com.beatgames.beatsaber/Mods/CustomModels/ReeSabers` |
| `.box`                        | `/sdcard/ModData/com.beatgames.beatsaber/Mods/CustomModels/Walls`  |
| `.cyoob`                      | `/sdcard/ModData/com.beatgames.beatsaber/Mods/CustomModels/Notes`  |
| `.qsaber`, `.qwall`, `.qbloq` | `/sdcard/ModData/com.beatgames.beatsaber/Mods/CustomModels/Legacy` |
| `.zip`                        | `/sdcard/ModData/com.beatgames.beatsaber/Mods/CustomModels/Zips`   |

(Due to conflicts with custom songs, zip files cannot be uploaded into MBF, but can still be placed into the folder manually if desired.)

### Trails

The **Trail** tab (for both Ingame and Menu) lists every saber, so any saber's trail can be used with any other saber. If a model has no trail of its own, the default trail is used, so picking a trail always shows one. Trails on PC sabers are found from their trail start and end points and use the game's trail material.

The old `.weeeeeeeeeeeeeeeeeeeee` trail packages are gone: they are deleted at startup, and a selection that pointed at one now points at its saber.

### PC model conversion

- PC models (`.saber`, `.bloq`, `.pixie`) are converted in the background after the game starts, with the vendored Vivify Quest converter (0.15.26). `.bloq`/`.pixie` always go to `Notes` and `.saber` to `Sabers`, wherever the source was placed. Converted models that an older version left in the wrong folder are moved where they are listed.
- **Converted models also work in the original CustomModels.** The converted bundle itself is rewritten so it needs nothing from this fork: the prefab is renamed to the name the original loads (`_CustomSaber`/`_CustomBloq`), PC note parts are renamed (`NoteLeft` → `LeftArrow`, …), and block-compressed (DXT/BC) textures are decoded to RGBA32 (at most 512 px). A note whose parts are not all directly on its root is marked so the original skips it instead of crashing. Models converted by earlier versions are upgraded the same way on the next launch.
- The PC source is kept in `CustomModels/Originals`. When the converter is updated, kept originals are converted again (replacing their earlier output), and files that failed before (`*.failed`) are retried.
- A file that fails to convert is renamed to `*.failed`; if the game closes during a conversion, that file is set aside on the next launch. **Convert All PC Models** retries `*.failed` files.
- **Unity 6 assets:** Unity 6 writes asset bundles in archive format 8; the game's Unity 2021 runtime reads format 7. Converted models, and Quest models built with Unity 6, are rewritten as format 7 (the layout is otherwise identical). This is untested on a headset with a real Unity 6 model.
- Model bundles are unpacked once into `CustomModels/Cache` and loaded from there, which keeps memory use low. The folder is cleaned automatically and can be deleted at any time.

On a PC, `tools/pc2quest` does the same conversion to a `.whacker`/`.cyoob` file (build it from `tests/` with CMake; it needs libzip): `pc2quest -o out/ "My Saber.saber" "My Notes.bloq"`.

### ReeSabers presets

ReeSabers presets (`.reesaber`, or the preset `.json` in the `ReeSabers` folder) appear in the Saber and Trail lists. Supported: blades (`blur-saber`, with their shape, length and colour tint), trails (`simple-trail`: length, width, position, colour and texture), groups, clones and the vanilla saber. Sparks are not drawn, dynamic joints are rigid, and ReeSabers' motion blur and lighting have no equivalent here: blades use the game's glowing trail material in the saber colour.

After uploading model files, they can be selected and tweaked through the "Custom Models" mod tab, located directly to the left of the main menu.
