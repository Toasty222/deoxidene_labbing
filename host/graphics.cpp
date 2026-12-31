#include "graphics.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <iomanip>
#include <iostream>
#include <numbers>
#include <optional>
#include <string>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_wgpu.h>

#include "gpu.hpp"

namespace deoxidene::host {
namespace {
constexpr int kCanvasWidth = 960;
constexpr int kHeight = 640;
constexpr float kPanelWidth = 280.0F;
constexpr int kWidth = kCanvasWidth + static_cast<int>(kPanelWidth);
constexpr float kKnobRadius = 20.0F;
constexpr float kKnobPad = 4.0F;
constexpr float kKnobTopPad = 2.0F;
constexpr float kKnobLabelGap = 6.0F;
constexpr float kKnobTrackInset = 3.0F;
constexpr float kKnobTipInset = 5.0F;
constexpr float kKnobStroke = 3.0F;
constexpr float kKnobPointerWidth = 2.0F;
constexpr int kKnobSegments = 32;
constexpr float kKnobSweepStart = 0.75F * std::numbers::pi_v<float>;
constexpr float kKnobSweepSpan = 1.5F * std::numbers::pi_v<float>;
constexpr float kKnobDragSpeed = 0.005F;
constexpr float kMaxDelta = 64.0F;
constexpr float kCenter = 0.5F;
constexpr float kViewportScale = 2.0F;
constexpr float kPanelAlpha = 1.0F;
constexpr float kFrameRounding = 5.0F;
constexpr float kGrabRounding = 4.0F;
constexpr float kMsPerSecond = 1000.0F;
constexpr float kDefaultPetals = 9.0F;
constexpr float kMinPetals = 1.0F;
constexpr float kMaxPetals = 32.0F;
constexpr float kMinTwist = -8.0F;
constexpr float kMaxTwist = 8.0F;
constexpr float kMinSpeed = 0.0F;
constexpr float kMaxSpeed = 3.0F;
constexpr float kMinHue = 0.0F;
constexpr float kMaxHue = 1.0F;
constexpr float kMinOrbitRadius = 0.1F;
constexpr float kMaxOrbitRadius = 1.2F;
constexpr float kMinOrbitSpeed = -3.0F;
constexpr float kMaxOrbitSpeed = 3.0F;
constexpr float kMinFollow = 0.01F;
constexpr float kMaxFollow = 1.0F;
constexpr ImVec4 kWindowBg{0.06F, 0.08F, 0.14F, kPanelAlpha};
constexpr ImVec4 kTitleBg{0.08F, 0.11F, 0.19F, 0.95F};
constexpr ImVec4 kTitleBgActive{0.11F, 0.16F, 0.28F, 0.98F};
constexpr ImVec4 kSelectedButton{0.18F, 0.45F, 0.68F, 1.0F};
constexpr ImU32 kDialBg = IM_COL32(22, 28, 44, 240);
constexpr ImU32 kDialTrack = IM_COL32(55, 65, 92, 255);
constexpr ImU32 kDialAccent = IM_COL32(96, 145, 250, 255);
constexpr ImU32 kDialHover = IM_COL32(130, 190, 255, 255);
constexpr ImU32 kDialActive = IM_COL32(92, 245, 235, 255);
constexpr ImU32 kDialNeedle = IM_COL32(240, 246, 255, 255);
constexpr ImU32 kDialLabel = IM_COL32(205, 218, 240, 255);

auto create_surface(WGPUInstance instance, WGPUChainedStruct& source) -> WGPUSurface {
    auto descriptor = WGPU_SURFACE_DESCRIPTOR_INIT;
    descriptor.nextInChain = &source;
    return wgpuInstanceCreateSurface(instance, &descriptor);
}

struct DialSpec {
    const char* label;
    float* value;
    float min_value;
    float max_value;
    float default_value;
};

// Compact rotary knob using ImGui's draw list so dials sit cleanly alongside sliders.
auto draw_dial(const DialSpec& spec) -> bool {
    const float line_height = ImGui::GetTextLineHeight();
    const float diameter = kKnobRadius * kViewportScale;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 center{pos.x + kKnobRadius + kKnobPad, pos.y + kKnobRadius + kKnobTopPad};
    const ImVec2 size{diameter + kKnobPad * kViewportScale, diameter + line_height + kKnobLabelGap};

    ImGui::PushID(spec.label);
    ImGui::InvisibleButton("##dial", size);
    const bool active = ImGui::IsItemActive();
    const bool hovered = ImGui::IsItemHovered();
    bool changed = false;

    const auto& io = ImGui::GetIO();
    if (active && (io.MouseDelta.y != 0.0F || io.MouseDelta.x != 0.0F)) {
        const float range = spec.max_value - spec.min_value;
        const float delta = (-io.MouseDelta.y + io.MouseDelta.x) * kKnobDragSpeed * range;
        *spec.value = std::clamp(*spec.value + delta, spec.min_value, spec.max_value);
        changed = true;
    }
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        *spec.value = spec.default_value;
        changed = true;
    }

