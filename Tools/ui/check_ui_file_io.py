#!/usr/bin/env python3
"""Fails when UI code reads or writes files without FileSystemEngine.

Everything the engine loads goes through FileSystemEngine:: (ReadFile, ReadFileBinary, GetFilesInPath, GetFileModificationTime,
WriteFile, WriteFileBinary), because that is where the bake's read log, the archive mounts (web bundles, used-only packaging)
and the platform file systems (Emscripten) live. A file read behind its back works in the editor and is missing from the shipped
game. See Docs/UI/Rework/P9_PRELOAD.md section 3.6.

usage: py -3 Tools/ui/check_ui_file_io.py [root ...]     (default: source/Engine/UI, source/Engine/Localization and every game's UI code)
exit code 1 when a file outside the allowed list uses direct file I/O.
"""
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]

# Direct file access. FileSystemEngine is the only way to touch GameData.
BANNED = re.compile(
    r"\bfopen\s*\(|\bstd::(i|o)?fstream\b|\b(i|o)fstream\s+\w|load_file\s*\(|SDL_RWFromFile\s*\(|"
    r"std::filesystem::(exists|directory_iterator|recursive_directory_iterator|last_write_time|file_size|is_regular_file|is_directory)\b"
)

# Files that are tools, not game code, and why.
ALLOWED = {
    "source/Engine/UI/Markup/UiSourceSync.cpp": "development only (#ifndef DISTRIBUTION): copies edited source files over the running GameData copy",
    "source/Engine/UI/Studio/UiLint.cpp": "writes the lint report under SaveData with a temp file and a rename",
    "source/Games/StealthAction/UI/Player/WeaponIconBaker.cpp": "development tool: writes the baked icon into the source tree and the running GameData; the game reads the icon as any image",
    "source/Games/ShooterGame/UI/Player/WeaponIconBaker.cpp": "development tool: writes the baked icon into the source tree and the running GameData; the game reads the icon as any image",
}

SOURCE_SUFFIXES = {".cpp", ".h", ".hpp"}


def default_roots():
    roots = [REPO / "source/Engine/UI", REPO / "source/Engine/Localization"]
    for game in sorted((REPO / "source/Games").glob("*")):
        if game.name == "HorrorGame":
            continue   # not part of the UI rework
        if (game / "UI").is_dir():
            roots.append(game / "UI")
    return roots


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def main(argv):
    roots = [Path(a) for a in argv] if argv else default_roots()
    failures = []
    for root in roots:
        for path in sorted(root.rglob("*")):
            if path.suffix not in SOURCE_SUFFIXES or ".vs" in path.parts or "GameData" in path.parts:
                continue
            relative = path.relative_to(REPO).as_posix()
            if relative in ALLOWED:
                continue
            text = strip_comments(path.read_text(encoding="utf-8", errors="replace"))
            for number, line in enumerate(text.splitlines(), 1):
                if BANNED.search(line):
                    failures.append(f"{relative}:{number}: {line.strip()}")
    if failures:
        print("direct file I/O (use FileSystemEngine::):")
        for failure in failures:
            print("  " + failure)
        return 1
    print("ui file I/O audit: ok (%d allowed exceptions)" % len(ALLOWED))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
