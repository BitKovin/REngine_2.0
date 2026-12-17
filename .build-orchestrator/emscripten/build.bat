@echo off
setlocal enabledelayedexpansion

echo === Activating Emscripten environment ===
call "F:\Tools\emsdk\emsdk_env.bat"
set "PATH=C:\Users\bogda_\AppData\Local\Programs\Python\Python312;%PATH%"
if errorlevel 1 (
  echo Failed to activate build environment.
  exit /b 1
)

export CMAKE_BUILD_PARALLEL_LEVEL=5
echo === Configuring [emscripten] ===
emcmake cmake -S "F:\Git\SdlWasmEngine" -B "F:\Git\SdlWasmEngine\build\emscripten" -G "Ninja" -DCMAKE_BUILD_TYPE=Release -DGAME_NAME="StealthAction" -DSKIP_GAMEDATA_FINALIZE=1 -DENGINE_RSCRIPT_AOT=ON -DGAMEDATA_USED_ONLY=1 -DGAMEDATA_BUNDLES=1 -DGAMEDATA_BUNDLE_MIN_MB=1
if errorlevel 1 exit /b 1

echo === Building [emscripten] ===
cmake --build "F:\Git\SdlWasmEngine\build\emscripten" --config Release
if errorlevel 1 exit /b 1

exit /b 0
