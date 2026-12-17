#include "EmscriptenFileSystem.h"
#include "FileSystem.h"
#include <fstream>
#include <sstream>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <Helpers/Base64.h>

EM_JS(void, SetupPersistentSystemJS, (), {
    try {
        // Prevent double-mounting which causes the "Resource busy" error
        if (window.__fs_saves_mounted) {
            return;
        }

        // Create the root mount point if it doesn't exist
        if (!FS.analyzePath('/saves').exists) {
            FS.mkdir('/saves');
        }

        // Mount IndexedDB
        FS.mount(IDBFS,{}, '/saves');
        window.__fs_saves_mounted = true; // Mark as successfully mounted

        // Sync from IDB to Memory at startup
        FS.syncfs(true, function(err) {
            if (err) {
                console.error("Initial sync error:", err);
            }
 else {
  console.log("IDBFS sync complete.");
  // NOTE: It is safe to read files from C++ only AFTER this callback fires.
}
});
}
catch (e) {
 console.error("SetupPersistentSystemJS failed:", e);
}
    });

EM_JS(void, WriteFileJS, (const char* relPath, const char* content), {
    const path = UTF8ToString(relPath);
    const data = UTF8ToString(content);

    try {
        // Handle nested directories: "saves/subdir/another/file.txt"
        const parts = path.split('/');
        let current = '';
        // Loop through parts, but skip the last one (the filename)
        for (let i = 0; i < parts.length - 1; i++) {
            current += (i ? '/' : '') + parts[i];
            if (current.length > 0 && !FS.analyzePath(current).exists) {
                FS.mkdir(current);
            }
        }

        FS.writeFile(path, data);

        // Commit to IndexedDB
        FS.syncfs(false, function(err) {
            if (err) console.error("Write sync error:", err);
        });
    }
 catch (e) {
  console.error("WriteFileJS failed:", e);
}
    });

// ---- web bundles: the page side is the WebBundles object of emscriptenAssets/index.html ----

// Takes the next downloaded bundle from the page, writes it to /GameData/<file>, copies its file name to nameOut.
// 0 = nothing waiting, 1 = installed, 2 = this one failed (the page will download it again), call again.
EM_JS(int, WebBundlesInstallJS, (char* nameOut, int capacity), {
    if (typeof WebBundles === 'undefined') return 0;
    const item = WebBundles.takeDownloaded();
    if (!item) return 0;
    try {
        FS.writeFile('/GameData/' + item.file, new Uint8Array(item.data));
    } catch (e) {
        console.error('WebBundles: writing', item.file, 'failed:', e);
        WebBundles.installFailed(item.file);
        return 2;
    }
    const bytes = new TextEncoder().encode(item.file);
    if (bytes.length + 1 > capacity) { WebBundles.installFailed(item.file); return 2; }
    HEAPU8.set(bytes, nameOut);
    HEAPU8[nameOut + bytes.length] = 0;
    return 1;
});

EM_JS(void, WebBundlesMountedJS, (const char* file, int ok), {
    if (typeof WebBundles !== 'undefined') WebBundles.mounted(UTF8ToString(file), ok !== 0);
});

EM_JS(int, WebBundlesLevelReadyJS, (const char* levelPath), {
    if (typeof WebBundles === 'undefined') return 1;
    return WebBundles.levelReady(UTF8ToString(levelPath)) ? 1 : 0;
});

EM_JS(void, WebBundlesStartBackgroundJS, (const char* levelPath), {
    if (typeof WebBundles !== 'undefined') WebBundles.startBackground(UTF8ToString(levelPath));
});

#endif

EmscriptenFileSystem::EmscriptenFileSystem()
{
    Init();
}

bool EmscriptenFileSystem::Init() {
#ifdef __EMSCRIPTEN__
    SetupPersistentSystemJS();
#endif
    return true;
}

bool EmscriptenFileSystem::WriteSaveFile(const std::string& path, const std::string& content) {
#ifdef __EMSCRIPTEN__
    // Prepend the persistent root
    std::string fullPath = "/saves/" + path;
    WriteFileJS(fullPath.c_str(), content.c_str());
    return true;
#else
    return NativeFileSystem::WriteSaveFile(path, content);
#endif
}

std::optional<std::string> EmscriptenFileSystem::ReadSaveFile(const std::string& path) {
#ifdef __EMSCRIPTEN__
    std::string fullPath = "/saves/" + path;
    std::ifstream file(fullPath);
    if (file.is_open()) {
        std::stringstream buffer;
        buffer << file.rdbuf();
        return buffer.str();
    }
    return std::nullopt;
#else
    return NativeFileSystem::ReadSaveFile(path);
#endif
}

bool EmscriptenFileSystem::WriteSaveFileBinary(const std::string& path, const std::vector<uint8_t>& data) {
#ifdef __EMSCRIPTEN__
    // Convert to text and save
    return WriteSaveFile(path, Base64::Encode(data));
#else
    return NativeFileSystem::WriteSaveFileBinary(path, data);
#endif
}

std::optional<std::vector<uint8_t>> EmscriptenFileSystem::ReadSaveFileBinary(const std::string& path) {
#ifdef __EMSCRIPTEN__
    auto text = ReadSaveFile(path);
    if (text) {
        return Base64::Decode(*text);
    }
    return std::nullopt;
#else
    return NativeFileSystem::ReadSaveFileBinary(path);
#endif
}

void EmscriptenFileSystem::PumpBundles() {
#ifdef __EMSCRIPTEN__
    char file[256];
    for (;;) {
        const int r = WebBundlesInstallJS(file, (int)sizeof(file));
        if (r == 0) break;
        if (r == 2) continue;

        const bool ok = FileSystemEngine::MountArchive(std::string("GameData/") + file);
        WebBundlesMountedJS(file, ok ? 1 : 0);
    }
#endif
}

bool EmscriptenFileSystem::IsLevelReady(const std::string& levelPath) {
#ifdef __EMSCRIPTEN__
    return WebBundlesLevelReadyJS(levelPath.c_str()) != 0;
#else
    return true;
#endif
}

void EmscriptenFileSystem::StartBackgroundDownload(const std::string& currentLevelPath) {
#ifdef __EMSCRIPTEN__
    WebBundlesStartBackgroundJS(currentLevelPath.c_str());
#endif
}

std::vector<std::string> EmscriptenFileSystem::GetFilesInPath(const std::string& path) {
#ifdef __EMSCRIPTEN__
    // If the logical path starts with "SaveData/", map it to the IndexedDB mount point
    // exactly the same way WriteSaveFile/ReadSaveFile do (no stripping of "SaveData/")
    if (path.rfind("SaveData/", 0) == 0) {
        std::string fullPath = "/saves/" + path;
        return NativeFileSystem::GetFilesInPath(fullPath);
    }
    // All other paths (assets, etc.) fall back to normal MEMFS behavior
    return NativeFileSystem::GetFilesInPath(path);
#else
    return NativeFileSystem::GetFilesInPath(path);
#endif
}