# PrepareGameData.cmake

# When ON, this file does NOT run finalize_gamedata.py itself. Instead it
# assumes something external already finalized GameData exactly once, into
# the shared Build/<GAME_NAME>/GameData (see BuildScripts/RunGameDataFinalize.cmake),
# and:
#   - Emscripten: does nothing here — its --preload-file flag
#     (cmake/platforms/emscripten.cmake) points directly at the shared
#     location instead of a per-platform copy.
#   - Every other platform: adds a cheap POST_BUILD directory copy from the
#     shared location into its own OUTPUT_BASE_DIR/GameData, instead of
#     re-running the full (potentially slow) finalize pipeline.
#
# Default OFF, so a standalone single-platform `cmake --build` still
# finalizes its own GameData exactly as before, with no external step
# required. An orchestrator building multiple platforms in one run should
# run BuildScripts/RunGameDataFinalize.cmake once up front and pass
# -DSKIP_GAMEDATA_FINALIZE=1 to every platform's configure step.
option(SKIP_GAMEDATA_FINALIZE
    "Skip running finalize_gamedata.py per-platform; assume Build/<GAME_NAME>/GameData was already finalized once, externally" OFF)

# Optional packaging (Docs/PACKAGING.md), driven by the per-map file lists of the bake.
option(GAMEDATA_USED_ONLY "Package only the GameData files some map reads (needs the bake's Bake/maps lists); shaders/ is always kept in full" OFF)
option(GAMEDATA_BUNDLES   "Emscripten: preload only the menu set and ship the rest as zip bundles grouped by usage (needs the bake's Bake/maps lists)" OFF)
set(GAMEDATA_MENU_MAP "" CACHE STRING "Map whose files are the first download of the GAMEDATA_BUNDLES web package (default: the files every map reads)")
set(GAMEDATA_LEVEL_ORDER "" CACHE STRING "GAMEDATA_BUNDLES: comma separated maps the web build downloads first in the background (default: alphabetical)")
set(GAMEDATA_BUNDLE_MIN_MB 1 CACHE STRING "GAMEDATA_BUNDLES: bundles smaller than this are merged")

if(GAMEDATA_BUNDLES AND NOT EMSCRIPTEN)
    message(STATUS "GAMEDATA_BUNDLES only applies to the Emscripten build; ignored here")
endif()

set(GAMEDATA_SCRIPT "${ENGINE_ROOT}/BuildScripts/finalize_gamedata.py")
set(GAMEDATA_SOURCE "${GAME_DIR}/GameData")

# Shared, once-finalized location (see RunGameDataFinalize.cmake). Deliberately
# NOT under OUTPUT_BASE_DIR — this is Build/<GAME_NAME>/GameData, one level up
# from Build/<GAME_NAME>/<PLATFORM_DIR>/.
set(GAMEDATA_SHARED_DIR "${ENGINE_ROOT}/Build/${GAME_NAME}/GameData")

# Per-platform destination — unchanged from before, EXCEPT Android, which has
# no "next to the executable" — there is no executable. Assets only reach the
# APK/AAB by sitting in the Gradle module's src/main/assets/ before its
# merge*Assets task runs, so android/app/jni/CMakeLists.txt sets
# ANDROID_APP_ASSETS_DIR (a cache var, visible here via add_subdirectory)
# before handing off to this project, and app/build.gradle already makes
# merge*Assets depend on the native build (see the comment there) so this
# POST_BUILD copy is guaranteed to finish first.
if(ANDROID AND DEFINED ANDROID_APP_ASSETS_DIR)
    set(GAMEDATA_DEST "${ANDROID_APP_ASSETS_DIR}/GameData")
else()
    set(GAMEDATA_DEST "${OUTPUT_BASE_DIR}/GameData")
endif()

# The web package (GAMEDATA_BUNDLES, Emscripten only): GameData/ (preloaded) and bundles/ (downloaded at run time).
# Shared finalize: next to the shared GameData; per-platform finalize: in the platform's output folder.
if(GAMEDATA_BUNDLES AND EMSCRIPTEN)
    if(SKIP_GAMEDATA_FINALIZE)
        set(GAMEDATA_WEB_DIR "${GAMEDATA_SHARED_DIR}.web")
    else()
        set(GAMEDATA_WEB_DIR "${OUTPUT_BASE_DIR}/GameData.web")
    endif()
    set(GAMEDATA_WEB_OUT "${GAMEDATA_WEB_DIR}")
endif()

include(${ENGINE_ROOT}/BuildScripts/GameDataPackage.cmake)

if(GAMEDATA_BUNDLES AND EMSCRIPTEN)
    # bundles/ goes next to main.html; the base files are preloaded from GAMEDATA_WEB_DIR/GameData at link time.
    add_custom_command(
        TARGET ${GAME_TARGET_NAME}
        POST_BUILD

        COMMAND ${CMAKE_COMMAND} -E remove_directory "$<TARGET_FILE_DIR:${GAME_TARGET_NAME}>/bundles"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${GAMEDATA_WEB_DIR}/bundles" "$<TARGET_FILE_DIR:${GAME_TARGET_NAME}>/bundles"

        VERBATIM
    )
endif()

if(SKIP_GAMEDATA_FINALIZE)

    if(EMSCRIPTEN)
        # Nothing to do — the Emscripten link step preloads GAMEDATA_SHARED_DIR
        # (or, with GAMEDATA_BUNDLES, GAMEDATA_WEB_DIR/GameData) directly
        # (cmake/platforms/emscripten.cmake), no copy needed, and no
        # per-platform GameData folder is created for this target.
        message(STATUS "SKIP_GAMEDATA_FINALIZE: Emscripten will preload GameData directly from ${GAMEDATA_SHARED_DIR}")
    else()
        # Cheap copy of the already-finalized shared folder into this
        # platform's own output directory. No Python, no re-finalizing.
        # (A missing shared folder is skipped, see CopyGameData.cmake.)
        add_custom_command(
            TARGET ${GAME_TARGET_NAME}
            POST_BUILD

            COMMAND ${CMAKE_COMMAND} -DSRC=${GAMEDATA_SHARED_DIR} -DDST=${GAMEDATA_DEST}
                    -P "${ENGINE_ROOT}/BuildScripts/CopyGameData.cmake"

            WORKING_DIRECTORY "${ENGINE_ROOT}"
            VERBATIM
        )
    endif()

else()

    find_package(Python3 COMPONENTS Interpreter REQUIRED)

    # Run AFTER the executable is fully linked — except for the Emscripten web package, which
    # --preload-file needs to exist at link time.
    if(GAMEDATA_BUNDLES AND EMSCRIPTEN)
        set(_gamedata_step PRE_LINK)
        set(_gamedata_args ${GAMEDATA_USED_ARGS} ${GAMEDATA_BUNDLE_ARGS})
    else()
        set(_gamedata_step POST_BUILD)
        set(_gamedata_args ${GAMEDATA_USED_ARGS})     # the web package is Emscripten-only
    endif()

    add_custom_command(
        TARGET ${GAME_TARGET_NAME}
        ${_gamedata_step}

        COMMAND ${CMAKE_COMMAND} -E echo "Finalizing Game Data..."

        COMMAND Python3::Interpreter
            "${GAMEDATA_SCRIPT}"
            "${GAMEDATA_SOURCE}"
            "${GAMEDATA_DEST}"
            ${_gamedata_args}

        WORKING_DIRECTORY "${ENGINE_ROOT}"

        VERBATIM
    )

endif()
