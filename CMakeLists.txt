cmake_minimum_required(VERSION 3.25)

# One vcpkg for everything: NoxUI's (scripts/install_dependencies.bat installs glm, yaml-cpp, freetype, SDL3, stb, ThorVG there --
# NoxAudio needs only glm and yaml-cpp, which it has).
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vendors/NoxUI/vendors/vcpkg/scripts/buildsystems/vcpkg.cmake")
    set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_SOURCE_DIR}/vendors/NoxUI/vendors/vcpkg/scripts/buildsystems/vcpkg.cmake" CACHE STRING "Vcpkg toolchain file")
endif()

project(NoxStudio VERSION 0.1.0 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Compile a project's files in parallel (Visual Studio + ClangCL needs the multi-tool task; MSVC's own compiler /MP).
if(CMAKE_GENERATOR MATCHES "Visual Studio")
    set(CMAKE_VS_GLOBALS "UseMultiToolTask=true" "EnforceProcessCountAcrossBuilds=true")
endif()
if(MSVC AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/MP>)
endif()

option(NOXSTUDIO_BUILD_APP "Build the NoxStudio program (needs NoxUI's SDL3 and NoxRHI backends)" ON)
option(NOXSTUDIO_BUILD_TESTS "Build NoxStudioTests (the player and session, without a window or an audio device)" ON)

foreach(_lib NoxUI NoxAudio)
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vendors/${_lib}/CMakeLists.txt")
        message(FATAL_ERROR "vendors/${_lib} is empty. Run scripts\\install_dependencies.bat (it fetches the submodules) or: git submodule update --init")
    endif()
endforeach()

