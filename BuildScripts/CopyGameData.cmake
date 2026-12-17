# CopyGameData.cmake
#
# Copies the finalized shared GameData into a platform's output folder (the POST_BUILD step of
# PrepareGameData.cmake when SKIP_GAMEDATA_FINALIZE is on; also run by the build orchestrator
# for the bake target after the packaged finalize).
#
#   cmake -DSRC=<Build/<Game>/GameData> -DDST=<platform output>/GameData -P CopyGameData.cmake
#
# A missing SRC is not an error: the orchestrator builds the bake target before the packaged
# finalize (which needs that build's bake output), so its first build has nothing to copy yet.

cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED SRC OR NOT DEFINED DST)
    message(FATAL_ERROR "CopyGameData.cmake: pass -DSRC=... -DDST=...")
endif()

if(NOT IS_DIRECTORY "${SRC}")
    message(STATUS "CopyGameData: ${SRC} does not exist yet, nothing copied (the GameData is finalized after the bake)")
    return()
endif()

message(STATUS "Copying finalized GameData from ${SRC} ...")
file(REMOVE_RECURSE "${DST}")
file(COPY "${SRC}/" DESTINATION "${DST}")