    const float t = (*spec.value - spec.min_value) / (spec.max_value - spec.min_value);
    const float angle = kKnobSweepStart + t * kKnobSweepSpan;
    auto* draw = ImGui::GetWindowDrawList();
    const ImU32 accent = active ? kDialActive : (hovered ? kDialHover : kDialAccent);
    draw->AddCircleFilled(center, kKnobRadius, kDialBg, kKnobSegments);
    draw->PathArcTo(center, kKnobRadius - kKnobTrackInset, kKnobSweepStart, kKnobSweepStart + kKnobSweepSpan,
                    kKnobSegments);
    draw->PathStroke(kDialTrack, ImDrawFlags_None, kKnobStroke);
    draw->PathArcTo(center, kKnobRadius - kKnobTrackInset, kKnobSweepStart, angle, kKnobSegments);
    draw->PathStroke(accent, ImDrawFlags_None, kKnobStroke);
    const float tip_radius = kKnobRadius - kKnobTipInset;
    const ImVec2 tip{center.x + std::cos(angle) * tip_radius, center.y + std::sin(angle) * tip_radius};
    draw->AddLine(center, tip, kDialNeedle, kKnobPointerWidth);

    const ImVec2 text_size = ImGui::CalcTextSize(spec.label);
    draw->AddText({center.x - text_size.x * kCenter, pos.y + diameter + kKnobPad}, kDialLabel, spec.label);
    if (hovered || active) {
        const auto tip_text = std::format("{}: {:.2f} (double-click to reset)", spec.label, *spec.value);
        ImGui::SetTooltip("%s", tip_text.c_str());  // NOLINT(cppcoreguidelines-pro-type-vararg): ImGui C API.
    }
    ImGui::PopID();
    return changed;
}

struct SliderSpec {
    const char* label;
    float* value;
    float min_value;
    float max_value;
    const char* format;
};

struct SliderEditState {
    std::string active_label;
    bool request_focus = false;
};

// Double-click any slider to type an exact value; Enter commits, Esc cancels.
auto draw_slider(const SliderSpec& spec, SliderEditState& edit) -> bool {
    if (edit.active_label == spec.label) {
        if (edit.request_focus) {
            ImGui::SetKeyboardFocusHere();
            edit.request_focus = false;
        }
        const auto flags = static_cast<ImGuiInputTextFlags>(
            static_cast<unsigned>(ImGuiInputTextFlags_AutoSelectAll) |
            static_cast<unsigned>(ImGuiInputTextFlags_EnterReturnsTrue));
        const bool committed = ImGui::InputFloat(spec.label, spec.value, 0.0F, 0.0F, spec.format, flags);
        const bool escaped = ImGui::IsKeyPressed(ImGuiKey_Escape);
        const bool blurred = ImGui::IsItemDeactivated();
        if (committed || escaped || blurred) {
            *spec.value = std::clamp(*spec.value, spec.min_value, spec.max_value);
            edit.active_label.clear();
        }
        return committed;
    }
    const bool changed = ImGui::SliderFloat(spec.label, spec.value, spec.min_value, spec.max_value, spec.format);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        edit.active_label = spec.label;
        edit.request_focus = true;
    }
    return changed;
}

void print_params(const SceneParams& p) {
    std::cout << std::fixed << std::setprecision(2)
              << "params: LOOK=" << static_cast<int>(std::lround(p.look))
              << " PETALS=" << p.petals << " TWIST=" << p.twist
              << " SPEED=" << p.speed << " HUE=" << p.hue
              << " ORBIT_RADIUS=" << p.orbit_radius << " ORBIT_SPEED=" << p.orbit_speed
              << " FOLLOW=" << p.follow << '\n'
              << std::flush;
}
}  // namespace