# ---- NoxUI (SDL3 window + NoxRHI renderer backends); no examples, editor, tests or video ----
set(NOXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(NOXUI_BUILD_EDITOR OFF CACHE BOOL "" FORCE)
set(NOXUI_BUILD_EDITOR_APP OFF CACHE BOOL "" FORCE)
set(NOXUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(NOXUI_BUILD_FFMPEG_VIDEO_BACKEND OFF CACHE BOOL "" FORCE)
set(NOXUI_BUILD_SDL3_BACKEND ${NOXSTUDIO_BUILD_APP} CACHE BOOL "" FORCE)
set(NOXUI_BUILD_NOXRHI_BACKEND ${NOXSTUDIO_BUILD_APP} CACHE BOOL "" FORCE)
add_subdirectory(vendors/NoxUI)

# ---- NoxAudio (songs, instruments, MIDI, WAV); its miniaudio and Steam Audio in vendors/NoxAudio/vendors ----
set(NOXAUDIO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(vendors/NoxAudio)

# Steam Audio's phonon next to a program (NoxAudio links it). Its paths are worked out here from the cache variable
# NOXAUDIO_STEAMAUDIO_DIR: NoxAudio's own noxaudio_copy_runtime reads variables of NoxAudio's folder, empty when it is called from here.
function(noxstudio_copy_phonon target)
    if(WIN32)
        set(_phonon "${NOXAUDIO_STEAMAUDIO_DIR}/lib/windows-x64/phonon.dll")
    elseif(APPLE)
        set(_phonon "${NOXAUDIO_STEAMAUDIO_DIR}/lib/osx/libphonon.dylib")
        set_target_properties(${target} PROPERTIES BUILD_RPATH "@loader_path" INSTALL_RPATH "@loader_path")
    else()
        set(_phonon "${NOXAUDIO_STEAMAUDIO_DIR}/lib/linux-x64/libphonon.so")
        set_target_properties(${target} PROPERTIES BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
    endif()
    if(NOT EXISTS "${_phonon}")
        message(FATAL_ERROR "Steam Audio's library was not found at '${_phonon}'. Run scripts\\install_dependencies.bat first.")
    endif()
    add_custom_command(TARGET ${target} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_phonon}" "$<TARGET_FILE_DIR:${target}>")
endfunction()

# ---- NoxStudioCore: the player (audio device, stems, mixing, meters) and the session (song, mixer, render, export) ----
add_library(NoxStudioCore STATIC
    src/Studio/StudioPlayer.h
    src/Studio/StudioPlayer.cpp
    src/Studio/StudioSession.h
    src/Studio/StudioSession.cpp
    src/Studio/StudioDocument.h
    src/Studio/StudioDocument.cpp
    src/Studio/StudioDrivers.h
    src/Studio/StudioDrivers.cpp
    src/Studio/StudioCards.h
    src/Studio/StudioCards.cpp
    src/Studio/StudioInstruments.h
    src/Studio/StudioInstruments.cpp
)
target_include_directories(NoxStudioCore PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
# (StudioPlayer.cpp opens the audio device with miniaudio's own header; NoxAudio compiles miniaudio's implementation)
target_include_directories(NoxStudioCore PRIVATE "${NOXAUDIO_MINIAUDIO_DIR}")
target_link_libraries(NoxStudioCore PUBLIC NoxAudio::Core)
if(MSVC)
    target_compile_definitions(NoxStudioCore PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# ---- NoxStudio: the program ----
if(NOXSTUDIO_BUILD_APP)
    add_executable(NoxStudio
        src/main.cpp
        src/App/StudioWindow.h
        src/App/StudioWindow.cpp
        src/App/StudioDial.h
        src/App/StudioGraph.h
        src/App/StudioGraph.cpp
        src/App/StudioInstrumentArt.h
        src/App/StudioInstrumentArt.cpp
        src/App/StudioPanels.h
        src/App/StudioPanels.cpp
        src/App/StudioPianoRoll.h
        src/App/StudioPianoRoll.cpp
    )
    target_link_libraries(NoxStudio PRIVATE NoxStudioCore NoxUI::Core NoxUI::SDL3 NoxUI::NoxRHI NoxRHI::RenderGraph)
    set_property(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" PROPERTY VS_STARTUP_PROJECT NoxStudio)
    set_target_properties(NoxStudio PROPERTIES VS_DEBUGGER_WORKING_DIRECTORY "$<TARGET_FILE_DIR:NoxStudio>")

    # What the program needs next to it: SDL3, Slang (NoxUI compiles its UI shader at start-up), NoxRHI when it is a DLL, Steam
    # Audio's phonon (NoxAudio links it), the UI shader and NoxStudio's assets (theme, fonts, icons).
    set(_noxrhi_dir "${NOXRHI_DIR}")
    if(NOT _noxrhi_dir)
        set(_noxrhi_dir "${CMAKE_CURRENT_SOURCE_DIR}/vendors/NoxUI/vendors/NoxRHI")
    endif()
    if(WIN32)
        # NoxUI finds SDL3 in its own folder, and an imported target is only visible in the folder that found it: find it here too.
        find_package(SDL3 CONFIG REQUIRED)
        add_custom_command(TARGET NoxStudio POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:SDL3::SDL3> $<TARGET_FILE_DIR:NoxStudio>)
        if(TARGET NoxRHI AND NOT NRI_STATIC_LIBRARY)
            add_custom_command(TARGET NoxStudio POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:NoxRHI> $<TARGET_FILE_DIR:NoxStudio>)
        endif()
        if(EXISTS "${_noxrhi_dir}/vendors/slang/bin/slang.dll")
            file(GLOB _slang_dlls "${_noxrhi_dir}/vendors/slang/bin/*.dll")
            foreach(_dll ${_slang_dlls})
                add_custom_command(TARGET NoxStudio POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_dll}" $<TARGET_FILE_DIR:NoxStudio>)
            endforeach()
            file(GLOB _slang_modules LIST_DIRECTORIES true "${_noxrhi_dir}/vendors/slang/bin/slang-standard-module-*")
            foreach(_module ${_slang_modules})
                get_filename_component(_module_name "${_module}" NAME)
                add_custom_command(TARGET NoxStudio POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${_module}" "$<TARGET_FILE_DIR:NoxStudio>/${_module_name}")
            endforeach()
        endif()
    endif()
    # (SDL3's, FreeType's, yaml-cpp's and ThorVG's DLLs are also copied by vcpkg's toolchain, which copies the DLLs a program loads)
    noxstudio_copy_phonon(NoxStudio)
    add_custom_command(TARGET NoxStudio POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/vendors/NoxUI/shaders" "$<TARGET_FILE_DIR:NoxStudio>/shaders"
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/assets" "$<TARGET_FILE_DIR:NoxStudio>/assets"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md" "$<TARGET_FILE_DIR:NoxStudio>/THIRD_PARTY_NOTICES.md")
endif()

# ---- NoxStudioTests: the player and the session without a window or an audio device ----
if(NOXSTUDIO_BUILD_TESTS)
    enable_testing()
    add_executable(NoxStudioTests tests/StudioTests.cpp)
    target_link_libraries(NoxStudioTests PRIVATE NoxStudioCore)
    noxstudio_copy_phonon(NoxStudioTests)
    add_test(NAME NoxStudioTests COMMAND NoxStudioTests)
endif()
