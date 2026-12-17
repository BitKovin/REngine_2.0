# RunGameDataFinalize.cmake
#
# Standalone entry point that finalizes GameData exactly once, independent of
# any platform build tree. Meant to run as the very first build step, before
# any per-platform `cmake --build`, producing the shared, once-finalized
# location that every platform then either preloads directly (Emscripten) or
# copies from (everyone else) — see PrepareGameData.cmake / SKIP_GAMEDATA_FINALIZE.
#
# Needs only `cmake` and a `python3`/`python` interpreter on PATH — no
# compiler, no configured build directory, no toolchain file.
#
# Usage:
#   cmake -DGAME_NAME=MyGame -P BuildScripts/RunGameDataFinalize.cmake
#   cmake -DGAME_PATH=/abs/path/to/game -P BuildScripts/RunGameDataFinalize.cmake
#
# GAME_DIR resolution intentionally mirrors CMakeLists.txt's own logic
# (GAME_PATH override, else source/Games/<GAME_NAME>, else legacy
# source/Game) — keep the two in sync if either ever changes.

cmake_minimum_required(VERSION 3.16)

# ENGINE_ROOT = directory containing the engine's top-level CMakeLists.txt,
# i.e. one level up from this script (BuildScripts/RunGameDataFinalize.cmake).
get_filename_component(ENGINE_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

if(NOT DEFINED GAME_NAME OR "${GAME_NAME}" STREQUAL "")
    set(GAME_NAME "Game")
endif()

if(DEFINED GAME_PATH AND NOT "${GAME_PATH}" STREQUAL "")
    set(GAME_DIR "${GAME_PATH}")
else()
    set(GAME_DIR "${ENGINE_ROOT}/source/Games/${GAME_NAME}")

    if(NOT IS_DIRECTORY "${GAME_DIR}" AND IS_DIRECTORY "${ENGINE_ROOT}/source/Game")
        message(WARNING
            "Game directory '${GAME_DIR}' not found. Falling back to legacy 'source/Game'.")
        set(GAME_DIR "${ENGINE_ROOT}/source/Game")
    endif()
endif()

set(GAMEDATA_SCRIPT "${ENGINE_ROOT}/BuildScripts/finalize_gamedata.py")
set(GAMEDATA_SOURCE "${GAME_DIR}/GameData")

# Shared location: Build/<GAME_NAME>/GameData — NOT nested under a platform
# subfolder, so every platform build can either preload it directly
# (Emscripten) or copy from it (everyone else).
set(GAMEDATA_SHARED_DIR "${ENGINE_ROOT}/Build/${GAME_NAME}/GameData")

if(NOT EXISTS "${GAMEDATA_SCRIPT}")
    message(FATAL_ERROR "finalize_gamedata.py not found: ${GAMEDATA_SCRIPT}")
endif()

if(NOT EXISTS "${GAMEDATA_SOURCE}")
    message(FATAL_ERROR "GameData source not found: ${GAMEDATA_SOURCE}")
endif()

# The first interpreter on PATH that really runs, skipping the Microsoft Store stubs in ...\WindowsApps: python.exe / python3.exe there exist
# but cannot run anything, and find_program would return them before a real Python later on PATH. (Set GAMEDATA_PYTHON_EXECUTABLE to pick one yourself.)
if(NOT GAMEDATA_PYTHON_EXECUTABLE)
    file(TO_CMAKE_PATH "$ENV{PATH}" _path_dirs)
    foreach(_candidate python python3 py)
        foreach(_dir IN LISTS _path_dirs)
            if(_dir MATCHES "WindowsApps")
                continue()
            endif()
            foreach(_file "${_dir}/${_candidate}.exe" "${_dir}/${_candidate}")
                if(EXISTS "${_file}" AND NOT IS_DIRECTORY "${_file}" AND NOT GAMEDATA_PYTHON_EXECUTABLE)
                    execute_process(COMMAND "${_file}" -c "pass" RESULT_VARIABLE _result OUTPUT_QUIET ERROR_QUIET)
                    if(_result EQUAL 0)
                        set(GAMEDATA_PYTHON_EXECUTABLE "${_file}")
                        if(_candidate STREQUAL "py")
                            # py.exe follows a script's "#!/usr/bin/env python3" line, which finds the Store stub again: use the interpreter it stands for.
                            execute_process(COMMAND "${_file}" -3 -c "import sys; print(sys.executable)" OUTPUT_VARIABLE _real OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
                            file(TO_CMAKE_PATH "${_real}" _real)
                            if(_real AND EXISTS "${_real}")
                                set(GAMEDATA_PYTHON_EXECUTABLE "${_real}")
                            endif()
                        endif()
                    endif()
                endif()
            endforeach()
        endforeach()
    endforeach()
endif()
if(NOT GAMEDATA_PYTHON_EXECUTABLE)
    message(FATAL_ERROR "No working python3/python/py interpreter found on PATH.")
endif()

# Optional packaging (Docs/PACKAGING.md): -DGAMEDATA_USED_ONLY=1, -DGAMEDATA_BUNDLES=1, -DGAMEDATA_MENU_MAP=<map>,
# -DGAMEDATA_BUNDLE_MIN_MB=<n>, -DGAMEDATA_BAKE_DIR=<dir>. The web package lands next to the shared GameData.
set(GAMEDATA_WEB_OUT "${GAMEDATA_SHARED_DIR}.web")
include("${CMAKE_CURRENT_LIST_DIR}/GameDataPackage.cmake")

message(STATUS "Finalizing GameData once: ${GAMEDATA_SOURCE} -> ${GAMEDATA_SHARED_DIR}")

execute_process(
    COMMAND "${GAMEDATA_PYTHON_EXECUTABLE}" "${GAMEDATA_SCRIPT}" "${GAMEDATA_SOURCE}" "${GAMEDATA_SHARED_DIR}"
            ${GAMEDATA_USED_ARGS} ${GAMEDATA_BUNDLE_ARGS}
    WORKING_DIRECTORY "${ENGINE_ROOT}"
    RESULT_VARIABLE GAMEDATA_FINALIZE_RESULT
)

if(NOT GAMEDATA_FINALIZE_RESULT EQUAL 0)
    message(FATAL_ERROR "finalize_gamedata.py failed with exit code ${GAMEDATA_FINALIZE_RESULT}")
endif()

message(STATUS "GameData finalized: ${GAMEDATA_SHARED_DIR}")