struct Graphics::Window {
    Handle<SDL_Window*, SDL_DestroyWindow> window;
#ifdef __APPLE__
    Handle<SDL_MetalView, SDL_Metal_DestroyView> metal;
#endif
    Gpu gpu;
    Handle<WGPUSurface, wgpuSurfaceRelease> surface;
    bool imgui_ready = false;
    bool show_controls = true;
    int width{};
    int height{};
    std::optional<std::int64_t> previous_total;
    float pointer_x{};
    float pointer_y{};
    float last_delta{};
    SceneParams params{};
    SliderEditState slider_edit;
    unsigned native_gen{};
    std::optional<unsigned> script_gen;
    std::string last_title;

    auto init_imgui() -> bool {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::StyleColorsDark();
        auto& style = ImGui::GetStyle();
        style.WindowRounding = 0.0F;
        style.FrameRounding = kFrameRounding;
        style.GrabRounding = kGrabRounding;
        style.WindowBorderSize = 1.0F;
        style.Colors[ImGuiCol_WindowBg] = kWindowBg;
        style.Colors[ImGuiCol_TitleBg] = kTitleBg;
        style.Colors[ImGuiCol_TitleBgActive] = kTitleBgActive;
        if (!ImGui_ImplSDL3_InitForOther(window.get())) {
            ImGui::DestroyContext();
            return false;
        }
        ImGui_ImplWGPU_InitInfo info{};
        info.Device = gpu.device();
        info.NumFramesInFlight = 3;
        info.RenderTargetFormat = gpu.format();
        if (!ImGui_ImplWGPU_Init(&info)) {
            ImGui_ImplSDL3_Shutdown();
            ImGui::DestroyContext();
            return false;
        }
        imgui_ready = true;
        return true;
    }

    void shutdown_imgui() noexcept {
        if (imgui_ready) {
            ImGui_ImplWGPU_Shutdown();
            ImGui_ImplSDL3_Shutdown();
            ImGui::DestroyContext();
            imgui_ready = false;
        }
    }

