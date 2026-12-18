@echo off
setlocal EnableExtensions

:: NoxStudio's dependencies (Windows, x64):
::   1. the submodules vendors\NoxUI and vendors\NoxAudio;
::   2. NoxUI's own: NoxRHI (+ VMA-Hpp, D3D12MA, Slang), msdf-atlas-gen, vcpkg with glm, yaml-cpp, freetype, SDL3, stb, ThorVG
::      (NoxUI's scripts\install_dependencies.bat, run as it is);
::   3. NoxAudio's: miniaudio and the Steam Audio SDK 4.8.1 into vendors\NoxAudio\vendors (its glm and yaml-cpp come from NoxUI's vcpkg).
:: Set NOXSTUDIO_NO_PAUSE=1 to skip the pause at the end.

for %%I in ("%~dp0..") do set "ROOT_DIR=%%~fI"
set "NOXUI_DIR=%ROOT_DIR%\vendors\NoxUI"
set "NOXAUDIO_VENDORS=%ROOT_DIR%\vendors\NoxAudio\vendors"

echo ============================================================================
echo Installing NoxStudio dependencies
echo ============================================================================

:: ----------------------------------------------------------------------------
:: 1. Submodules
:: ----------------------------------------------------------------------------
echo [1/3] Fetching the submodules NoxUI and NoxAudio...
pushd "%ROOT_DIR%"
git submodule update --init --recursive
if errorlevel 1 (
    popd
    echo ERROR: git submodule update failed.
    goto :fail
)
popd

:: ----------------------------------------------------------------------------
:: 2. NoxUI's dependencies (its own script)
:: ----------------------------------------------------------------------------
echo [2/3] NoxUI's dependencies ^(NoxRHI, Slang, msdf-atlas-gen, vcpkg packages^)...
set "NOXUI_NO_PAUSE=1"
call "%NOXUI_DIR%\scripts\install_dependencies.bat"
if errorlevel 1 (
    echo ERROR: NoxUI's install_dependencies.bat failed.
    goto :fail
)

:: ----------------------------------------------------------------------------
:: 3. NoxAudio's miniaudio and Steam Audio SDK
:: ----------------------------------------------------------------------------
if not exist "%NOXAUDIO_VENDORS%" mkdir "%NOXAUDIO_VENDORS%"

set "MINIAUDIO_DIR=%NOXAUDIO_VENDORS%\miniaudio"
if not exist "%MINIAUDIO_DIR%\miniaudio.h" (
    echo [3/3] Cloning miniaudio into "%MINIAUDIO_DIR%"...
    if exist "%MINIAUDIO_DIR%" rmdir /s /q "%MINIAUDIO_DIR%"
    git clone --depth 1 https://github.com/mackron/miniaudio.git "%MINIAUDIO_DIR%"
    if errorlevel 1 (
        echo ERROR: Failed to clone miniaudio.
        goto :fail
    )
) else (
    echo [3/3] miniaudio already present, skipping.
)

set "STEAMAUDIO_VERSION=4.8.1"
set "STEAMAUDIO_URL=https://github.com/ValveSoftware/steam-audio/releases/download/v%STEAMAUDIO_VERSION%/steamaudio_%STEAMAUDIO_VERSION%.zip"
set "STEAMAUDIO_DIR=%NOXAUDIO_VENDORS%\steamaudio"
set "STEAMAUDIO_ZIP=%TEMP%\noxstudio-steamaudio-%STEAMAUDIO_VERSION%.zip"
if not exist "%STEAMAUDIO_DIR%\include\phonon.h" (
    echo       Downloading Steam Audio SDK v%STEAMAUDIO_VERSION%...
    curl -fSL "%STEAMAUDIO_URL%" -o "%STEAMAUDIO_ZIP%"
    if errorlevel 1 (
        echo ERROR: Failed to download Steam Audio SDK from %STEAMAUDIO_URL%.
        goto :fail
    )
    if exist "%STEAMAUDIO_DIR%" rmdir /s /q "%STEAMAUDIO_DIR%"
    echo       Extracting Steam Audio SDK into "%NOXAUDIO_VENDORS%"...
    tar -xf "%STEAMAUDIO_ZIP%" -C "%NOXAUDIO_VENDORS%"
    if errorlevel 1 (
        if exist "%STEAMAUDIO_ZIP%" del /q "%STEAMAUDIO_ZIP%"
        if exist "%STEAMAUDIO_DIR%" rmdir /s /q "%STEAMAUDIO_DIR%"
        echo ERROR: Failed to extract the Steam Audio SDK archive.
        goto :fail
    )
    if exist "%STEAMAUDIO_ZIP%" del /q "%STEAMAUDIO_ZIP%"
    if not exist "%STEAMAUDIO_DIR%\include\phonon.h" (
        echo ERROR: Steam Audio SDK extracted but "%STEAMAUDIO_DIR%\include\phonon.h" was not found.
        goto :fail
    )
) else (
    echo       Steam Audio SDK already present, skipping.
)

echo.
echo All NoxStudio dependencies are ready. Next: scripts\setup_build.bat
if /i not "%NOXSTUDIO_NO_PAUSE%"=="1" pause
exit /b 0

:fail
echo.
echo Dependency installation failed.
if /i not "%NOXSTUDIO_NO_PAUSE%"=="1" pause
exit /b 1
