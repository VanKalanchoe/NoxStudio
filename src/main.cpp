// NoxStudio: the window (SDL3), the GPU (NoxRHI, NoxUI's backend), the audio device (StudioPlayer, miniaudio) and the operating
// system's file dialogs around StudioWindow. Modelled on NoxUI's example examples/UIDemo/main.cpp (the same device, swapchain,
// render graph and NoxUI backend calls), without the demo's profiling and UI texture cache.
//
//   NoxStudio [--vulkan | --d3d12] [--vsync-off] [--data <folder>] [song.nsong | file.mid]
#define SDL_MAIN_USE_CALLBACKS 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#ifdef __APPLE__
#include <SDL3/SDL_metal.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <NRIHPP/NRI.hpp>
#include <NRIRenderGraph/RenderGraph.h>

#include <NoxUI/NoxUI.h>
#include <NoxUI/Backends/noxui_impl_noxrhi.h>
#include <NoxUI/Backends/noxui_impl_sdl3.h>
#include <NoxUI/Widgets/UITextInput.h>

#include "App/StudioWindow.h"
#include "Studio/StudioPlayer.h"
#include "Studio/StudioSession.h"

namespace
{
    constexpr uint32_t kFramesInFlight = 2;
    constexpr uint32_t kSampleRate = 48000;

    void NRI_CALL OnNriLog(NriLogLevel level, const char* message, void*)
    {
        if (level == NRI_LOG_INFO)
            return;
        std::fprintf(stderr, "[NoxStudio][%s] %s\n", level == NRI_LOG_ERROR ? "ERROR" : "WARN", message);
    }

    void OnUILog(NoxUI::LogLevel level, std::string_view message)
    {
        if (level == NoxUI::LogLevel::Info)
            return;
        std::fprintf(stderr, "[NoxStudio][UI] %.*s\n", static_cast<int>(message.size()), message.data());
    }

    nri::NativeWindowHandle WindowHandle(SDL_Window* window, NriGraphicsAPI api, SDL_MetalView* outMetalView)
    {
        nri::NativeWindowHandle handle{};
#ifdef _WIN32
        (void)api;
        (void)outMetalView;
        handle.type = NRI_WINDOW_SYSTEM_WIN32;
        handle.hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#elif defined(__APPLE__)
        if (api == NRI_GRAPHICS_API_METAL)
        {
            *outMetalView = SDL_Metal_CreateView(window);
            handle.type = NRI_WINDOW_SYSTEM_METAL;
            handle.hwnd = *outMetalView ? SDL_Metal_GetLayer(*outMetalView) : nullptr;
        }
#else
        (void)window;
        (void)api;
        (void)outMetalView;
#endif
        return handle;
    }

    // Assets and shaders sit next to the program (CMake copies them there); a path that exists from the working folder is kept.
    std::filesystem::path ResolveAssetPath(const std::filesystem::path& relative)
    {
        std::error_code ec;
        if (relative.is_absolute() || std::filesystem::exists(relative, ec))
            return relative;
        if (const char* base = SDL_GetBasePath())
        {
            const std::filesystem::path candidate = std::filesystem::path(base) / relative;
            if (std::filesystem::exists(candidate, ec))
                return candidate;
        }
        return relative;
    }

    std::filesystem::path Utf8Path(const char* text)
    {
        const std::string s(text);
        return std::filesystem::path(std::u8string(s.begin(), s.end()));
    }

    std::string Utf8Text(const std::filesystem::path& path)
    {
        const std::u8string text = path.u8string();
        return std::string(text.begin(), text.end());
    }

    struct App
    {
        SDL_Window* window = nullptr;
        SDL_MetalView metalView = nullptr;
        NriGraphicsAPI api =
#if defined(_WIN32)
            NRI_GRAPHICS_API_D3D12;
#elif defined(__APPLE__)
            NRI_GRAPHICS_API_METAL;
#else
            NRI_GRAPHICS_API_VULKAN;
#endif
        int width = 1440;
        int height = 860;
        bool vsync = true;
        bool profileStartup = false;
        std::chrono::steady_clock::time_point appStartTime = std::chrono::steady_clock::now();
        bool needsResize = false;
        bool drawNext = true; // (the next frame is drawn even if the UI is idle: the swapchain is new)
        uint32_t frameNumber = 0;
        std::chrono::steady_clock::time_point lastFrame = std::chrono::steady_clock::now();
        bool uiInitialized = false;

