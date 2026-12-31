#include "graphics.hpp"

#include <algorithm>
#include <iostream>
#include <optional>
#include <string>

#include <SDL3/SDL.h>

#include "gpu.hpp"

namespace deoxidene::host {
namespace {
constexpr int kWidth = 960;
constexpr int kHeight = 640;

auto create_surface(WGPUInstance instance, WGPUChainedStruct& source) -> WGPUSurface {
    auto descriptor = WGPU_SURFACE_DESCRIPTOR_INIT;
    descriptor.nextInChain = &source;
    return wgpuInstanceCreateSurface(instance, &descriptor);
}
}  // namespace

struct Graphics::Window {
    Handle<SDL_Window*, SDL_DestroyWindow> window;
#ifdef __APPLE__
    Handle<SDL_MetalView, SDL_Metal_DestroyView> metal;
#endif
    Gpu gpu;
    Handle<WGPUSurface, wgpuSurfaceRelease> surface;
    int width{};
    int height{};
    std::optional<std::int64_t> previous_total;
    float pointer_x{};
    float pointer_y{};
    std::string last_title;

    auto connect() -> bool {
        width = 0;
#ifdef __APPLE__
        auto source = WGPU_SURFACE_SOURCE_METAL_LAYER_INIT;
        source.layer = SDL_Metal_GetLayer(metal.get());
        surface.reset(create_surface(gpu.instance(), source.chain));
#else
        const auto properties = SDL_GetWindowProperties(window.get());
#ifdef _WIN32
        auto source = WGPU_SURFACE_SOURCE_WINDOWS_HWND_INIT;
        source.hwnd = SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
        source.hinstance = SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_WIN32_INSTANCE_POINTER, nullptr);
        surface.reset(create_surface(gpu.instance(), source.chain));
#else
        if (auto* display = SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr)) {
            auto source = WGPU_SURFACE_SOURCE_WAYLAND_SURFACE_INIT;
            source.display = display;
            source.surface = SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr);
            surface.reset(create_surface(gpu.instance(), source.chain));
        } else {
            auto source = WGPU_SURFACE_SOURCE_XLIB_WINDOW_INIT;
            source.display = SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
            source.window = static_cast<std::uint64_t>(SDL_GetNumberProperty(properties, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
            if (!source.display || !source.window) {
                std::cerr << "WebGPU requires a Wayland or X11 window on Linux\n";
                return false;
            }
            surface.reset(create_surface(gpu.instance(), source.chain));
        }
#endif
#endif
        return surface != nullptr;
    }

    auto draw(std::int64_t total) -> Present {
        wgpuInstanceProcessEvents(gpu.instance());
        if (!gpu.healthy()) {
            return Present::failed;
        }
        int w{};
        int h{};
        if (!SDL_GetWindowSizeInPixels(window.get(), &w, &h)) {
            return Present::failed;
        }
        if (w <= 0 || h <= 0 || (SDL_GetWindowFlags(window.get()) & SDL_WINDOW_MINIMIZED)) {
            return Present::skipped;
        }
        if (w != width || h != height) {
            auto config = WGPU_SURFACE_CONFIGURATION_INIT;
            config.device = gpu.device();
            config.format = gpu.format();
            config.width = static_cast<std::uint32_t>(w);
            config.height = static_cast<std::uint32_t>(h);
            config.presentMode = WGPUPresentMode_Fifo;
            wgpuSurfaceConfigure(surface.get(), &config);
            width = w;
            height = h;
        }
        WGPUSurfaceTexture frame{.nextInChain = nullptr, .texture = nullptr,
                                 .status = WGPUSurfaceGetCurrentTextureStatus_Error};
        wgpuSurfaceGetCurrentTexture(surface.get(), &frame);
        auto texture = adopt<wgpuTextureRelease>(frame.texture);
        switch (frame.status) {
            case WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal:
                break;
            case WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal:
                width = 0;
                break;
            case WGPUSurfaceGetCurrentTextureStatus_Timeout:
                return Present::skipped;
            case WGPUSurfaceGetCurrentTextureStatus_Outdated:
                width = 0;
                return Present::skipped;
            case WGPUSurfaceGetCurrentTextureStatus_Lost:
                texture.reset();
                surface.reset();
                return connect() ? Present::skipped : Present::failed;
            default:
                std::cerr << "Surface acquisition failed with status " << frame.status << '\n';
                return Present::failed;
        }
        constexpr float max_delta = 64.0F;
        const auto step = previous_total ? total - *previous_total : 0;
        previous_total = total;
        const SceneInput input{
            .delta = std::clamp(static_cast<float>(step), -max_delta, max_delta),
            .pointer_x = pointer_x,
            .pointer_y = pointer_y};
        if (!texture || !gpu.draw(texture.get(), total, Gpu::Clock::now(), input) ||
            wgpuSurfacePresent(surface.get()) != WGPUStatus_Success) {
            return Present::failed;
        }
        return Present::shown;
    }
};

