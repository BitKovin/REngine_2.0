#include "IncludeResolver.h"

#include <FileSystem/FileSystem.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <utility>

namespace
{
    std::string NormalizeVfsPath(std::string path)
    {
        // VFS paths always use forward slashes, regardless of platform.
        std::replace(path.begin(), path.end(), '\\', '/');

        return std::filesystem::path(path)
            .lexically_normal()
            .generic_string();
    }

    std::string JoinVfsPath(const std::string& base, const std::string& relative)
    {
        if (base.empty())
            return NormalizeVfsPath(relative);

        std::string combined = base;

        if (combined.back() != '/')
            combined += '/';

        combined += relative;

        return NormalizeVfsPath(std::move(combined));
    }
}

bool RIncludeResolver::Resolve(
    const rscript::IncludeRequest& request,
    rscript::SourceFile& out,
    std::vector<std::string>& attempted)
{
    const std::filesystem::path includingPath(
        NormalizeVfsPath(request.includingPath)
    );

    std::string basePath;

    if (request.angled)
    {
        // <file> resolves relative to the scripts root.
        basePath = "GameData/scripts";
    }
    else
    {
        // "file" resolves relative to the including script.
        basePath = includingPath.parent_path().generic_string();
    }

    const std::string resolvedPath = JoinVfsPath(basePath, request.name);

    attempted.push_back(resolvedPath);

    std::string contents = FileSystemEngine::ReadFile(resolvedPath);

    // ReadFile returns an empty string when the file does not exist.
    if (contents.empty())
        return false;

    out.path = resolvedPath;
    out.text = std::move(contents);

    return true;
}
