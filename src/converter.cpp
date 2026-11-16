#include "converter.hpp"

#include "beatsaber-hook/shared/utils/utils.h"
#include "bsml/shared/BSML/MainThreadScheduler.hpp"
#include "compat/QuestCompat.hpp"
#include "json.hpp"
#include "main.hpp"
#include "vivify/VivifyBundleConvert.hpp"
#include "zip.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace CustomModels::Converter {
namespace {

constexpr char kAndroidFileName[] = "model.bundle";
constexpr char kFailedSuffix[] = ".failed";
constexpr char kGuardName[] = ".converting";
constexpr char kRevisionName[] = ".converter-revision";
constexpr char kOriginalsFolder[] = "Originals";

std::string Lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return value;
}

std::string LowerExtension(std::filesystem::path const& path) {
    return Lower(path.extension().string());
}

// One-line summary of a conversion, built from the counters Vivify reports.
std::string Describe(Vivify::BundleConvert::ShaderConversion const& conversion) {
    std::string summary = conversion.message;
    if (summary.empty())
        summary = std::string(Vivify::BundleConvert::StatusText(conversion.status));
    if (conversion.shadersSeen > 0)
        summary += " [" + std::to_string(conversion.shadersTranslated) + " shaders, " +
                   std::to_string(conversion.texturesMarkedReadable) + " textures]";
    return summary;
}

std::string Escape(std::string const& s) {
    std::string out;
    out.reserve(s.size() + 2);
    for (char c : s) {
        if (c == '\\' || c == '"')
            out.push_back('\\');
        if (static_cast<unsigned char>(c) < 0x20)
            continue;
        out.push_back(c);
    }
    return out;
}

// package.json for a converted model. Every field the original CustomModels
// reads is present; the extra ones (fromPc, questCompat, pcSource) are
// ignored by it.
std::string MakePackageJson(std::string const& objectName, std::string const& configJson) {
    return "{\n"
           "  \"androidFileName\": \"" + std::string(kAndroidFileName) + "\",\n"
           "  \"descriptor\": {\n"
           "    \"author\": \"- PC model -\",\n"
           "    \"objectName\": \"" + Escape(objectName) + "\",\n"
           "    \"description\": \"Converted from PC bundle\",\n"
           "    \"coverImage\": \"thumbnail.png\"\n"
           "  },\n"
           "  \"config\": " + configJson + "\n"
           "}\n";
}

// legacyForOriginal: the bundle was made to load in the original mod as a
// legacy model (_CustomSaber / _CustomBloq with its parts on the root).
std::string ConfigFor(PcModelType type, bool legacyForOriginal, int compatRevision, std::string const& pcSource) {
    std::string const common = std::string(",\"isLegacy\":") + (legacyForOriginal ? "true" : "false") +
                               ",\"fromPc\":true,\"questCompat\":" + std::to_string(compatRevision) + ",\"pcSource\":\"" +
                               Escape(pcSource) + "\"}";
    switch (type) {
        case PcModelType::Saber:
            // PC trails are found at load time (see saber.cpp), and a saber
            // whose trail cannot be found falls back to the default trail.
            return R"({"hasTrail":true,"keepFakeGlow":false)" + common;
        case PcModelType::Block:
            return R"({"hasDebris":false,"hasBomb":false,"hasSlider":false,"showArrows":false,"isMirrorable":true)" + common;
        default:
            return "{}";
    }
}

std::string DefaultThumbnailPng() {
    // A 1x1 transparent PNG, used when the source bundle has no extractable thumbnail.
    static uint8_t const pngBytes[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4,
        0x89, 0x00, 0x00, 0x00, 0x0A, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x01, 0xE2, 0x21, 0xCA, 0x40, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44,
        0xAE, 0x42, 0x60, 0x82,
    };
    return std::string(reinterpret_cast<char const*>(pngBytes), sizeof(pngBytes));
}

// Choose an output stem that does not collide with an existing Quest model.
std::string UniqueStem(std::string const& stem, std::filesystem::path const& folder, std::string const& extension) {
    std::error_code ec;
    std::string candidate = stem;
    for (int i = 1; std::filesystem::exists(folder / (candidate + extension), ec); i++)
        candidate = stem + "_" + std::to_string(i);
    return candidate;
}

