@echo off
setlocal EnableExtensions

:: Generates build\NoxStudio.slnx (Visual Studio 18 2026, ClangCL) with NoxUI's vcpkg.
:: "--msvc" as the first argument: Microsoft's own compiler instead of ClangCL; further arguments go to CMake.
:: Set NOXSTUDIO_NO_PAUSE=1 to skip the pause at the end.

for %%I in ("%~dp0..") do set "ROOT_DIR=%%~fI"
set "BUILD_DIR=%ROOT_DIR%\build"
set "VCPKG_TOOLCHAIN=%ROOT_DIR%\vendors\NoxUI\vendors\vcpkg\scripts\buildsystems\vcpkg.cmake"

set "TOOLSET_ARGS=-T ClangCL"
if /i "%~1"=="--msvc" (
    set "TOOLSET_ARGS="
    shift
)

set "EXTRA_ARGS="
:collect_args
if "%~1"=="" goto :args_done
set "EXTRA_ARGS=%EXTRA_ARGS% %1"
shift
goto :collect_args
:args_done

if not exist "%VCPKG_TOOLCHAIN%" (
    echo vcpkg was not found at "%VCPKG_TOOLCHAIN%".
    echo Run scripts\install_dependencies.bat first.
    if /i not "%NOXSTUDIO_NO_PAUSE%"=="1" pause
    exit /b 1
)

cmake -S "%ROOT_DIR%" -B "%BUILD_DIR%" -G "Visual Studio 18 2026" %TOOLSET_ARGS% -A x64 -DCMAKE_TOOLCHAIN_FILE="%VCPKG_TOOLCHAIN%" -DVCPKG_TARGET_TRIPLET=x64-windows %EXTRA_ARGS%
if errorlevel 1 (
    echo.
    echo CMake configuration failed. Make sure you ran scripts\install_dependencies.bat first.
    if /i not "%NOXSTUDIO_NO_PAUSE%"=="1" pause
    exit /b 1
)

echo.
echo Solution generated: "%BUILD_DIR%\NoxStudio.slnx"
echo Open it in Visual Studio 2026 or JetBrains Rider, pick the NoxStudio project and build / run it.
if /i not "%NOXSTUDIO_NO_PAUSE%"=="1" pause
exit /b 0