        nri::Device device;
        nri::Swapchain swapchain;
        nri::DescriptorHeap resourceHeap;
        nri::DescriptorHeap samplerHeap;
        nri::RenderGraph renderGraph;

        NoxUI::UIContext uiContext;
        NoxUI::UIDrawList drawList;
        NoxUI::Ref<NoxUI::UITheme> theme;

        NoxStudio::StudioPlayer player;
        std::unique_ptr<NoxStudio::StudioSession> session;
        std::unique_ptr<NoxStudio::StudioDocument> document;
        std::unique_ptr<NoxStudio::StudioWindow> studio;
        std::string startFile;
        std::string dataFolder; // (--data: settings and autosaves there, for tests)
        bool quit = false;      // nothing left to ask

        // File dialogs answer on another thread on some systems: their paths wait here for the main thread.
        std::mutex pendingMutex;
        std::vector<std::function<void()>> pending;
        void Post(std::function<void()> action)
        {
            std::lock_guard<std::mutex> lock(pendingMutex);
            pending.push_back(std::move(action));
        }
        void RunPosted()
        {
            std::vector<std::function<void()>> actions;
            {
                std::lock_guard<std::mutex> lock(pendingMutex);
                actions.swap(pending);
            }
            for (auto& action : actions)
                action();
        }
    };

    // The filters live as long as the program (SDL reads them until the dialog answers).
    const SDL_DialogFileFilter kOpenFilters[] = { { "Songs and MIDI files", "nsong;mid;midi" }, { "Nox songs", "nsong" }, { "MIDI files", "mid;midi" } };
    const SDL_DialogFileFilter kSongFilters[] = { { "Nox song", "nsong" } };
    const SDL_DialogFileFilter kMidiFilters[] = { { "MIDI files", "mid;midi" } };
    const SDL_DialogFileFilter kWavFilters[] = { { "WAV audio", "wav" } };

    // A dialog's answer: the first path, or nothing (cancelled or failed) -- then `onPath` is not called.
    struct DialogRequest
    {
        App* app = nullptr;
        std::function<void(const std::filesystem::path&)> onPath;
        const char* forceExtension = nullptr; // (a save dialog: added when the name has no extension)
    };

    void SDLCALL OnDialogAnswer(void* userdata, const char* const* files, int)
    {
        std::unique_ptr<DialogRequest> request(static_cast<DialogRequest*>(userdata));
        if (!files)
        {
            const std::string error = SDL_GetError();
            request->app->Post([app = request->app, error]() { app->studio->SetStatus("The file dialog failed: " + error, true); });
            return;
        }
        if (!files[0])
            return; // (cancelled)
        std::filesystem::path path = Utf8Path(files[0]);
        if (request->forceExtension && !path.has_extension())
            path.replace_extension(request->forceExtension);
        request->app->Post([onPath = std::move(request->onPath), path]() { onPath(path); });
    }

    void ShowOpen(App& app, const SDL_DialogFileFilter* filters, int count, std::function<void(const std::filesystem::path&)> onPath)
    {
        auto* request = new DialogRequest{ &app, std::move(onPath), nullptr };
        const std::string folder = Utf8Text(app.document->DialogFolder() / ""); // (with the slash at its end: inside it, not the folder itself)
        SDL_ShowOpenFileDialog(&OnDialogAnswer, request, app.window, filters, count, folder.c_str(), false);
    }

    void ShowSave(App& app, const SDL_DialogFileFilter* filters, int count, const char* extension, const std::string& suggestedName,
                  std::function<void(const std::filesystem::path&)> onPath)
    {
        auto* request = new DialogRequest{ &app, std::move(onPath), extension };
        SDL_ShowSaveFileDialog(&OnDialogAnswer, request, app.window, filters, count, suggestedName.empty() ? nullptr : suggestedName.c_str());
    }