std::filesystem::path UniquePath(std::filesystem::path const& folder, std::filesystem::path const& name) {
    std::error_code ec;
    auto stem = name.stem().string();
    auto extension = name.extension().string();
    auto candidate = folder / name;
    for (int i = 1; std::filesystem::exists(candidate, ec); i++)
        candidate = folder / (stem + "_" + std::to_string(i) + extension);
    return candidate;
}

// Makes the converted bundle loadable by the original CustomModels as well
// (see compat/QuestCompat.hpp). Returns whether the model can be marked legacy
// for it. A failure here never fails the conversion: the bundle just stays
// the way this fork alone can load it.
bool MakeCompatible(std::filesystem::path const& bundle, PcModelType type, std::string& note) {
    auto options = Compat::OptionsForOriginalMod(type == PcModelType::Saber ? "saber" : "note");
    auto compat = Compat::MakeQuestCompatible(bundle.string(), options);
    if (!compat.ok) {
        note = "original-mod compatibility pass failed: " + compat.message;
        return false;
    }
    note = compat.message;
    bool const legacy = compat.rootFound && (type == PcModelType::Saber || compat.partsOnRoot);
    if (!legacy)
        note += type == PcModelType::Block ? "; note parts are not all on the root, so the original mod will skip it instead of loading it"
                                           : "; root prefab not identified, so the original mod will skip it";
    return legacy;
}

}  // namespace

PcModelType PcModelTypeFromExtension(std::string const& ext) {
    if (ext == ".saber") return PcModelType::Saber;
    if (ext == ".bloq") return PcModelType::Block;
    if (ext == ".pixie") return PcModelType::Block;
    return PcModelType::Unknown;
}

std::string QuestExtensionFor(PcModelType type) {
    switch (type) {
        case PcModelType::Saber: return ".whacker";
        case PcModelType::Block: return ".cyoob";
        default: return "";
    }
}

bool IsPcModelBundle(std::string const& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return false;
    char signature[8] = {};
    if (!in.read(signature, sizeof(signature))) return false;
    return std::memcmp(signature, "UnityFS\0", 8) == 0;
}

ConvertResult ConvertBundleToAndroid(std::string const& sourcePath, std::string const& destPath) {
    ConvertResult result;
    if (!IsPcModelBundle(sourcePath)) {
        result.message = "source is not a UnityFS AssetBundle";
        return result;
    }

    Vivify::BundleConvert::ShaderConversionOptions options;
    // Beat Saber on Quest draws everything through the two eye cameras, so the
    // multiview programs belong in the plain variants (the default). Leaving
    // the stereo split off is what makes converted models draw instead of
    // rendering nothing in the headset.
    options.separateStereoVariants = false;
    options.splitUnity2019 = false;
    options.singleViewOnly = false;
    // geometry-stage effects (fur, grass, wireframes) draw in both eyes
    options.geometryRightEyeCopy = true;
    // GPU-instancing variants stay translated (skipQuestUnusedVariants off):
    // the original CustomModels keeps instancing on for imported materials.

    auto conversion = Vivify::BundleConvert::ConvertShadersToGles(sourcePath, destPath, options);
    switch (conversion.status) {
        case Vivify::BundleConvert::Status::Success:
            result.ok = true;
            result.message = Describe(conversion);
            break;
        case Vivify::BundleConvert::Status::AlreadyAndroid: {
            // Copy it through: the caller wants a Quest bundle either way.
            std::error_code ec;
            std::filesystem::copy_file(sourcePath, destPath, std::filesystem::copy_options::overwrite_existing, ec);
            if (ec) {
                result.message = "bundle is already Android but could not be copied";
                return result;
            }
            result.ok = true;
            result.message = "bundle already targets Android";
            break;
        }
        default:
            result.message = Describe(conversion);
            return result;
    }

    std::error_code ec;
    auto const size = std::filesystem::file_size(destPath, ec);
    if (ec || size == 0) {
        result.ok = false;
        result.message = "converter reported success but produced no readable output bundle";
        std::filesystem::remove(destPath, ec);
        return result;
    }
    result.outputBytes = static_cast<uint64_t>(size);
    return result;
}