    void render_controls(WGPUTexture texture, std::int64_t total) {
        if (!imgui_ready) {
            return;
        }
        ImGui_ImplWGPU_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();

        if (show_controls) {
            const auto& io = ImGui::GetIO();
            const float panel_w = std::min(kPanelWidth, io.DisplaySize.x);
            ImGui::SetNextWindowPos({io.DisplaySize.x - panel_w, 0.0F}, ImGuiCond_Always);
            ImGui::SetNextWindowSize({panel_w, io.DisplaySize.y}, ImGuiCond_Always);
            const auto panel_flags =
                static_cast<ImGuiWindowFlags>(
                    static_cast<unsigned>(ImGuiWindowFlags_NoMove) |
                    static_cast<unsigned>(ImGuiWindowFlags_NoResize) |
                    static_cast<unsigned>(ImGuiWindowFlags_NoCollapse) |
                    static_cast<unsigned>(ImGuiWindowFlags_NoSavedSettings));
            if (ImGui::Begin("Deoxidene Controls", nullptr, panel_flags)) {
                const float ms = io.Framerate > 0.0F ? kMsPerSecond / io.Framerate : 0.0F;
                ImGui::TextUnformatted(std::format("{:.1f} FPS  ({:.2f} ms)", io.Framerate, ms).c_str());
                const auto gens = script_gen
                    ? std::format("C++ g{}  JS g{}  WGSL g{}  CS g{}", native_gen, *script_gen,
                                  gpu.shader_generation(), gpu.compute_generation())
                    : std::format("C++ g{}  WGSL g{}  CS g{}", native_gen, gpu.shader_generation(),
                                  gpu.compute_generation());
                ImGui::TextUnformatted(gens.c_str());
                const auto stats = std::format("total={}  delta={:.0f}  ptr=({:.2f}, {:.2f})", total, last_delta,
                                               pointer_x, pointer_y);
                ImGui::TextUnformatted(stats.c_str());

                ImGui::SeparatorText("Look");
                const int look_index = static_cast<int>(std::lround(params.look));
                constexpr auto mode_button = [](const char* label, int mode, int current, float* target) {
                    const bool selected = mode == current;
                    if (selected) {
                        ImGui::PushStyleColor(ImGuiCol_Button, kSelectedButton);
                    }
                    if (ImGui::Button(label)) {
                        *target = static_cast<float>(mode);
                    }
                    if (selected) {
                        ImGui::PopStyleColor();
                    }
                };
                mode_button("Classic", 0, look_index, &params.look);
                ImGui::SameLine();
                mode_button("Prism", 1, look_index, &params.look);
                ImGui::SameLine();
                mode_button("Tunnel", 2, look_index, &params.look);

                ImGui::SeparatorText("Dials (drag / dbl-click)");
                draw_dial({.label = "Twist", .value = &params.twist, .min_value = kMinTwist,
                           .max_value = kMaxTwist, .default_value = SceneParams{}.twist});
                ImGui::SameLine();
                draw_dial({.label = "Speed", .value = &params.speed, .min_value = kMinSpeed,
                           .max_value = kMaxSpeed, .default_value = SceneParams{}.speed});
                ImGui::SameLine();
                draw_dial({.label = "Hue", .value = &params.hue, .min_value = kMinHue,
                           .max_value = kMaxHue, .default_value = SceneParams{}.hue});
                ImGui::SameLine();
                draw_dial({.label = "Follow", .value = &params.follow, .min_value = kMinFollow,
                           .max_value = kMaxFollow, .default_value = SceneParams{}.follow});

                ImGui::SeparatorText("Shader Sliders (dbl-click type)");
                draw_slider({.label = "Petals", .value = &params.petals, .min_value = kMinPetals,
                             .max_value = kMaxPetals, .format = "%.1f"}, slider_edit);
                draw_slider({.label = "Twist", .value = &params.twist, .min_value = kMinTwist,
                             .max_value = kMaxTwist, .format = "%.2f"}, slider_edit);
                draw_slider({.label = "Speed", .value = &params.speed, .min_value = kMinSpeed,
                             .max_value = kMaxSpeed, .format = "%.2f"}, slider_edit);
                draw_slider({.label = "Hue", .value = &params.hue, .min_value = kMinHue,
                             .max_value = kMaxHue, .format = "%.2f"}, slider_edit);

                ImGui::SeparatorText("Compute Particles");
                draw_slider({.label = "Orbit R", .value = &params.orbit_radius, .min_value = kMinOrbitRadius,
                             .max_value = kMaxOrbitRadius, .format = "%.2f"}, slider_edit);
                draw_slider({.label = "Orbit Spd", .value = &params.orbit_speed, .min_value = kMinOrbitSpeed,
                             .max_value = kMaxOrbitSpeed, .format = "%.2f"}, slider_edit);
                draw_slider({.label = "Follow", .value = &params.follow, .min_value = kMinFollow,
                             .max_value = kMaxFollow, .format = "%.2f"}, slider_edit);

                ImGui::Separator();
                if (ImGui::Button("Reset Particles (R)")) {
                    gpu.reset_particles();
                }
                ImGui::SameLine();
                if (ImGui::Button("Defaults")) {
                    params = SceneParams{};
                }
                if (ImGui::Button("Print Params")) {
                    print_params(params);
                }
                if (params.petals != kDefaultPetals) {
                    ImGui::SameLine();
                    ImGui::TextUnformatted("(modified)");
                }
                ImGui::Spacing();
                ImGui::TextUnformatted("Tab / H: hide sidebar");
            }
            ImGui::End();
        }

        ImGui::Render();
        auto view = adopt<wgpuTextureViewRelease>(wgpuTextureCreateView(texture, nullptr));
        auto encoder = adopt<wgpuCommandEncoderRelease>(wgpuDeviceCreateCommandEncoder(gpu.device(), nullptr));
        if (!view || !encoder) {
            return;
        }
        auto color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        color.view = view.get();
        color.loadOp = WGPULoadOp_Load;
        color.storeOp = WGPUStoreOp_Store;
        auto pass_desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        pass_desc.colorAttachmentCount = 1;
        pass_desc.colorAttachments = &color;
        auto pass = adopt<wgpuRenderPassEncoderRelease>(wgpuCommandEncoderBeginRenderPass(encoder.get(), &pass_desc));
        if (!pass) {
            return;
        }
        ImGui_ImplWGPU_RenderDrawData(ImGui::GetDrawData(), pass.get());
        wgpuRenderPassEncoderEnd(pass.get());
        auto commands = adopt<wgpuCommandBufferRelease>(wgpuCommandEncoderFinish(encoder.get(), nullptr));
        if (commands) {
            const auto command = commands.get();
            wgpuQueueSubmit(gpu.queue(), 1, &command);
        }
    }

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
        int win_w{};
        int win_h{};
        SDL_GetWindowSize(window.get(), &win_w, &win_h);
        const float dpi_scale = win_w > 0 ? static_cast<float>(w) / static_cast<float>(win_w) : 1.0F;
        const int panel_px =
            show_controls && imgui_ready ? static_cast<int>(std::lround(kPanelWidth * dpi_scale)) : 0;
        const std::uint32_t viewport_width =
            static_cast<std::uint32_t>(std::max(1, w - panel_px));
        const auto step = previous_total ? total - *previous_total : 0;
        previous_total = total;
        last_delta = std::clamp(static_cast<float>(step), -kMaxDelta, kMaxDelta);
        const SceneInput input{
            .delta = last_delta,
            .pointer_x = pointer_x,
            .pointer_y = pointer_y,
            .viewport_width = viewport_width,
            .params = params};
        if (!texture || !gpu.draw(texture.get(), total, Gpu::Clock::now(), input)) {
            return Present::failed;
        }
        render_controls(texture.get(), total);
        if (wgpuSurfacePresent(surface.get()) != WGPUStatus_Success) {
            return Present::failed;
        }
        return Present::shown;
    }
};

