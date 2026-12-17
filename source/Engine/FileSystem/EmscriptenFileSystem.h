#pragma once
#include "NativeFileSystem.h"
#include <optional>

class EmscriptenFileSystem : public NativeFileSystem {
public:
    EmscriptenFileSystem();
    ~EmscriptenFileSystem() override = default;

    bool Init() override;

    // Text overrides
    bool WriteSaveFile(const std::string& path, const std::string& content) override;
    std::optional<std::string> ReadSaveFile(const std::string& path) override;

    // Binary overrides (routing through text)
    bool WriteSaveFileBinary(const std::string& path, const std::vector<uint8_t>& data) override;
    std::optional<std::vector<uint8_t>> ReadSaveFileBinary(const std::string& path) override;

    // Standard VFS override for save data (maps to the persistent /saves/ mount)
    std::vector<std::string> GetFilesInPath(const std::string& path) override;

    // ---- web bundles (Docs/PACKAGING.md) ----
    // The page's WebBundles script (emscriptenAssets/index.html) downloads the zip bundles; this side puts the bytes into the virtual
    // file system and has the ZipVFS layer index them, so a bundle's files read like any other GameData file. A page without
    // WebBundles (or a build without bundles) means everything is already here: every call below is then a cheap no-op / true.

    // Writes bundles that finished downloading to /GameData/ and mounts them. Call every frame, on the main thread.
    void PumpBundles();

    // True when every bundle of the level (a path like 'GameData/maps/lvl1.bsp') is mounted. When not, asks the page to download them
    // first and to show its progress bar; keep asking until it returns true.
    bool IsLevelReady(const std::string& levelPath);

    // Starts the background download of the other levels' bundles (next level first). Call once the menu is loaded.
    void StartBackgroundDownload(const std::string& currentLevelPath);
};