ConvertResult ConvertPcModelToQuest(std::string const& sourcePath, std::filesystem::path const& destFolder, PcModelType type,
                                    std::filesystem::path const& replace) {
    ConvertResult result;
    if (type == PcModelType::Unknown) {
        result.message = "unrecognised PC model extension";
        return result;
    }
    if (!IsPcModelBundle(sourcePath)) {
        result.message = "source is not a UnityFS AssetBundle";
        return result;
    }

    std::filesystem::path convertedBundle;
    std::filesystem::path temporaryQuest;
    struct TemporaryFiles {
        std::filesystem::path& bundle;
        std::filesystem::path& quest;
        ~TemporaryFiles() {
            std::error_code ec;
            if (!bundle.empty()) std::filesystem::remove(bundle, ec);
            if (!quest.empty()) std::filesystem::remove(quest, ec);
        }
    } cleanup{convertedBundle, temporaryQuest};
    try {
        std::error_code ec;
        std::filesystem::create_directories(destFolder, ec);
        if (ec) {
            result.message = "could not create destination directory: " + ec.message();
            return result;
        }

        auto const nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        convertedBundle = destFolder / (std::filesystem::path(sourcePath).stem().string() + ".converted-" + std::to_string(nonce) + ".bundle");
        result = ConvertBundleToAndroid(sourcePath, convertedBundle.string());
        if (!result.ok)
            return result;

        std::string compatNote;
        bool const legacy = MakeCompatible(convertedBundle, type, compatNote);
        logger.info("{}: {}", std::filesystem::path(sourcePath).filename().string(), compatNote);

        // Reconverting (after a converter update) replaces the earlier output
        // in place, so selections that point at it keep working.
        std::filesystem::path outputPath;
        std::string stem;
        if (!replace.empty()) {
            outputPath = replace;
            stem = replace.stem().string();
        } else {
            stem = UniqueStem(std::filesystem::path(sourcePath).stem().string(), destFolder, QuestExtensionFor(type));
            outputPath = destFolder / (stem + QuestExtensionFor(type));
        }

        std::string const pcSource = std::filesystem::path(sourcePath).filename().string();
        std::vector<std::pair<std::string, std::string>> files;
        files.emplace_back("package.json", MakePackageJson(stem, ConfigFor(type, legacy, Compat::kRevision, pcSource)));
        files.emplace_back("thumbnail.png", DefaultThumbnailPng());
        // streamed from disk: the converted bundle can be very large
        std::vector<std::pair<std::string, std::string>> diskFiles;
        diskFiles.emplace_back(kAndroidFileName, convertedBundle.string());

        temporaryQuest = outputPath.string() + ".tmp";
        std::filesystem::remove(temporaryQuest, ec);
        if (!WriteZipFile(temporaryQuest.string(), files, diskFiles)) {
            result.ok = false;
            result.message = "could not create a valid Quest model archive";
            return result;
        }
        std::filesystem::rename(temporaryQuest, outputPath, ec);
        if (ec) {
            result.ok = false;
            result.message = "could not finalize Quest model archive: " + ec.message();
            return result;
        }
        temporaryQuest.clear();

        auto const outputSize = std::filesystem::file_size(outputPath, ec);
        if (ec || outputSize == 0) {
            result.ok = false;
            result.message = "Quest model archive is empty or unreadable";
            std::filesystem::remove(outputPath, ec);
            return result;
        }

        result.ok = true;
        result.outputBytes = static_cast<uint64_t>(outputSize);
        result.message = "converted to " + outputPath.filename().string() + (legacy ? " (also loads in the original CustomModels)" : "");
    } catch (std::exception const& e) {
        result.ok = false;
        result.message = std::string("conversion failed: ") + e.what();
    }
    return result;
}

