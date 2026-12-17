#pragma once

#include <string>
#include <vector>
#include <cstdint>
#include <memory>
#include "IFileSystem.h"

namespace FileSystemEngine
{
    void Init();
    void Shutdown();

    // Dynamically push backend layers (first added handles SaveData routing overrides)
    void AddFileSystem(std::shared_ptr<IFileSystem> fs);

    std::vector<uint8_t> ReadFileBinary(const std::string& path);
    std::string ReadFile(const std::string& path);
    std::vector<std::string> GetFilesInPath(const std::string& path);
    uint32_t GetFileModificationTime(const std::string& path);

    // Index an archive that appeared after startup (a downloaded web bundle, Docs/PACKAGING.md) in every zip layer. False if none took it.
    bool MountArchive(const std::string& path);

    // Read log (used by the map file manifest bake, Docs/BAKE.md): while active, every successful ReadFile / ReadFileBinary / WriteFile /
    // WriteFileBinary of a path below "GameData/" is recorded (normalized, deduplicated). Probes of missing files do not count. Thread-safe.
    void StartReadLog();
    bool IsReadLogActive();
    std::vector<std::string> ReadLogSorted();

    bool WriteFile(const std::string& path, const std::string& content);
    bool WriteFileBinary(const std::string& path, const std::vector<uint8_t>& data);

} // namespace FileSystemEngine