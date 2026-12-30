#include "FileSystem.h"
#include "NativeFileSystem.h"
#include "ZipVFS.h"
#include "../Logger.hpp"

#include <mutex>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <set>
#include <stdexcept>

#include <Level.hpp>
#include <EngineMain.h>

namespace FileSystemEngine
{
    static std::vector<std::shared_ptr<IFileSystem>> g_fileSystems;
    static std::mutex g_fsMutex;

    // ---- read log ----------------------------------------------------------------------------------------------------------------------
    static std::atomic<bool> g_readLogActive{false};
    static std::mutex g_readLogMutex;
    static std::set<std::string> g_readLog;

    static void RecordRead(const std::string& path) {
        if (!g_readLogActive.load(std::memory_order_relaxed)) return;
        std::string p = path;
        std::replace(p.begin(), p.end(), '\\', '/');
        p = std::filesystem::path(p).lexically_normal().generic_string();
        while (p.rfind("./", 0) == 0) p.erase(0, 2);
        if (p.rfind("GameData/", 0) != 0) return;
        std::lock_guard<std::mutex> lock(g_readLogMutex);
        g_readLog.insert(std::move(p));
    }

    void StartReadLog() { g_readLogActive.store(true); }
    bool IsReadLogActive() { return g_readLogActive.load(); }
    std::vector<std::string> ReadLogSorted() {
        std::lock_guard<std::mutex> lock(g_readLogMutex);
        return std::vector<std::string>(g_readLog.begin(), g_readLog.end());
    }

    void AddFileSystem(std::shared_ptr<IFileSystem> fs) {
        std::lock_guard<std::mutex> lock(g_fsMutex);
        g_fileSystems.push_back(fs);
    }

    void Init() {
        std::lock_guard<std::mutex> lock(g_fsMutex);

        for (auto fs : g_fileSystems)
        {
            fs->Init();
        }

    }

    void Shutdown() {
        std::lock_guard<std::mutex> lock(g_fsMutex);
        for (auto& fs : g_fileSystems) {
            fs->Shutdown();
        }
        g_fileSystems.clear();
    }

    std::string ReadFile(const std::string& path) {
        std::lock_guard<std::mutex> lock(g_fsMutex);
        if (g_fileSystems.empty()) return {};

        // Explicit route for SaveData -> Target Highest Priority FS implementation (Index 0)
        if (path.find("SaveData/") == 0) {
            return g_fileSystems.front()->ReadSaveFile(path).value_or(std::string{});
        }

#ifndef DISTRIBUTION 

        if (Level::ChangingLevel == false && EngineMain::MainInstance->LoadingFrames == 0)
        {
            assert(false && "ReadFile called outside of level load. This is not allowed because it can cause stutter and other issues.");
        }

#endif

        // Standard VFS cascade lookup
        for (auto& fs : g_fileSystems) {
            auto res = fs->ReadFile(path);
            if (res) { RecordRead(path); return *res; }
        }
        return {};
    }

    std::vector<uint8_t> ReadFileBinary(const std::string& path) {
        std::lock_guard<std::mutex> lock(g_fsMutex);

#ifndef DISTRIBUTION 

        if (Level::ChangingLevel == false && EngineMain::MainInstance->LoadingFrames == 0)
        {
			assert(false && "ReadFileBinary called outside of level load. This is not allowed because it can cause stutter and other issues.");
        }

#endif

        if (g_fileSystems.empty()) return {};

        if (path.find("SaveData/") == 0) {
            return g_fileSystems.front()->ReadSaveFileBinary(path).value_or(std::vector<uint8_t>{});
        }

        for (auto& fs : g_fileSystems) {
            auto res = fs->ReadFileBinary(path);
            if (res) { RecordRead(path); return *res; }
        }
        return {};
    }

    bool WriteFile(const std::string& path, const std::string& content) {
        std::lock_guard<std::mutex> lock(g_fsMutex);
        if (g_fileSystems.empty()) return false;

        // Writes strictly route to the overriding root file system
        const bool ok = g_fileSystems.front()->WriteSaveFile(path, content);
        if (ok) RecordRead(path);   // a file the run writes (a nav cache, say) belongs to the map's file list as well
        return ok;
    }

    bool WriteFileBinary(const std::string& path, const std::vector<uint8_t>& data) {
        std::lock_guard<std::mutex> lock(g_fsMutex);
        if (g_fileSystems.empty()) return false;

        const bool ok = g_fileSystems.front()->WriteSaveFileBinary(path, data);
        if (ok) RecordRead(path);
        return ok;
    }

    std::vector<std::string> GetFilesInPath(const std::string& path) {
        std::lock_guard<std::mutex> lock(g_fsMutex);
        std::vector<std::string> combined;

        for (auto& fs : g_fileSystems) {
            auto files = fs->GetFilesInPath(path);
            for (const auto& f : files) {
                if (std::find(combined.begin(), combined.end(), f) == combined.end()) {
                    combined.push_back(f);
                }
            }
        }
        return combined;
    }

    bool MountArchive(const std::string& path) {
        std::lock_guard<std::mutex> lock(g_fsMutex);
        bool mounted = false;
        for (auto& fs : g_fileSystems) {
            if (auto* zip = dynamic_cast<ZipVFS*>(fs.get()))
                mounted = zip->AddArchive(path) || mounted;
        }
        return mounted;
    }

    uint32_t GetFileModificationTime(const std::string& path) {
        std::lock_guard<std::mutex> lock(g_fsMutex);
        for (auto& fs : g_fileSystems) {
            uint32_t t = fs->GetFileModificationTime(path);
            if (t != 0) return t;
        }
        return 0;
    }

} // namespace FileSystemEngine