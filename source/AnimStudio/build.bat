@echo off
rem Builds Anim Studio, the editor of animation graphs, into Build\anim_studio_vs.
rem
rem   build.bat          Release
rem   build.bat debug    Debug
rem
rem Needs Visual Studio 2022 with C++ and Qt 6.5 or newer for MSVC 64-bit. Qt is looked for in C:\Qt to G:\Qt;
rem if it is somewhere else, set ANIMSTUDIO_QT_DIR to it, for example E:\Libs\Qt\6.11.1\msvc2022_64.
setlocal

rem Started with a double click, the window has to stay open to be read. Only Explorer starts it as "path" " ".
set "WAIT="
echo "%cmdcmdline:"='%" | "%SystemRoot%\System32\find.exe" /i "%~nx0' '" >nul && set "WAIT=1"

set "PRESET=release"
set "CONFIG=Release"
if "%~1"=="" goto find_cmake
if /i "%~1"=="release" goto find_cmake
if /i not "%~1"=="debug" (
    echo Unknown option "%~1". Use: build.bat [debug]
    goto failed
)
set "PRESET=debug"
set "CONFIG=Debug"

:find_cmake
set "CMAKE="
for /f "delims=" %%C in ('%SystemRoot%\System32\where.exe cmake 2^>nul') do if not defined CMAKE set "CMAKE=%%C"
if defined CMAKE goto find_qt
rem Visual Studio has a CMake of its own.
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" for /f "delims=" %%C in ('"%VSWHERE%" -latest -products * -find Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe') do set "CMAKE=%%C"
if defined CMAKE goto find_qt
echo CMake was not found. Install it from https://cmake.org or add "C++ CMake tools" in the Visual Studio Installer.
goto failed

:find_qt
rem All that are found are given to CMake, which takes the first one that is new enough.
set "QT=%ANIMSTUDIO_QT_DIR%"
if defined QT goto configure
for %%D in (C D E F G) do for /d %%V in (%%D:\Qt\6.*) do for /d %%K in ("%%V\msvc*_64") do call :add_qt "%%~K"
if defined QT goto configure
echo Qt 6 for MSVC 64-bit was not found in C:\Qt to G:\Qt.
echo Install it, or set ANIMSTUDIO_QT_DIR to its folder, for example E:\Libs\Qt\6.11.1\msvc2022_64.
goto failed

:configure
rem The presets are looked for in the current folder.
cd /d "%~dp0"
for %%B in ("%~dp0..\..\Build\anim_studio_vs\%CONFIG%\AnimStudio.exe") do set "PROGRAM=%%~fB"

rem A program that runs cannot be written over, and the linker says so only at the very end.
if exist "%PROGRAM%" 2>nul (>>"%PROGRAM%" (call )) || (
    echo Anim Studio is running. Close it and build again.
    goto failed
)

"%CMAKE%" --preset windows "-DCMAKE_PREFIX_PATH=%QT:\=/%"
if errorlevel 1 goto failed
"%CMAKE%" --build --preset %PRESET% --target AnimStudio --parallel 8
if errorlevel 1 goto failed

echo.
echo Done: %PROGRAM%
if defined WAIT pause
exit /b 0

:failed
echo.
echo Anim Studio was NOT built.
if defined WAIT pause
exit /b 1

:add_qt
if exist "%~1\lib\cmake\Qt6\Qt6Config.cmake" if defined QT (set "QT=%QT%;%~1") else (set "QT=%~1")
exit /b 0