Graphics::Graphics() = default;

Graphics::~Graphics() {
    window_.reset();  // Release the surface before the native window, then stop SDL.
    SDL_Quit();
}

auto Graphics::initialize() -> bool {
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::cerr << "SDL video initialization failed: " << SDL_GetError() << '\n';
        return false;
    }
    window_ = make_box<Window>();
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#ifdef __APPLE__
    flags |= SDL_WINDOW_METAL;
#endif
    window_->window.reset(SDL_CreateWindow("Deoxidene  /  WebGPU", kWidth, kHeight, flags));
    if (!window_->window) {
        std::cerr << "Window creation failed: " << SDL_GetError() << '\n';
        return false;
    }
#ifdef __APPLE__
    window_->metal.reset(SDL_Metal_CreateView(window_->window.get()));
    if (!window_->metal) {
        return false;
    }
#endif
    if (!window_->gpu.instance() || !window_->connect() || !window_->gpu.initialize(window_->surface.get())) {
        std::cerr << "WebGPU initialization failed for " << SDL_GetCurrentVideoDriver() << '\n';
        return false;
    }
    std::cout << "Window driver: " << SDL_GetCurrentVideoDriver() << " (Escape to quit)\n";
    return true;
}

auto Graphics::poll_close() const -> bool {
    SDL_Event event{};
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
            (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE)) {
            return true;
        }
        if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_R) {
            window_->gpu.reset_particles();
        } else if (event.type == SDL_EVENT_MOUSE_MOTION) {
            int w{};
            int h{};
            if (SDL_GetWindowSize(window_->window.get(), &w, &h) && w > 0 && h > 0) {
                constexpr float kCenter = 0.5F;
                constexpr float kViewportScale = 2.0F;
                const auto span = static_cast<float>(std::min(w, h));
                window_->pointer_x = (event.motion.x - kCenter * static_cast<float>(w)) * kViewportScale / span;
                window_->pointer_y = (kCenter * static_cast<float>(h) - event.motion.y) * kViewportScale / span;
            }
        } else if (event.type == SDL_EVENT_WINDOW_MOUSE_LEAVE) {
            window_->pointer_x = 0.0F;
            window_->pointer_y = 0.0F;
        }
    }
    return false;
}

void Graphics::set_status(unsigned native_gen, std::optional<unsigned> script_gen) {
    std::string title = "Deoxidene  |  C++ g" + std::to_string(native_gen);
    if (script_gen) {
        title += " · JS g" + std::to_string(*script_gen);
    }
    title += " · WGSL g" + std::to_string(window_->gpu.shader_generation()) +
             " · CS g" + std::to_string(window_->gpu.compute_generation()) + "  |  R: reset · Esc: quit";
    if (title != window_->last_title) {
        SDL_SetWindowTitle(window_->window.get(), title.c_str());
        window_->last_title = std::move(title);
    }
}

auto Graphics::present(std::int64_t total) -> Present {
    return window_->draw(total);
}

}  // namespace deoxidene::host