namespace {

std::filesystem::path OutputFolderFor(PcModelType type, std::filesystem::path const& directory, std::filesystem::path const& modelRoot) {
    if (modelRoot.empty())
        return directory;
    // .bloq/.pixie can end up in Sabers or Legacy (manual copies, MBF, old
    // installs). Only Notes is indexed for notes.
    return modelRoot / (type == PcModelType::Saber ? "Sabers" : "Notes");
}

// Renames a source that cannot be converted so it is not retried, and its
// cost paid again, on every launch. Retried after a converter update or by
// "Convert All".
void MarkFailed(std::filesystem::path const& path) {
    std::error_code ec;
    auto target = path.string() + kFailedSuffix;
    std::filesystem::remove(target, ec);
    std::filesystem::rename(path, target, ec);
    if (ec)
        logger.warn("could not mark {} as failed: {}", path.string(), ec.message());
}

// Keeps the PC file after a successful conversion so a later converter can
// convert it again, and so it is not lost.
void KeepOriginal(std::filesystem::path const& path, std::filesystem::path const& modelRoot) {
    std::error_code ec;
    if (modelRoot.empty()) {
        std::filesystem::remove(path, ec);
        return;
    }
    auto folder = modelRoot / kOriginalsFolder;
    std::filesystem::create_directories(folder, ec);
    // an earlier copy of the same file is replaced, not duplicated
    auto target = folder / path.filename();
    std::filesystem::remove(target, ec);
    std::filesystem::rename(path, target, ec);
    if (ec) {
        // different filesystem or similar: copying is fine, losing it is not
        ec.clear();
        std::filesystem::copy_file(path, target, std::filesystem::copy_options::overwrite_existing, ec);
        if (!ec)
            std::filesystem::remove(path, ec);
    }
}

void WriteGuard(std::filesystem::path const& modelRoot, std::filesystem::path const& source) {
    if (modelRoot.empty())
        return;
    std::ofstream out(modelRoot / kGuardName, std::ios::trunc);
    out << source.string();
}

void ClearGuard(std::filesystem::path const& modelRoot) {
    if (modelRoot.empty())
        return;
    std::error_code ec;
    std::filesystem::remove(modelRoot / kGuardName, ec);
}

void RestoreFailed(std::filesystem::path const& directory) {
    std::error_code ec;
    if (!std::filesystem::is_directory(directory, ec))
        return;
    std::vector<std::filesystem::path> failed;
    for (std::filesystem::recursive_directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec) && LowerExtension(it->path()) == kFailedSuffix)
            failed.emplace_back(it->path());
    }
    for (auto const& path : failed) {
        auto original = path;
        original.replace_extension();
        std::error_code renameError;
        if (!std::filesystem::exists(original, renameError))
            std::filesystem::rename(path, original, renameError);
    }
}

// Converted models found in a folder that is not indexed for their type (an
// older build wrote a .cyoob next to a .bloq in Sabers or Legacy, and deleted
// the .bloq). Move them where they are listed.
int RelocateStrayModels(std::filesystem::path const& modelRoot) {
    static std::map<std::string, std::string> const homes = {{".whacker", "Sabers"}, {".cyoob", "Notes"}, {".box", "Walls"}};
    int moved = 0;
    for (auto const& folder : {"Sabers", "Notes", "Walls", "Legacy"}) {
        std::error_code ec;
        auto directory = modelRoot / folder;
        if (!std::filesystem::is_directory(directory, ec))
            continue;
        std::vector<std::filesystem::path> stray;
        for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code typeError;
            if (!it->is_regular_file(typeError))
                continue;
            auto home = homes.find(LowerExtension(it->path()));
            if (home != homes.end() && home->second != folder)
                stray.emplace_back(it->path());
        }
        for (auto const& path : stray) {
            auto target = UniquePath(modelRoot / homes.at(LowerExtension(path)), path.filename());
            std::error_code moveError;
            std::filesystem::rename(path, target, moveError);
            if (!moveError) {
                moved++;
                logger.info("moved {} to {}", path.string(), target.string());
            }
        }
    }
    return moved;
}

std::string RevisionString() {
    return std::to_string(Vivify::BundleConvert::kConverterRevision) + "." + std::to_string(Compat::kRevision);
}

// True once per converter update: failed files get another try, and kept
// originals are converted again with the new converter.
bool ConverterChanged(std::filesystem::path const& modelRoot) {
    std::string stored;
    {
        std::ifstream in(modelRoot / kRevisionName);
        std::getline(in, stored);
    }
    if (stored == RevisionString())
        return false;
    std::ofstream out(modelRoot / kRevisionName, std::ios::trunc);
    out << RevisionString();
    return true;
}

// Existing converted outputs by the PC file they came from.
std::map<std::string, std::filesystem::path> OutputsBySource(std::filesystem::path const& modelRoot) {
    std::map<std::string, std::filesystem::path> outputs;
    for (auto const& folder : {"Sabers", "Notes"}) {
        std::error_code ec;
        for (std::filesystem::directory_iterator it(modelRoot / folder, ec), end; !ec && it != end; it.increment(ec)) {
            auto extension = LowerExtension(it->path());
            if (extension != ".whacker" && extension != ".cyoob")
                continue;
            auto package = ReadFileFromZip(it->path().string(), "package.json");
            if (package.find("\"pcSource\"") == std::string::npos)
                continue;
            try {
                auto manifest = ReadFromString<Manifest>(package);
                auto info = manifest.config.Parse<SaberInfo>();
                if (!info.pcSource.empty())
                    outputs[Lower(info.pcSource)] = it->path();
            } catch (...) {
            }
        }
    }
    return outputs;
}

