# GameDataPackage.cmake
#
# The optional packaging options of finalize_gamedata.py (Docs/PACKAGING.md), shared by
# PrepareGameData.cmake (the per-platform build) and RunGameDataFinalize.cmake (the one-time
# finalize of the orchestrator). Both are driven by the per-map file lists of the bake.
#
# Options (all default OFF/empty, so nothing changes unless asked):
#   GAMEDATA_USED_ONLY       delete every GameData file no map list mentions (everything under shaders/ stays)
#   GAMEDATA_BUNDLES         also write the web package: base files + zip bundles grouped by usage
#                            (consumed by the Emscripten build; ignored by every other platform)
#   GAMEDATA_MENU_MAP        map whose files are the first download of the web package
#                            (default: the files every map reads)
#   GAMEDATA_LEVEL_ORDER     comma separated maps a web build downloads first in the background
#   GAMEDATA_BUNDLE_MIN_MB   bundles below this size are merged (default 1)
#   GAMEDATA_BAKE_DIR        where the bake wrote Bake/maps (default ENGINE_BAKE_DIR, else Build/<GAME_NAME>/Bake)
#
# Inputs from the includer: ENGINE_ROOT, GAME_NAME, GAMEDATA_WEB_OUT (where the web package goes).
# Outputs, two separate argument lists for finalize_gamedata.py so a caller can leave the web package out:
#   GAMEDATA_USED_ARGS     the used-only part
#   GAMEDATA_BUNDLE_ARGS   the web package part

set(GAMEDATA_USED_ARGS "")
set(GAMEDATA_BUNDLE_ARGS "")

if(NOT GAMEDATA_BAKE_DIR)
    if(ENGINE_BAKE_DIR)
        set(GAMEDATA_BAKE_DIR "${ENGINE_BAKE_DIR}")
    else()
        set(GAMEDATA_BAKE_DIR "${ENGINE_ROOT}/Build/${GAME_NAME}/Bake")
    endif()
endif()

if(NOT GAMEDATA_BUNDLE_MIN_MB)
    set(GAMEDATA_BUNDLE_MIN_MB 1)
endif()

if(GAMEDATA_USED_ONLY)
    list(APPEND GAMEDATA_USED_ARGS --used-from "${GAMEDATA_BAKE_DIR}/maps" --used-only)
endif()

if(GAMEDATA_BUNDLES)
    if(NOT GAMEDATA_USED_ONLY)
        list(APPEND GAMEDATA_BUNDLE_ARGS --used-from "${GAMEDATA_BAKE_DIR}/maps")
    endif()
    list(APPEND GAMEDATA_BUNDLE_ARGS --bundles-out "${GAMEDATA_WEB_OUT}" --bundle-min-mb "${GAMEDATA_BUNDLE_MIN_MB}")
    if(GAMEDATA_MENU_MAP)
        list(APPEND GAMEDATA_BUNDLE_ARGS --menu-map "${GAMEDATA_MENU_MAP}")
    endif()
    if(GAMEDATA_LEVEL_ORDER)
        list(APPEND GAMEDATA_BUNDLE_ARGS --level-order "${GAMEDATA_LEVEL_ORDER}")
    endif()
endif()
