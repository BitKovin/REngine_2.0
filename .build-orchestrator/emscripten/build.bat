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
echo === [emscripten] Build directory already configured, matching args — skipping reconfigure ===

echo === Building [emscripten] ===
cmake --build "F:\Git\SdlWasmEngine\build\emscripten" --config Release
if errorlevel 1 exit /b 1

exit /b 0