// Models converted before the compatibility pass existed: run it on their
// bundles now, so they load in the original mod too. Their PC sources were
// deleted back then, so they cannot simply be converted again.
int UpgradeConvertedModels(std::filesystem::path const& modelRoot) {
    int upgraded = 0;
    for (auto const& [folder, type] : {std::pair{"Sabers", PcModelType::Saber}, std::pair{"Notes", PcModelType::Block}}) {
        std::error_code ec;
        std::vector<std::filesystem::path> candidates;
        for (std::filesystem::directory_iterator it(modelRoot / folder, ec), end; !ec && it != end; it.increment(ec)) {
            if (LowerExtension(it->path()) == QuestExtensionFor(type))
                candidates.emplace_back(it->path());
        }
        for (auto const& path : candidates) {
            try {
                auto package = ReadFileFromZip(path.string(), "package.json");
                if (package.find("\"fromPc\"") == std::string::npos)
                    continue;
                auto manifest = ReadFromString<Manifest>(package);
                bool upgrade = false;
                if (type == PcModelType::Saber) {
                    auto info = manifest.config.Parse<SaberInfo>();
                    upgrade = info.fromPc && info.questCompat < Compat::kRevision;
                } else {
                    auto info = manifest.config.Parse<NoteInfo>();
                    upgrade = info.fromPc && info.questCompat < Compat::kRevision;
                }
                if (!upgrade)
                    continue;

                auto bundle = path.string() + ".upgrade.bundle";
                if (!ExtractFileFromZip(path.string(), manifest.androidFileName, bundle))
                    continue;
                std::string note;
                bool const legacy = MakeCompatible(bundle, type, note);
                if (type == PcModelType::Saber) {
                    auto info = manifest.config.Parse<SaberInfo>();
                    info.isLegacy = legacy;
                    info.questCompat = Compat::kRevision;
                    manifest.config = info;
                } else {
                    auto info = manifest.config.Parse<NoteInfo>();
                    info.isLegacy = legacy;
                    info.questCompat = Compat::kRevision;
                    manifest.config = info;
                }

                std::vector<std::pair<std::string, std::string>> files;
                files.emplace_back("package.json", WriteToString(manifest));
                if (!manifest.descriptor.coverImage.empty()) {
                    auto cover = ReadFileFromZip(path.string(), manifest.descriptor.coverImage);
                    if (!cover.empty())
                        files.emplace_back(manifest.descriptor.coverImage, cover);
                }
                auto temporary = path.string() + ".tmp";
                bool const written = WriteZipFile(temporary, files, {{manifest.androidFileName, bundle}});
                std::error_code removeError;
                std::filesystem::remove(bundle, removeError);
                if (!written)
                    continue;
                std::filesystem::rename(temporary, path, removeError);
                if (removeError) {
                    std::filesystem::remove(temporary, removeError);
                    continue;
                }
                upgraded++;
                logger.info("upgraded {}: {}", path.filename().string(), note);
            } catch (std::exception const& e) {
                logger.warn("could not upgrade {}: {}", path.string(), e.what());
            }
        }
    }
    return upgraded;
}

}  // namespace

void RecoverInterruptedConversion(std::filesystem::path const& modelRoot) {
    auto guard = modelRoot / kGuardName;
    std::error_code ec;
    if (!std::filesystem::exists(guard, ec))
        return;
    std::string source;
    {
        std::ifstream in(guard);
        std::getline(in, source);
    }
    ClearGuard(modelRoot);
    if (source.empty() || !std::filesystem::exists(source, ec))
        return;
    // The game died while this file was being converted (most likely out of
    // memory). Set it aside so the next launch does not crash the same way.
    logger.error("conversion of {} did not finish last time, skipping it", source);
    MarkFailed(source);
}