Graphics::Graphics() = default;

Graphics::~Graphics() {
    if (window_) {
        window_->shutdown_imgui();
    }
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
    if (!window_->init_imgui()) {
        std::cerr << "ImGui initialization failed\n";
        return false;
    }
    std::cout << "Window driver: " << SDL_GetCurrentVideoDriver()
              << " (Tab: controls, R: reset, Escape: quit)\n";
    return true;
}

auto Graphics::poll_close() const -> bool {
    SDL_Event event{};
    while (SDL_PollEvent(&event)) {
        if (window_->imgui_ready) {
            ImGui_ImplSDL3_ProcessEvent(&event);
        }
        const bool capture_mouse = window_->imgui_ready && ImGui::GetIO().WantCaptureMouse;
        const bool capture_keys = window_->imgui_ready && ImGui::GetIO().WantCaptureKeyboard;
        if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
            return true;
        }
        if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE) {
            if (!window_->slider_edit.active_label.empty()) {
                window_->slider_edit.active_label.clear();
                window_->slider_edit.request_focus = false;
                continue;
            }
            return true;
        }
        if (event.type == SDL_EVENT_KEY_DOWN && !capture_keys) {
            if (event.key.key == SDLK_R) {
                window_->gpu.reset_particles();
            } else if (event.key.key == SDLK_TAB || event.key.key == SDLK_H) {
                window_->show_controls = !window_->show_controls;
            }
        } else if (event.type == SDL_EVENT_MOUSE_MOTION && !capture_mouse) {
            int w{};
            int h{};
            if (SDL_GetWindowSize(window_->window.get(), &w, &h) && w > 0 && h > 0) {
                const float canvas_w =
                    window_->show_controls && window_->imgui_ready
                        ? std::max(1.0F, static_cast<float>(w) - kPanelWidth)
                        : static_cast<float>(w);
                const auto canvas_h = static_cast<float>(h);
                const auto span = std::min(canvas_w, canvas_h);
                window_->pointer_x = (event.motion.x - kCenter * canvas_w) * kViewportScale / span;
                window_->pointer_y = (kCenter * canvas_h - event.motion.y) * kViewportScale / span;
            }
        } else if (event.type == SDL_EVENT_WINDOW_MOUSE_LEAVE) {
            window_->pointer_x = 0.0F;
            window_->pointer_y = 0.0F;
        }
    }
    return false;
}

void Graphics::set_status(unsigned native_gen, std::optional<unsigned> script_gen) {
    window_->native_gen = native_gen;
    window_->script_gen = script_gen;
    std::string title = "Deoxidene  |  C++ g" + std::to_string(native_gen);
    if (script_gen) {
        title += " · JS g" + std::to_string(*script_gen);
    }
    title += " · WGSL g" + std::to_string(window_->gpu.shader_generation()) +
             " · CS g" + std::to_string(window_->gpu.compute_generation()) + "  |  Tab: controls · R: reset · Esc: quit";
    if (title != window_->last_title) {
        SDL_SetWindowTitle(window_->window.get(), title.c_str());
        window_->last_title = std::move(title);
    }
}

auto Graphics::present(std::int64_t total) -> Present {
    return window_->draw(total);
}

}  // namespace deoxidene::host