    std::string SuggestedName(const NoxStudio::StudioSession& session, const char* extension)
    {
        std::string name = session.Song().Name.empty() ? std::string("Song") : session.Song().Name;
        for (char& c : name)
            if (std::strchr("\\/:*?\"<>|", c))
                c = '_';
        return name + extension;
    }

    void InitUI(App& app)
    {
        auto stamp = [&](const char* label, auto& prev)
        {
            const auto now = std::chrono::steady_clock::now();
            if (app.profileStartup)
                std::fprintf(stdout, "[Startup] %-28s %6.1f ms (total %6.1f ms)\n", label,
                             std::chrono::duration<double, std::milli>(now - prev).count(),
                             std::chrono::duration<double, std::milli>(now - app.appStartTime).count());
            prev = now;
        };
        auto t = std::chrono::steady_clock::now();

        NoxUI::SetLogCallback(OnUILog);
        NoxUI::UIFont::SetPathResolver(ResolveAssetPath);
        if (const char* base = SDL_GetBasePath())
            NoxUI::UIFont::SetCacheDirectory(std::filesystem::path(base) / "font_cache_noxstudio");
        NoxUI::UIFont::SetDefaultFontPath(ResolveAssetPath("assets/fonts/inter/Inter-Regular.ttf"));
        for (const char* weight : { "Regular", "Medium", "SemiBold", "Bold", "Italic" })
            NoxUI::UIFont::RegisterFontPath(weight, ResolveAssetPath(std::string("assets/fonts/inter/Inter-") + weight + ".ttf"));
        NoxUI::UISvgIcons::Get().AddIconSet("lucide", ResolveAssetPath("assets/Icons/lucide"));

        app.theme = NoxUI::UITheme::CreateDefault();
        const std::filesystem::path themePath = ResolveAssetPath("assets/themes/NoxStudio.nstyle");
        if (!app.theme->LoadFromFile(themePath))
            std::fprintf(stderr, "[NoxStudio] could not load the theme %s\n", themePath.string().c_str());
        app.uiContext.SetTheme(app.theme);
        stamp("Theme + icon registration", t);

        NoxUI_ImplSDL3_Init(app.window, app.uiContext, nullptr);
        NoxUI_ImplNoxRHI_Init({
            .device = &app.device,
            .resourceHeap = &app.resourceHeap,
            .samplerHeap = &app.samplerHeap,
            .samplerSlot = 0,
            .colorFormat = NRI_FORMAT_SURFACE,
            .framesInFlight = kFramesInFlight,
            .linearColorOutput = true,
            .shaderPath = ResolveAssetPath("shaders/UIPrimitives.slang").string(),
            .viewportManager = nullptr
        });
        stamp("NoxUI_ImplNoxRHI_Init", t);

        NoxUI::UIFont::GetDefault(); // (the default font's atlas built and uploaded before the first frame)
        stamp("Font: Regular", t);
        for (const char* weight : { "Medium", "SemiBold", "Bold" })
        {
            NoxUI::UIFont::GetFont(weight);
            stamp(weight, t);
        }

        app.session = std::make_unique<NoxStudio::StudioSession>(app.player);
        NoxStudio::StudioSession::SetAssetRoot(ResolveAssetPath("assets"));
        std::filesystem::path data = Utf8Path(app.dataFolder.c_str());
        if (data.empty())
            if (char* folder = SDL_GetPrefPath(nullptr, "NoxStudio"))
            {
                data = Utf8Path(folder);
                SDL_free(folder);
            }
        const char* documents = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS);
        app.document = std::make_unique<NoxStudio::StudioDocument>(*app.session, data, (documents ? Utf8Path(documents) : data) / "NoxStudio" / "Songs");
        NoxStudio::StudioWindowHost host;
        host.ShowOpen = [&app]()
        {
            ShowOpen(app, kOpenFilters, 3, [&app](const std::filesystem::path& path) { app.studio->OpenFile(path); });
        };
        host.ShowSaveSong = [&app](const std::filesystem::path& suggested, std::function<void(const std::filesystem::path&)> onPath)
        {
            ShowSave(app, kSongFilters, 1, ".nsong", Utf8Text(suggested), std::move(onPath));
        };
        host.SetTitle = [&app](const std::string& title) { SDL_SetWindowTitle(app.window, title.c_str()); };
        host.ShowLoadSample = [&app]()
        {
            static const SDL_DialogFileFilter kSampleFilters[] = { { "Audio samples", "wav;flac;ogg;mp3;vag" } };
            ShowOpen(app, kSampleFilters, 1, [&app](const std::filesystem::path& path) { app.studio->LoadSample(path); });
        };
        host.ShowExportWav = [&app]()
        {
            ShowSave(app, kWavFilters, 1, ".wav", SuggestedName(*app.session, ".wav"),
                     [&app](const std::filesystem::path& path) { app.studio->ExportWav(path); });
        };
        host.ShowExportMidi = [&app]()
        {
            ShowSave(app, kMidiFilters, 1, ".mid", SuggestedName(*app.session, ".mid"),
                     [&app](const std::filesystem::path& path) { app.studio->ExportMidi(path); });
        };
        host.Quit = [&app]()
        {
            app.quit = true;
            SDL_Event quit{};
            quit.type = SDL_EVENT_QUIT;
            SDL_PushEvent(&quit);
        };
        host.DataFolder = data;
        app.studio = std::make_unique<NoxStudio::StudioWindow>(app.uiContext, *app.session, app.player, *app.document, std::move(host));
        app.uiContext.SetRoot(app.studio->Root());
        stamp("StudioWindow build", t);