BatchResult ConvertDirectoryModels(std::filesystem::path const& directory, std::filesystem::path const& modelRoot) {
    BatchResult result;
    try {
        std::error_code ec;
        if (!std::filesystem::exists(directory, ec) || !std::filesystem::is_directory(directory, ec))
            return result;

        std::vector<std::filesystem::path> candidates;
        for (std::filesystem::recursive_directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code typeError;
            if (!it->is_regular_file(typeError))
                continue;
            auto ext = LowerExtension(it->path());
            if (ext == ".saber" || ext == ".bloq" || ext == ".pixie")
                candidates.emplace_back(it->path());
        }
        if (candidates.empty())
            return result;

        auto outputs = modelRoot.empty() ? std::map<std::string, std::filesystem::path>{} : OutputsBySource(modelRoot);

        for (auto const& path : candidates) {
            if (!IsPcModelBundle(path.string())) {
                result.errors.emplace_back(path.string() + ": not a readable UnityFS bundle");
                result.failed++;
                MarkFailed(path);
                continue;
            }

            PcModelType const type = PcModelTypeFromExtension(LowerExtension(path));
            auto const destination = OutputFolderFor(type, directory, modelRoot);
            std::filesystem::path replace;
            if (auto it = outputs.find(Lower(path.filename().string())); it != outputs.end() && it->second.parent_path() == destination)
                replace = it->second;
            auto const begin = std::chrono::steady_clock::now();

            WriteGuard(modelRoot, path);
            ConvertResult out;
            try {
                out = ConvertPcModelToQuest(path.string(), destination, type, replace);
            } catch (std::exception const& e) {
                out.ok = false;
                out.message = std::string("conversion threw: ") + e.what();
            } catch (...) {
                out.ok = false;
                out.message = "conversion threw an unknown error";
            }
            ClearGuard(modelRoot);

            auto const seconds = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count() / 1000.0;
            if (out.ok) {
                KeepOriginal(path, modelRoot);
                result.converted++;
                logger.info("converted {} in {:.1f}s: {}", path.filename().string(), seconds, out.message);
            } else {
                result.failed++;
                result.errors.emplace_back(path.string() + ": " + out.message);
                logger.error("failed to convert {}: {}", path.string(), out.message);
                MarkFailed(path);
            }
        }
    } catch (std::exception const& e) {
        result.errors.emplace_back(std::string("scan/conversion failed: ") + e.what());
        result.failed++;
    }
    return result;
}

static std::atomic<bool> conversionRunning = false;

bool ConversionRunning() {
    return conversionRunning;
}

bool ConvertAllAsync(std::filesystem::path const& modelRoot, bool retryFailed, std::function<void(BatchResult)> onDone) {
    bool expected = false;
    if (!conversionRunning.compare_exchange_strong(expected, true))
        return false;

    std::thread([modelRoot, retryFailed, onDone = std::move(onDone)]() {
        BatchResult total;
        try {
            total.changed += RelocateStrayModels(modelRoot);

            bool const updated = ConverterChanged(modelRoot);
            if (updated || retryFailed) {
                for (auto const& subfolder : {"Sabers", "Notes", "Walls", "Legacy"})
                    RestoreFailed(modelRoot / subfolder);
            }
            if (updated) {
                // a new converter: convert the kept originals again
                logger.info("converter updated to {}, reconverting kept PC models", RevisionString());
                std::error_code ec;
                std::vector<std::filesystem::path> originals;
                for (std::filesystem::directory_iterator it(modelRoot / kOriginalsFolder, ec), end; !ec && it != end; it.increment(ec))
                    originals.emplace_back(it->path());
                for (auto const& path : originals) {
                    auto type = PcModelTypeFromExtension(LowerExtension(path));
                    if (type == PcModelType::Unknown)
                        continue;
                    std::error_code moveError;
                    std::filesystem::rename(path, UniquePath(modelRoot / (type == PcModelType::Saber ? "Sabers" : "Notes"), path.filename()), moveError);
                }
            }

            total.changed += UpgradeConvertedModels(modelRoot);

            for (auto const& subfolder : {"Sabers", "Notes", "Walls", "Legacy"}) {
                auto result = ConvertDirectoryModels(modelRoot / subfolder, modelRoot);
                total.converted += result.converted;
                total.failed += result.failed;
                total.errors.insert(total.errors.end(), result.errors.begin(), result.errors.end());
            }
        } catch (std::exception const& e) {
            total.failed++;
            total.errors.emplace_back(std::string("background conversion failed: ") + e.what());
        } catch (...) {
            total.failed++;
            total.errors.emplace_back("background conversion failed unexpectedly");
        }
        BSML::MainThreadScheduler::Schedule([total = std::move(total), onDone]() {
            conversionRunning = false;
            if (onDone)
                onDone(total);
        });
    }).detach();
    return true;
}

}  // namespace CustomModels::Converter