        std::string error;
        if (!app.player.OpenDevice(kSampleRate, error))
            app.studio->SetStatus("No audio device: " + error + " (File > Export WAV still works)", true);
        stamp("Audio OpenDevice", t);
        if (!app.startFile.empty())
            app.studio->OpenFile(Utf8Path(app.startFile.c_str()));
        else
            app.studio->OpenDemo("Hearth & Quests (Grand Waltz)");
        app.studio->OfferRecovery();
        app.uiInitialized = true;
    }

    void ShutdownUI(App& app)
    {
        if (!app.uiInitialized)
            return;
        app.player.CloseDevice(); // (no audio callback reads the stems after this)
        app.uiContext.SetRoot(nullptr);
        app.studio.reset();
        app.document.reset();
        app.session.reset();
        app.theme.reset();
        NoxUI_ImplNoxRHI_Shutdown();
        NoxUI_ImplSDL3_Shutdown();
        app.uiInitialized = false;
    }

    // The UI's keyboard focus is typing (a number being typed, a text field): Space and Home are its, not the transport's.
    bool UIIsTyping(const NoxUI::UIContext& context)
    {
        NoxUI::UIElement* focused = context.GetFocused();
        if (!focused)
            return false;
        if (dynamic_cast<NoxUI::UITextInput*>(focused))
            return true;
        if (auto* scalar = dynamic_cast<NoxUI::UIDragScalar*>(focused))
            return scalar->IsEditing();
        return false;
    }
}

SDL_AppResult SDL_AppInit(void** appstate, int argc, char** argv)
{
    auto app = std::make_unique<App>();
    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--vulkan") == 0 || std::strcmp(argv[i], "--vk") == 0)
            app->api = NRI_GRAPHICS_API_VULKAN;
        else if (std::strcmp(argv[i], "--d3d12") == 0 || std::strcmp(argv[i], "--dx12") == 0)
            app->api = NRI_GRAPHICS_API_D3D12;
        else if (std::strcmp(argv[i], "--vsync-off") == 0)
            app->vsync = false;
        else if (std::strcmp(argv[i], "--profile-startup") == 0)
            app->profileStartup = true;
        else if (std::strcmp(argv[i], "--data") == 0 && i + 1 < argc)
            app->dataFolder = argv[++i];
        else if (argv[i][0] != '-')
            app->startFile = argv[i];
    }

    if (!SDL_Init(SDL_INIT_VIDEO))
    {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return SDL_APP_FAILURE;
    }
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_MAXIMIZED; // (the graph, its panel and the mixer need the room)
#ifdef __APPLE__
    if (app->api == NRI_GRAPHICS_API_METAL)
        flags |= SDL_WINDOW_METAL;
#endif
    app->window = SDL_CreateWindow("NoxStudio", app->width, app->height, flags);
    if (!app->window)
    {
        std::fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        return SDL_APP_FAILURE;
    }
    SDL_SetWindowMinimumSize(app->window, 900, 480);
    SDL_GetWindowSizeInPixels(app->window, &app->width, &app->height);
    auto t0 = std::chrono::steady_clock::now();
    auto stampInit = [&](const char* label)
    {
        const auto now = std::chrono::steady_clock::now();
        if (app->profileStartup)
            std::fprintf(stdout, "[Startup] %-28s %6.1f ms (total %6.1f ms)\n", label,
                         std::chrono::duration<double, std::milli>(now - t0).count(),
                         std::chrono::duration<double, std::milli>(now - app->appStartTime).count());
        t0 = now;
    };
    if (app->profileStartup)
        std::fprintf(stdout, "[Startup] %-28s %6.1f ms\n", "SDL_Init + CreateWindow",
                     std::chrono::duration<double, std::milli>(t0 - app->appStartTime).count());

    try
    {
        nri::DeviceDesc deviceDesc{};
        deviceDesc.api = app->api;
        deviceDesc.window = WindowHandle(app->window, app->api, &app->metalView);
#ifndef NDEBUG
        deviceDesc.enableValidation = true;
#endif
        const std::string shaderCachePath = SDL_GetBasePath()
            ? (std::filesystem::path(SDL_GetBasePath()) / "shader_cache_noxstudio").string()
            : std::string("shader_cache_noxstudio");
        deviceDesc.shaderCacheDir = shaderCachePath.c_str();
        deviceDesc.logCallback = OnNriLog;
        app->device = nri::createDevice(deviceDesc);
        stampInit("nri::createDevice");
        app->swapchain = nri::createSwapchain(app->device, {
            .width = static_cast<uint32_t>(app->width),
            .height = static_cast<uint32_t>(app->height),
            .vsync = app->vsync
        });
        stampInit("nri::createSwapchain");
        app->resourceHeap = app->device.createDescriptorHeap({
            .type = NRI_DESCRIPTOR_HEAP_RESOURCE,
            .maxBufferDescriptors = 128,
            .maxImageDescriptors = 256
        });
        nri::SamplerDesc sampler{};
        sampler.magFilter = NRI_FILTER_LINEAR;
        sampler.minFilter = NRI_FILTER_LINEAR;
        sampler.addressModeU = NRI_SAMPLER_ADDRESS_CLAMP_TO_EDGE;
        sampler.addressModeV = NRI_SAMPLER_ADDRESS_CLAMP_TO_EDGE;
        sampler.addressModeW = NRI_SAMPLER_ADDRESS_CLAMP_TO_EDGE;
        sampler.maxLod = 1000.0f;
        app->samplerHeap = app->device.createDescriptorHeap({
            .type = NRI_DESCRIPTOR_HEAP_SAMPLER,
            .maxSamplerDescriptors = 8,
            .samplers = { sampler }
        });
        app->renderGraph.Initialize(app->device, app->resourceHeap, kFramesInFlight);
        stampInit("Heaps + RenderGraph");
        InitUI(*app);
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "[NoxStudio] start-up failed: %s\n", e.what());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "NoxStudio", e.what(), app->window);
        *appstate = app.release();
        return SDL_APP_FAILURE;
    }
    *appstate = app.release();
    return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppEvent(void* appstate, SDL_Event* event)
{
    App& app = *static_cast<App*>(appstate);
    bool usedByUI = false;
    if (app.uiInitialized)
        usedByUI = NoxUI_ImplSDL3_ProcessEvent(event, app.uiContext, nullptr);

    switch (event->type)
    {
    case SDL_EVENT_QUIT: // (SDL sends it too when the last window closes)
        if (app.quit || !app.studio)
            return SDL_APP_SUCCESS;
        app.studio->RequestQuit();
        break;
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        if (event->window.windowID == SDL_GetWindowID(app.window) && app.studio)
            app.studio->RequestQuit();
        break;
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_EXPOSED:
        SDL_GetWindowSizeInPixels(app.window, &app.width, &app.height);
        app.needsResize = event->type != SDL_EVENT_WINDOW_EXPOSED || app.needsResize;
        app.drawNext = true;
        break;
    case SDL_EVENT_DROP_FILE:
        if (app.studio && event->drop.data)
        {
            const std::filesystem::path path = Utf8Path(event->drop.data);
            std::string ext = path.extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ext == ".nsong" || ext == ".mid" || ext == ".midi")
                app.studio->OpenFile(path);
            else if (ext == ".wav" || ext == ".flac" || ext == ".ogg" || ext == ".mp3" || ext == ".vag")
                app.studio->LoadSample(path);
            else
                app.studio->SetStatus("Drop a song (.nsong), a MIDI file (.mid) or an audio sample (.wav, .flac, .ogg, .mp3, .vag): " + Utf8Text(path.filename()), true);
        }
        break;
    case SDL_EVENT_KEY_DOWN:
        if (app.studio && !usedByUI && !event->key.repeat && !UIIsTyping(app.uiContext))
        {
            // By the letter the key types, not its place: Ctrl+Z is the key labelled Z on QWERTZ and AZERTY keyboards too.
            const NoxUI::UIKey key = NoxUI::Detail::TranslateSDLKey(event->key.key, event->key.scancode);
            if (app.studio->HandleKey(static_cast<int>(key), NoxUI::Detail::TranslateSDLMods(event->key.mod)))
                app.uiContext.RequestRedraw();
        }
        break;
    default:
        break;
    }
    return SDL_APP_CONTINUE;
}

SDL_AppResult SDL_AppIterate(void* appstate)
{
    App& app = *static_cast<App*>(appstate);
    try
    {
        app.RunPosted();
        if (app.studio)
            app.studio->Tick();

        const auto now = std::chrono::steady_clock::now();
        const float dt = std::clamp(std::chrono::duration<float>(now - app.lastFrame).count(), 0.0001f, 0.1f);
        app.lastFrame = now;

        const bool minimized = (SDL_GetWindowFlags(app.window) & SDL_WINDOW_MINIMIZED) != 0;
        if (minimized || app.width <= 0 || app.height <= 0)
        {
            SDL_Delay(16);
            return SDL_APP_CONTINUE;
        }
        if (app.needsResize)
        {
            app.device.waitIdle();
            app.renderGraph.ReleaseResources();
            app.swapchain.reset();
            app.swapchain = nri::createSwapchain(app.device, {
                .width = static_cast<uint32_t>(app.width),
                .height = static_cast<uint32_t>(app.height),
                .vsync = app.vsync
            });
            app.needsResize = false;
            app.drawNext = true;
        }

        const nri::Extent2D extent = app.swapchain.getExtent();
        if (extent.width == 0 || extent.height == 0)
        {
            app.needsResize = true;
            SDL_Delay(16);
            return SDL_APP_CONTINUE;
        }

        // The UI first: an idle frame (nothing changed, the draw list as it was) needs no GPU work at all -- the window keeps showing
        // the last picture. Playing or rendering, keep 60 FPS smooth animations and live meters flowing without throttling.
        NoxUI_ImplSDL3_NewFrame(app.uiContext, nullptr);
        const bool activeMotion = app.player.IsPlaying() || (app.studio && (app.studio->IsRendering() || app.studio->IsExporting()));
        if (activeMotion)
        {
            app.uiContext.RequestRedraw();
            app.drawNext = true;
        }
        app.uiContext.UpdateAndRender(app.drawList, { static_cast<float>(extent.width), static_cast<float>(extent.height) }, dt);
        if (app.uiContext.WasLastFrameSkipped() && !app.drawNext && !activeMotion)
        {
            SDL_Delay(8);
            return SDL_APP_CONTINUE;
        }

        app.device.beginFrame(app.frameNumber);
        const uint32_t frameSlot = app.frameNumber % kFramesInFlight;
        uint32_t imageIndex = 0;
        if (app.swapchain.acquireNextImage(frameSlot, imageIndex) == NRI_FRAME_RESULT_RESIZE_REQUIRED)
        {
            app.needsResize = true;
            return SDL_APP_CONTINUE;
        }

        const NoxUI_NoxRHIDrawData drawData = NoxUI_ImplNoxRHI_PrepareDrawData(app.drawList, frameSlot);
        const NoxUI::UIColor clear = app.theme->GetToken("Surface0", { 0.12f, 0.14f, 0.19f, 1.0f });
        app.renderGraph.Reset({ app.frameNumber, extent, extent });
        app.renderGraph.AddPass("NoxUIUpload", nri::RGPassFlags::NeverCull,
            [](nri::RGBuilder&) {},
            [drawData](nri::RGPassContext& ctx) { NoxUI_ImplNoxRHI_CopyData(ctx.Cmd(), drawData); });
        app.renderGraph.AddPass("NoxUIOverlay", nri::RGPassFlags::Raster,
            [&](nri::RGBuilder& b)
            {
                b.SwapchainTarget(app.swapchain, imageIndex, NRI_LOAD_OP_CLEAR, NRI_STORE_OP_STORE, { clear.r, clear.g, clear.b, 1.0f });
                b.SetRenderArea(extent, nri::RGViewport::None);
            },
            [drawData](nri::RGPassContext& ctx) { NoxUI_ImplNoxRHI_RenderDrawData(ctx.Cmd(), drawData); });
        app.renderGraph.Compile();
        const auto submissions = app.renderGraph.Execute(frameSlot);
        for (size_t s = 0; s < submissions.size(); ++s)
        {
            const auto& sub = submissions[s];
            if (s + 1 == submissions.size())
                app.device.submitCommandBuffers(sub.CommandBuffers, app.swapchain.handle(), frameSlot, imageIndex, sub.Waits);
            else
                app.device.submit(sub.Queue, sub.CommandBuffers, sub.Waits, sub.Signals);
        }
        if (app.swapchain.present(frameSlot, imageIndex) == NRI_FRAME_RESULT_RESIZE_REQUIRED)
            app.needsResize = true;
        ++app.frameNumber;
        if (app.profileStartup)
        {
            const auto tDone = std::chrono::steady_clock::now();
            std::fprintf(stdout, "[Startup] Frame %-22u total %6.1f ms\n", app.frameNumber,
                         std::chrono::duration<double, std::milli>(tDone - app.appStartTime).count());
            std::fflush(stdout);
            if (app.frameNumber >= 2)
                return SDL_APP_SUCCESS;
        }
        // Both frames in flight show the new picture before the window may stop drawing.
        app.drawNext = app.frameNumber % kFramesInFlight != 0 && app.drawNext;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "[NoxStudio] %s\n", e.what());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "NoxStudio", e.what(), app.window);
        return SDL_APP_FAILURE;
    }
    return SDL_APP_CONTINUE;
}

void SDL_AppQuit(void* appstate, SDL_AppResult)
{
    App* app = static_cast<App*>(appstate);
    if (!app)
        return;
    if (app->device.handle())
    {
        app->device.waitIdle();
        app->renderGraph.ReleaseResources();
    }
    ShutdownUI(*app);
    app->samplerHeap.reset();
    app->resourceHeap.reset();
    app->swapchain.reset();
    app->device.reset();
#ifdef __APPLE__
    if (app->metalView)
        SDL_Metal_DestroyView(app->metalView);
#endif
    if (app->window)
        SDL_DestroyWindow(app->window);
    delete app;
}
