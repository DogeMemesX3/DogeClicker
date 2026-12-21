#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "config.hpp"
#include "click_engine.hpp"
#include "input_hooks.hpp"

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

// -----------------------------------------------------------------------------
// Forward declaration of the Win32 backend's WndProc handler (global scope).
// -----------------------------------------------------------------------------
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND hWnd,
    UINT msg,
    WPARAM wParam,
    LPARAM lParam
);

namespace autoclicker_app {

using autoclicker::AppConfig;
using autoclicker::ClickEngine;
using autoclicker::ClickProfile;
using autoclicker::ConfigStore;
using autoclicker::InputHooks;
using autoclicker::MouseButton;
using autoclicker::TriggerBinding;
using autoclicker::TriggerMode;
using autoclicker::TriggerType;

// -----------------------------------------------------------------------------
// Application constants
// -----------------------------------------------------------------------------

constexpr wchar_t WINDOW_CLASS_NAME[] = L"PortableAutoClickerWindow";
constexpr wchar_t WINDOW_TITLE[] = L"Portable AutoClicker";

constexpr float BASE_WINDOW_WIDTH = 500.0f;
constexpr float BASE_WINDOW_HEIGHT = 595.0f;

constexpr float BASE_FONT_SIZE = 16.0f;
constexpr float HEADER_HEIGHT = 32.0f;

constexpr double MIN_VARIANCE_CPS = 0.0;
constexpr double MAX_VARIANCE_CPS = 10.0;

// Render pacing (ms).
constexpr ULONGLONG ACTIVE_FRAME_INTERVAL_MS = 16;  // ~60 FPS max when interacting
constexpr ULONGLONG BUSY_FRAME_INTERVAL_MS = 100;   // 10 FPS when clicking in background
constexpr ULONGLONG IDLE_FRAME_INTERVAL_MS = 500;   // 2 FPS when idle visible

// -----------------------------------------------------------------------------
// Color palette (classic light Win32 dialog theme with green title bar)
// -----------------------------------------------------------------------------

constexpr ImVec4 MakeColor(
    float r,
    float g,
    float b,
    float a = 1.0f
) noexcept {
    return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a);
}

// Keep legacy name COLOR_WINDOW_BG (never use COLOR_BACKGROUND: Windows macro).
constexpr ImVec4 COLOR_WINDOW_BG     = MakeColor(240, 240, 240);
constexpr ImVec4 COLOR_HEADER_BG     = MakeColor(10, 120, 10);
constexpr ImVec4 COLOR_GROUP_BORDER  = MakeColor(172, 172, 172);
constexpr ImVec4 COLOR_TEXT          = MakeColor(25, 25, 25);
constexpr ImVec4 COLOR_TEXT_MUTED    = MakeColor(95, 95, 95);
constexpr ImVec4 COLOR_GREEN         = MakeColor(10, 140, 10);
constexpr ImVec4 COLOR_BLUE_BTN      = MakeColor(45, 125, 200);
constexpr ImVec4 COLOR_BLUE_BTN_HOV  = MakeColor(62, 145, 220);
constexpr ImVec4 COLOR_BLUE_BTN_ACT  = MakeColor(30, 105, 175);
constexpr ImVec4 COLOR_RED           = MakeColor(200, 50, 50);

// -----------------------------------------------------------------------------
// Direct3D 11 state
// -----------------------------------------------------------------------------

struct GraphicsState {
    ID3D11Device* device{nullptr};
    ID3D11DeviceContext* context{nullptr};
    IDXGISwapChain* swap_chain{nullptr};
    ID3D11RenderTargetView* render_target{nullptr};

    UINT pending_width{0};
    UINT pending_height{0};

    bool Initialize(HWND hwnd) noexcept {
        DXGI_SWAP_CHAIN_DESC swap_desc{};
        swap_desc.BufferCount = 2;
        swap_desc.BufferDesc.Width = 0;
        swap_desc.BufferDesc.Height = 0;
        swap_desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        swap_desc.BufferDesc.RefreshRate.Numerator = 60;
        swap_desc.BufferDesc.RefreshRate.Denominator = 1;
        swap_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        swap_desc.OutputWindow = hwnd;
        swap_desc.SampleDesc.Count = 1;
        swap_desc.SampleDesc.Quality = 0;
        swap_desc.Windowed = TRUE;
        swap_desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        swap_desc.Flags = 0;

        constexpr std::array<D3D_FEATURE_LEVEL, 3> feature_levels{
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
            D3D_FEATURE_LEVEL_10_0
        };

        D3D_FEATURE_LEVEL obtained_level{};
        UINT creation_flags = D3D11_CREATE_DEVICE_SINGLETHREADED;

        HRESULT result = D3D11CreateDeviceAndSwapChain(
            nullptr,
            D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            creation_flags,
            feature_levels.data(),
            static_cast<UINT>(feature_levels.size()),
            D3D11_SDK_VERSION,
            &swap_desc,
            &swap_chain,
            &device,
            &obtained_level,
            &context
        );

        if (FAILED(result)) {
            ReleaseAll();

            result = D3D11CreateDeviceAndSwapChain(
                nullptr,
                D3D_DRIVER_TYPE_WARP,
                nullptr,
                creation_flags,
                feature_levels.data(),
                static_cast<UINT>(feature_levels.size()),
                D3D11_SDK_VERSION,
                &swap_desc,
                &swap_chain,
                &device,
                &obtained_level,
                &context
            );
        }

        if (FAILED(result)) {
            ReleaseAll();
            return false;
        }

        return CreateRenderTarget();
    }

    bool CreateRenderTarget() noexcept {
        if (swap_chain == nullptr || device == nullptr) {
            return false;
        }

        ID3D11Texture2D* back_buffer = nullptr;

        const HRESULT result = swap_chain->GetBuffer(
            0,
            __uuidof(ID3D11Texture2D),
            reinterpret_cast<void**>(&back_buffer)
        );

        if (FAILED(result) || back_buffer == nullptr) {
            if (back_buffer != nullptr) {
                back_buffer->Release();
            }
            return false;
        }

        const HRESULT view_result = device->CreateRenderTargetView(
            back_buffer,
            nullptr,
            &render_target
        );

        back_buffer->Release();

        return SUCCEEDED(view_result) && render_target != nullptr;
    }

    void ReleaseRenderTarget() noexcept {
        if (render_target != nullptr) {
            render_target->Release();
            render_target = nullptr;
        }
    }

    bool Resize(UINT width, UINT height) noexcept {
        if (swap_chain == nullptr || width == 0 || height == 0) {
            return true;
        }

        ReleaseRenderTarget();

        const HRESULT result = swap_chain->ResizeBuffers(
            0,
            width,
            height,
            DXGI_FORMAT_UNKNOWN,
            0
        );

        if (FAILED(result)) {
            return false;
        }

        return CreateRenderTarget();
    }

    HRESULT TestVisibility() noexcept {
        if (swap_chain == nullptr) {
            return E_FAIL;
        }

        return swap_chain->Present(0, DXGI_PRESENT_TEST);
    }

    void ReleaseAll() noexcept {
        ReleaseRenderTarget();

        if (context != nullptr) {
            context->ClearState();
            context->Flush();
            context->Release();
            context = nullptr;
        }

        if (swap_chain != nullptr) {
            swap_chain->Release();
            swap_chain = nullptr;
        }

        if (device != nullptr) {
            device->Release();
            device = nullptr;
        }
    }

    ~GraphicsState() {
        ReleaseAll();
    }
};

GraphicsState g_graphics;

// -----------------------------------------------------------------------------
// Application state
// -----------------------------------------------------------------------------

enum class CaptureTarget : int {
    None = 0,
    Trigger = 1,
    PanicKey = 2
};

struct AppState {
    ClickEngine engine;
    InputHooks hooks;
    ConfigStore config_store;

    AppConfig config{};

    HWND hwnd{nullptr};

    std::size_t selected_profile_index{0};

    float dpi_scale{1.0f};

    bool dpi_changed{false};
    bool shutdown_done{false};
    bool engine_started{false};
    bool hooks_ready{false};

    bool dragging_window{false};

    int drag_offset_x{0};
    int drag_offset_y{0};

    CaptureTarget capture_target{CaptureTarget::None};

    std::array<char, 96> new_profile_name{};

    std::string notice;
    std::string load_error;
    std::string save_error;

    AppState()
        : hooks(engine) {
    }

    AppState(const AppState&) = delete;
    AppState& operator=(const AppState&) = delete;

    ClickProfile& CurrentProfile() {
        if (config.profiles.empty()) {
            config = autoclicker::MakeDefaultConfig();
            selected_profile_index = 0;
        }

        if (selected_profile_index >= config.profiles.size()) {
            selected_profile_index = 0;
        }

        return config.profiles[selected_profile_index];
    }

    const ClickProfile& CurrentProfile() const {
        if (config.profiles.empty()) {
            static const ClickProfile fallback{};
            return fallback;
        }

        const std::size_t index =
            selected_profile_index < config.profiles.size()
                ? selected_profile_index
                : 0;

        return config.profiles[index];
    }

    void InitializeConfig() {
        if (!config_store.Load(config, &load_error)) {
            notice = "Configuration could not be loaded: " + load_error;
        }

        if (config.profiles.empty()) {
            config = autoclicker::MakeDefaultConfig();
        }

        for (ClickProfile& profile : config.profiles) {
            profile.target_cps = std::clamp(
                std::isfinite(profile.target_cps)
                    ? profile.target_cps
                    : 12.0,
                1.0,
                200.0
            );

            // Exact CPS: variance disabled.
            profile.cps_variance = 0.0;

            // Duty cycle allows 0% through 95%.
            profile.click_duty_cycle = std::clamp(
                std::isfinite(profile.click_duty_cycle)
                    ? profile.click_duty_cycle
                    : 50.0,
                0.0,
                95.0
            );

            // No hidden hold floor.
            profile.min_hold_floor_ms = 0.0;
        }

        selected_profile_index = 0;

        const std::string selected = config.selected_profile;

        for (std::size_t i = 0; i < config.profiles.size(); ++i) {
            if (EqualsIgnoreCase(config.profiles[i].name, selected)) {
                selected_profile_index = i;
                break;
            }
        }

        config.selected_profile = CurrentProfile().name;
    }

    static bool EqualsIgnoreCase(
        const std::string& left,
        const std::string& right
    ) noexcept {
        if (left.size() != right.size()) {
            return false;
        }

        for (std::size_t i = 0; i < left.size(); ++i) {
            const unsigned char a =
                static_cast<unsigned char>(left[i]);
            const unsigned char b =
                static_cast<unsigned char>(right[i]);

            if (std::tolower(a) != std::tolower(b)) {
                return false;
            }
        }

        return true;
    }

    static ClickProfile MakeEngineSettings(
        const ClickProfile& profile
    ) noexcept {
        ClickProfile settings = profile;

        settings.target_cps = std::clamp(
            std::isfinite(profile.target_cps)
                ? profile.target_cps
                : 12.0,
            1.0,
            200.0
        );

        settings.cps_variance = 0.0;

        settings.click_duty_cycle = std::clamp(
            std::isfinite(profile.click_duty_cycle)
                ? profile.click_duty_cycle
                : 50.0,
            0.0,
            95.0
        );

        settings.min_hold_floor_ms = 0.0;

        return settings;
    }

    void ApplyEngineSettings() noexcept {
        const ClickProfile settings =
            MakeEngineSettings(CurrentProfile());

        engine.UpdateSettings(settings);
    }

    void ApplyHookSettings() noexcept {
        hooks.UpdateSettings(CurrentProfile());
    }

    void ApplyAllSettings() noexcept {
        ApplyEngineSettings();
        ApplyHookSettings();
        ApplyAlwaysOnTop();
    }

    void ApplyAlwaysOnTop() noexcept {
        if (hwnd == nullptr || !IsWindow(hwnd)) {
            return;
        }

        const HWND insert_after =
            CurrentProfile().always_on_top
                ? HWND_TOPMOST
                : HWND_NOTOPMOST;

        SetWindowPos(
            hwnd,
            insert_after,
            0,
            0,
            0,
            0,
            SWP_NOMOVE |
            SWP_NOSIZE |
            SWP_NOACTIVATE
        );
    }

    void SelectProfile(std::size_t index) {
        if (index >= config.profiles.size()) {
            return;
        }

        if (index == selected_profile_index) {
            return;
        }

        selected_profile_index = index;
        config.selected_profile = CurrentProfile().name;

        capture_target = CaptureTarget::None;
        hooks.SetCaptureMode(false);

        ApplyAllSettings();
    }

    bool SaveConfig() noexcept {
        config.selected_profile = CurrentProfile().name;

        save_error.clear();

        if (!config_store.Save(config, &save_error)) {
            notice = "Save failed: " + save_error;
            return false;
        }

        notice = "Saved config.ini beside the executable.";
        return true;
    }

    void Shutdown() noexcept {
        if (shutdown_done) {
            return;
        }

        shutdown_done = true;

        hooks.Stop();
        engine.Shutdown();
        SaveConfig();
    }

    ~AppState() {
        Shutdown();
    }
};

// -----------------------------------------------------------------------------
// Key and mouse binding names
// -----------------------------------------------------------------------------

std::string MouseTriggerName(int code) {
    switch (code) {
        case 1:
            return "LButton";

        case 2:
            return "RButton";

        case 3:
            return "MButton";

        case 4:
            return "XButton1";

        case 5:
            return "XButton2";

        default:
            return "Mouse";
    }
}

std::string KeyboardKeyName(int virtual_key) {
    if (virtual_key >= 'A' && virtual_key <= 'Z') {
        return std::string(1, static_cast<char>(virtual_key));
    }

    if (virtual_key >= '0' && virtual_key <= '9') {
        return std::string(1, static_cast<char>(virtual_key));
    }

    if (virtual_key >= VK_F1 && virtual_key <= VK_F24) {
        return "F" + std::to_string(virtual_key - VK_F1 + 1);
    }

    if (virtual_key >= VK_NUMPAD0 && virtual_key <= VK_NUMPAD9) {
        return "Numpad " +
            std::to_string(virtual_key - VK_NUMPAD0);
    }

    switch (virtual_key) {
        case VK_LSHIFT:
            return "LShift";
        case VK_RSHIFT:
            return "RShift";
        case VK_SHIFT:
            return "Shift";
        case VK_LCONTROL:
            return "LCtrl";
        case VK_RCONTROL:
            return "RCtrl";
        case VK_CONTROL:
            return "Ctrl";
        case VK_LMENU:
            return "LAlt";
        case VK_RMENU:
            return "RAlt";
        case VK_MENU:
            return "Alt";
        case VK_LWIN:
            return "LWin";
        case VK_RWIN:
            return "RWin";
        case VK_SPACE:
            return "Space";
        case VK_RETURN:
            return "Enter";
        case VK_ESCAPE:
            return "Escape";
        case VK_TAB:
            return "Tab";
        case VK_BACK:
            return "Backspace";
        case VK_DELETE:
            return "Delete";
        case VK_INSERT:
            return "Insert";
        case VK_HOME:
            return "Home";
        case VK_END:
            return "End";
        case VK_PRIOR:
            return "PageUp";
        case VK_NEXT:
            return "PageDown";
        case VK_UP:
            return "Up";
        case VK_DOWN:
            return "Down";
        case VK_LEFT:
            return "Left";
        case VK_RIGHT:
            return "Right";
        case VK_CAPITAL:
            return "CapsLock";
        case VK_NUMLOCK:
            return "NumLock";
        case VK_SCROLL:
            return "ScrollLock";
        case VK_SNAPSHOT:
            return "PrintScreen";
        case VK_PAUSE:
            return "Pause";
        default:
            break;
    }

    const UINT scan_code = MapVirtualKeyW(
        static_cast<UINT>(virtual_key),
        MAPVK_VK_TO_VSC
    );

    LONG key_data = static_cast<LONG>(scan_code << 16);

    if (virtual_key == VK_RCONTROL ||
        virtual_key == VK_RMENU ||
        virtual_key == VK_INSERT ||
        virtual_key == VK_DELETE ||
        virtual_key == VK_HOME ||
        virtual_key == VK_END ||
        virtual_key == VK_PRIOR ||
        virtual_key == VK_NEXT ||
        virtual_key == VK_LEFT ||
        virtual_key == VK_RIGHT ||
        virtual_key == VK_UP ||
        virtual_key == VK_DOWN) {
        key_data |= 1L << 24;
    }

    std::array<wchar_t, 128> name{};

    const int length = GetKeyNameTextW(
        key_data,
        name.data(),
        static_cast<int>(name.size())
    );

    if (length > 0) {
        std::string result;
        result.reserve(static_cast<std::size_t>(length));

        for (int i = 0; i < length; ++i) {
            const wchar_t ch = name[static_cast<std::size_t>(i)];
            if (ch >= 0 && ch <= 0x7F) {
                result.push_back(static_cast<char>(ch));
            }
        }

        if (!result.empty()) {
            return result;
        }
    }

    char fallback[32]{};
    std::snprintf(
        fallback,
        sizeof(fallback),
        "VK 0x%02X",
        virtual_key
    );

    return fallback;
}

std::string TriggerBindingName(const TriggerBinding& binding) {
    if (binding.type == TriggerType::Mouse) {
        return MouseTriggerName(binding.code);
    }

    return KeyboardKeyName(binding.code);
}

// -----------------------------------------------------------------------------
// ImGui style and font setup (classic light Win32 dialog theme)
// -----------------------------------------------------------------------------

void ApplyStyle(float dpi_scale) {
    ImGuiStyle& style = ImGui::GetStyle();

    style = ImGuiStyle{};

    style.WindowRounding = 0.0f;
    style.FrameRounding = 2.0f;
    style.GrabRounding = 2.0f;
    style.TabRounding = 2.0f;

    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;

    style.WindowPadding = ImVec2(0.0f, 0.0f);
    style.FramePadding = ImVec2(6.0f, 4.0f);
    style.ItemSpacing = ImVec2(6.0f, 6.0f);
    style.ItemInnerSpacing = ImVec2(5.0f, 4.0f);

    style.IndentSpacing = 16.0f;
    style.ScrollbarSize = 12.0f;
    style.GrabMinSize = 10.0f;

    style.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    style.ButtonTextAlign = ImVec2(0.5f, 0.5f);
    style.SelectableTextAlign = ImVec2(0.0f, 0.5f);

    style.Colors[ImGuiCol_Text] = COLOR_TEXT;
    style.Colors[ImGuiCol_TextDisabled] = COLOR_TEXT_MUTED;

    style.Colors[ImGuiCol_WindowBg] = COLOR_WINDOW_BG;
    style.Colors[ImGuiCol_ChildBg] = COLOR_WINDOW_BG;
    style.Colors[ImGuiCol_PopupBg] = MakeColor(255, 255, 255);

    style.Colors[ImGuiCol_Border] = COLOR_GROUP_BORDER;
    style.Colors[ImGuiCol_BorderShadow] = MakeColor(0, 0, 0, 0);

    style.Colors[ImGuiCol_FrameBg] = MakeColor(255, 255, 255);
    style.Colors[ImGuiCol_FrameBgHovered] = MakeColor(232, 242, 252);
    style.Colors[ImGuiCol_FrameBgActive] = MakeColor(214, 234, 252);

    style.Colors[ImGuiCol_TitleBg] = COLOR_HEADER_BG;
    style.Colors[ImGuiCol_TitleBgActive] = COLOR_HEADER_BG;
    style.Colors[ImGuiCol_TitleBgCollapsed] = COLOR_HEADER_BG;

    style.Colors[ImGuiCol_MenuBarBg] = COLOR_WINDOW_BG;

    style.Colors[ImGuiCol_ScrollbarBg] = MakeColor(235, 235, 235);
    style.Colors[ImGuiCol_ScrollbarGrab] = MakeColor(195, 195, 195);
    style.Colors[ImGuiCol_ScrollbarGrabHovered] = MakeColor(165, 165, 165);
    style.Colors[ImGuiCol_ScrollbarGrabActive] = MakeColor(130, 130, 130);

    style.Colors[ImGuiCol_CheckMark] = COLOR_BLUE_BTN;
    style.Colors[ImGuiCol_SliderGrab] = COLOR_BLUE_BTN;
    style.Colors[ImGuiCol_SliderGrabActive] = COLOR_BLUE_BTN_ACT;

    style.Colors[ImGuiCol_Button] = MakeColor(225, 225, 225);
    style.Colors[ImGuiCol_ButtonHovered] = MakeColor(205, 228, 248);
    style.Colors[ImGuiCol_ButtonActive] = MakeColor(180, 212, 242);

    style.Colors[ImGuiCol_Header] = MakeColor(204, 232, 255);
    style.Colors[ImGuiCol_HeaderHovered] = MakeColor(180, 220, 255);
    style.Colors[ImGuiCol_HeaderActive] = MakeColor(150, 205, 250);

    style.Colors[ImGuiCol_Separator] = COLOR_GROUP_BORDER;
    style.Colors[ImGuiCol_SeparatorHovered] = COLOR_BLUE_BTN;
    style.Colors[ImGuiCol_SeparatorActive] = COLOR_BLUE_BTN_ACT;

    style.Colors[ImGuiCol_ResizeGrip] = MakeColor(0, 0, 0, 0);
    style.Colors[ImGuiCol_ResizeGripHovered] = MakeColor(0, 0, 0, 0);
    style.Colors[ImGuiCol_ResizeGripActive] = MakeColor(0, 0, 0, 0);

    style.Colors[ImGuiCol_Tab] = MakeColor(230, 230, 230);
    style.Colors[ImGuiCol_TabHovered] = MakeColor(210, 232, 252);
    style.Colors[ImGuiCol_TabSelected] = MakeColor(245, 245, 245);
    style.Colors[ImGuiCol_TabDimmed] = MakeColor(220, 220, 220);
    style.Colors[ImGuiCol_TabDimmedSelected] = MakeColor(240, 240, 240);

    style.Colors[ImGuiCol_TextSelectedBg] = MakeColor(45, 125, 200, 70);
    style.Colors[ImGuiCol_ModalWindowDimBg] = MakeColor(0, 0, 0, 100);

    style.ScaleAllSizes(std::max(0.75f, dpi_scale));
}

void BuildFontAtlas(float dpi_scale) {
    ImGuiIO& io = ImGui::GetIO();

    io.Fonts->Clear();

    const float font_size = BASE_FONT_SIZE * dpi_scale;

    ImFont* selected_font = nullptr;

    constexpr wchar_t SEGOE_UI_WIDE[] =
        L"C:\\Windows\\Fonts\\segoeui.ttf";
    constexpr char SEGOE_UI_NARROW[] =
        "C:\\Windows\\Fonts\\segoeui.ttf";

    std::error_code filesystem_error;

    if (std::filesystem::is_regular_file(
            SEGOE_UI_WIDE,
            filesystem_error
        ) &&
        !filesystem_error) {
        ImFontConfig font_config{};
        font_config.OversampleH = 2;
        font_config.OversampleV = 2;
        font_config.PixelSnapH = false;

        selected_font = io.Fonts->AddFontFromFileTTF(
            SEGOE_UI_NARROW,
            font_size,
            &font_config
        );
    }

    if (selected_font == nullptr) {
        selected_font = io.Fonts->AddFontDefault();
    }

    io.FontDefault = selected_font;
    io.Fonts->Build();
}

bool InitializeImGui(AppState& app) {
    IMGUI_CHECKVERSION();

    ImGui::CreateContext();

    ImGuiIO& io = ImGui::GetIO();

    io.IniFilename = nullptr;
    io.LogFilename = nullptr;

    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ApplyStyle(app.dpi_scale);
    BuildFontAtlas(app.dpi_scale);

    if (!ImGui_ImplWin32_Init(app.hwnd)) {
        return false;
    }

    if (!ImGui_ImplDX11_Init(
            g_graphics.device,
            g_graphics.context
        )) {
        ImGui_ImplWin32_Shutdown();
        return false;
    }

    return true;
}

void RebuildDpiResources(AppState& app) {
    if (!app.dpi_changed || ImGui::GetCurrentContext() == nullptr) {
        return;
    }

    app.dpi_changed = false;

    ImGui_ImplDX11_InvalidateDeviceObjects();

    ApplyStyle(app.dpi_scale);
    BuildFontAtlas(app.dpi_scale);

    ImGui_ImplDX11_CreateDeviceObjects();
}

// -----------------------------------------------------------------------------
// Runtime binding capture
// -----------------------------------------------------------------------------

void ProcessPendingCapture(AppState& app) {
    TriggerBinding captured{};

    if (!app.hooks.TryConsumeCapturedBinding(captured)) {
        return;
    }

    if (app.capture_target == CaptureTarget::Trigger) {
        ClickProfile& profile = app.CurrentProfile();

        profile.trigger = captured;

        app.ApplyHookSettings();

        app.notice =
            "Activation key bound to " + TriggerBindingName(captured) + ".";

        app.capture_target = CaptureTarget::None;
        return;
    }

    if (app.capture_target == CaptureTarget::PanicKey) {
        if (captured.type != TriggerType::Keyboard) {
            app.notice =
                "Panic key must be a keyboard key. Please select again.";

            app.capture_target = CaptureTarget::None;
            return;
        }

        ClickProfile& profile = app.CurrentProfile();

        profile.panic_key = captured.code;

        app.ApplyHookSettings();

        app.notice =
            "Panic key bound to " +
            KeyboardKeyName(captured.code) +
            ".";

        app.capture_target = CaptureTarget::None;
        return;
    }

    app.capture_target = CaptureTarget::None;
}

// -----------------------------------------------------------------------------
// WinForms-like GroupBox and custom mouse graphic helpers
// -----------------------------------------------------------------------------

void BeginGroupBox(const char* title, float height, float dpi) {
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;

    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    const ImU32 border_col = ImGui::ColorConvertFloat4ToU32(COLOR_GROUP_BORDER);
    const ImU32 text_col = ImGui::ColorConvertFloat4ToU32(COLOR_TEXT);

    const float title_height = ImGui::GetTextLineHeight();
    const ImVec2 text_size = ImGui::CalcTextSize(title);

    const float pad_x = 8.0f * dpi;
    const float pad_top = (title_height * 0.5f) + 4.0f * dpi;
    const float pad_bottom = 8.0f * dpi;

    // Clear gap behind title on top border line
    const ImVec2 text_pos(pos.x + pad_x, pos.y);
    draw_list->AddText(text_pos, text_col, title);

    const float gap_left = text_pos.x - 4.0f * dpi;
    const float gap_right = text_pos.x + text_size.x + 4.0f * dpi;
    const float top_y = pos.y + title_height * 0.5f;

    // Top border left segment
    draw_list->AddLine(
        ImVec2(pos.x, top_y),
        ImVec2(gap_left, top_y),
        border_col,
        1.0f
    );
    // Top border right segment
    draw_list->AddLine(
        ImVec2(gap_right, top_y),
        ImVec2(pos.x + width, top_y),
        border_col,
        1.0f
    );
    // Bottom, left, right borders
    draw_list->AddLine(
        ImVec2(pos.x, pos.y + height),
        ImVec2(pos.x + width, pos.y + height),
        border_col,
        1.0f
    );
    draw_list->AddLine(
        ImVec2(pos.x, top_y),
        ImVec2(pos.x, pos.y + height),
        border_col,
        1.0f
    );
    draw_list->AddLine(
        ImVec2(pos.x + width, top_y),
        ImVec2(pos.x + width, pos.y + height),
        border_col,
        1.0f
    );

    // Advance cursor inside group
    ImGui::SetCursorScreenPos(
        ImVec2(
            pos.x + 10.0f * dpi,
            pos.y + pad_top
        )
    );

    // Reserve total group height so next widget starts below
    // We use an invisible dummy at the end via EndGroupBox.
    ImGui::BeginGroup();
    (void)pad_bottom;
}

void EndGroupBox(float height, float dpi) {
    ImGui::EndGroup();

    const ImVec2 pos = ImGui::GetItemRectMin();
    // ItemRectMin is inside; instead track via cursor & known start:
    // Simpler: BeginGroupBox sets cursor inside, and caller sets
    // ImGui::SetCursorScreenPos after EndGroupBox? Here we advance
    // using a dummy equal to remaining height.
    (void)pos;
    (void)height;
    (void)dpi;
}

// Alternative deterministic group box helper using explicit rectangle.
struct GroupBoxRect {
    ImVec2 min;
    ImVec2 max;
    ImVec2 content_start;

    GroupBoxRect(const char* title, float height, float dpi) {
        min = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        max = ImVec2(min.x + width, min.y + height);

        ImDrawList* draw_list = ImGui::GetWindowDrawList();
        const ImU32 border_col =
            ImGui::ColorConvertFloat4ToU32(COLOR_GROUP_BORDER);
        const ImU32 text_col =
            ImGui::ColorConvertFloat4ToU32(COLOR_TEXT);

        const float title_height = ImGui::GetTextLineHeight();
        const ImVec2 text_size = ImGui::CalcTextSize(title);
        const float pad_x = 8.0f * dpi;

        const ImVec2 text_pos(min.x + pad_x, min.y);
        draw_list->AddText(text_pos, text_col, title);

        const float top_y = min.y + title_height * 0.5f;
        const float gap_left = text_pos.x - 4.0f * dpi;
        const float gap_right = text_pos.x + text_size.x + 4.0f * dpi;

        draw_list->AddLine(
            ImVec2(min.x, top_y),
            ImVec2(gap_left, top_y),
            border_col,
            1.0f
        );
        draw_list->AddLine(
            ImVec2(gap_right, top_y),
            ImVec2(max.x, top_y),
            border_col,
            1.0f
        );
        draw_list->AddLine(
            ImVec2(min.x, max.y),
            ImVec2(max.x, max.y),
            border_col,
            1.0f
        );
        draw_list->AddLine(
            ImVec2(min.x, top_y),
            ImVec2(min.x, max.y),
            border_col,
            1.0f
        );
        draw_list->AddLine(
            ImVec2(max.x, top_y),
            ImVec2(max.x, max.y),
            border_col,
            1.0f
        );

        content_start = ImVec2(
            min.x + 10.0f * dpi,
            min.y + title_height + 4.0f * dpi
        );
    }

    void ResetCursor() const {
        ImGui::SetCursorScreenPos(content_start);
    }

    void AdvanceCursor() const {
        ImGui::SetCursorScreenPos(ImVec2(min.x, max.y + 8.0f));
    }

    float InnerWidth(float dpi) const {
        return (max.x - min.x) - 20.0f * dpi;
    }
};

// Draws a classic mouse diagram inside the Clicks group.
// Returns clicked button via out param if user clicks a region.
bool DrawMouseDiagram(
    MouseButton& selected,
    float dpi,
    ImVec2 center,
    bool& changed
) {
    changed = false;

    ImDrawList* dl = ImGui::GetWindowDrawList();

    const float body_w = 72.0f * dpi;
    const float body_h = 104.0f * dpi;
    const float half_w = body_w * 0.5f;
    const float half_h = body_h * 0.5f;

    const ImVec2 min(center.x - half_w, center.y - half_h);
    const ImVec2 max(center.x + half_w, center.y + half_h);

    // Invisible buttons for click regions
    const float top_h = body_h * 0.44f;

    // Left button region
    ImGui::SetCursorScreenPos(min);
    ImGui::InvisibleButton(
        "##mouse_left",
        ImVec2(half_w, top_h)
    );
    if (ImGui::IsItemClicked()) {
        selected = MouseButton::Left;
        changed = true;
    }
    const bool left_hover = ImGui::IsItemHovered();

    // Middle wheel region
    ImGui::SetCursorScreenPos(ImVec2(center.x - 9.0f * dpi, min.y));
    ImGui::InvisibleButton(
        "##mouse_middle",
        ImVec2(18.0f * dpi, top_h * 0.95f)
    );
    if (ImGui::IsItemClicked()) {
        selected = MouseButton::Middle;
        changed = true;
    }
    const bool mid_hover = ImGui::IsItemHovered();

    // Right button region
    ImGui::SetCursorScreenPos(ImVec2(center.x, min.y));
    ImGui::InvisibleButton(
        "##mouse_right",
        ImVec2(half_w, top_h)
    );
    if (ImGui::IsItemClicked()) {
        selected = MouseButton::Right;
        changed = true;
    }
    const bool right_hover = ImGui::IsItemHovered();

    // Colors
    const ImU32 body_fill = IM_COL32(248, 248, 248, 255);
    const ImU32 body_border = IM_COL32(70, 70, 70, 255);
    const ImU32 active_fill = IM_COL32(220, 90, 90, 255);   // soft red like screenshot
    const ImU32 active_fill_mid = IM_COL32(90, 90, 90, 255);
    const ImU32 hover_fill = IM_COL32(220, 235, 250, 255);
    const ImU32 divider_col = IM_COL32(120, 120, 120, 255);

    // Body base rounded shape
    dl->AddRectFilled(
        ImVec2(min.x, min.y + half_h * 0.25f),
        max,
        body_fill,
        half_w * 0.85f
    );
    dl->AddRect(
        ImVec2(min.x, min.y + half_h * 0.25f),
        max,
        body_border,
        half_w * 0.85f,
        0,
        1.5f
    );

    // Top button area
    const float mid_x = center.x;

    // Left button
    ImU32 left_col = body_fill;
    if (selected == MouseButton::Left) {
        left_col = active_fill;
    } else if (left_hover) {
        left_col = hover_fill;
    }
    dl->AddRectFilled(
        ImVec2(min.x, min.y),
        ImVec2(mid_x - 3.0f * dpi, min.y + top_h),
        left_col,
        half_w * 0.85f,
        ImDrawFlags_RoundCornersTopLeft
    );

    // Right button
    ImU32 right_col = body_fill;
    if (selected == MouseButton::Right) {
        right_col = active_fill;
    } else if (right_hover) {
        right_col = hover_fill;
    }
    dl->AddRectFilled(
        ImVec2(mid_x + 3.0f * dpi, min.y),
        ImVec2(max.x, min.y + top_h),
        right_col,
        half_w * 0.85f,
        ImDrawFlags_RoundCornersTopRight
    );

    // Middle wheel
    ImU32 mid_col = IM_COL32(180, 180, 180, 255);
    if (selected == MouseButton::Middle) {
        mid_col = active_fill;
    } else if (mid_hover) {
        mid_col = hover_fill;
    }
    dl->AddRectFilled(
        ImVec2(mid_x - 5.0f * dpi, min.y + 3.0f * dpi),
        ImVec2(mid_x + 5.0f * dpi, min.y + top_h * 0.82f),
        mid_col,
        4.0f * dpi
    );
    dl->AddRect(
        ImVec2(mid_x - 5.0f * dpi, min.y + 3.0f * dpi),
        ImVec2(mid_x + 5.0f * dpi, min.y + top_h * 0.82f),
        body_border,
        4.0f * dpi
    );

    // Outline around top buttons & divider lines
    dl->AddLine(
        ImVec2(min.x, min.y + top_h),
        ImVec2(max.x, min.y + top_h),
        divider_col,
        1.5f
    );
    dl->AddLine(
        ImVec2(mid_x, min.y),
        ImVec2(mid_x, min.y + top_h),
        divider_col,
        1.5f
    );
    dl->AddLine(
        ImVec2(min.x, min.y + half_h * 0.25f),
        ImVec2(min.x, min.y + top_h),
        body_border,
        1.5f
    );
    dl->AddLine(
        ImVec2(max.x, min.y + half_h * 0.25f),
        ImVec2(max.x, min.y + top_h),
        body_border,
        1.5f
    );
    dl->AddLine(
        ImVec2(min.x, min.y + top_h),
        ImVec2(min.x, min.y + half_h * 0.25f),
        body_border,
        1.5f
    );
    dl->AddLine(
        ImVec2(max.x, min.y + top_h),
        ImVec2(max.x, min.y + half_h * 0.25f),
        body_border,
        1.5f
    );

    return left_hover || mid_hover || right_hover;
}

// -----------------------------------------------------------------------------
// Window header (green classic title bar with status + minimize/close)
// -----------------------------------------------------------------------------

void DrawWindowHeader(AppState& app) {
    const float dpi = app.dpi_scale;
    const float header_height = HEADER_HEIGHT * dpi;

    const ImVec2 window_position = ImGui::GetWindowPos();
    const ImVec2 window_size = ImGui::GetWindowSize();

    ImDrawList* draw_list = ImGui::GetWindowDrawList();

    draw_list->AddRectFilled(
        window_position,
        ImVec2(
            window_position.x + window_size.x,
            window_position.y + header_height
        ),
        ImGui::ColorConvertFloat4ToU32(COLOR_HEADER_BG)
    );

    // Title text
    ImGui::SetCursorScreenPos(
        ImVec2(
            window_position.x + 10.0f * dpi,
            window_position.y + 6.0f * dpi
        )
    );
    ImGui::TextColored(
        MakeColor(255, 255, 255),
        "Portable AutoClicker"
    );

    // Status indicator on header right (next to buttons)
    const bool active = app.engine.IsActive();
    const char* status_text = active ? "ACTIVE" : "IDLE";
    const ImVec4 status_col = active
        ? MakeColor(210, 255, 210)
        : MakeColor(230, 230, 230);

    // Drag area in middle of header
    const float drag_left = 175.0f * dpi;
    const float buttons_width = 80.0f * dpi;
    const float drag_width =
        (std::max)(
            20.0f * dpi,
            window_size.x - drag_left - buttons_width
        );

    ImGui::SetCursorScreenPos(
        ImVec2(
            window_position.x + drag_left,
            window_position.y
        )
    );
    ImGui::InvisibleButton(
        "##header_drag",
        ImVec2(drag_width, header_height)
    );

    if (ImGui::IsItemActivated()) {
        POINT cursor{};
        if (GetCursorPos(&cursor)) {
            RECT window_rect{};
            if (GetWindowRect(app.hwnd, &window_rect)) {
                app.drag_offset_x = cursor.x - window_rect.left;
                app.drag_offset_y = cursor.y - window_rect.top;
                app.dragging_window = true;
            }
        }
    }

    if (ImGui::IsItemActive() &&
        app.dragging_window &&
        ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) {
        POINT cursor{};
        if (GetCursorPos(&cursor)) {
            SetWindowPos(
                app.hwnd,
                nullptr,
                cursor.x - app.drag_offset_x,
                cursor.y - app.drag_offset_y,
                0,
                0,
                SWP_NOSIZE |
                SWP_NOZORDER |
                SWP_NOACTIVATE
            );
        }
    }

    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        app.dragging_window = false;
    }

    // Status pill right before min/close
    ImGui::SetCursorScreenPos(
        ImVec2(
            window_position.x + window_size.x - 145.0f * dpi,
            window_position.y + 6.0f * dpi
        )
    );
    ImGui::TextColored(
        status_col,
        "[%s]",
        status_text
    );

    // Min / Close buttons
    ImGui::SetCursorScreenPos(
        ImVec2(
            window_position.x + window_size.x - 74.0f * dpi,
            window_position.y + 3.0f * dpi
        )
    );

    ImGui::PushStyleVar(
        ImGuiStyleVar_FramePadding,
        ImVec2(6.0f * dpi, 2.0f * dpi)
    );
    ImGui::PushStyleColor(ImGuiCol_Button, MakeColor(18, 145, 18));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, MakeColor(35, 170, 35));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, MakeColor(10, 100, 10));
    ImGui::PushStyleColor(ImGuiCol_Text, MakeColor(255, 255, 255));

    if (ImGui::Button("-", ImVec2(27.0f * dpi, 24.0f * dpi))) {
        ShowWindow(app.hwnd, SW_MINIMIZE);
    }

    ImGui::SameLine(0.0f, 4.0f * dpi);

    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, MakeColor(195, 40, 40));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, MakeColor(150, 25, 25));

    if (ImGui::Button("X", ImVec2(27.0f * dpi, 24.0f * dpi))) {
        PostMessageW(app.hwnd, WM_CLOSE, 0, 0);
    }

    ImGui::PopStyleColor(2);
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();
}

// -----------------------------------------------------------------------------
// Main unified UI (Speed AutoClicker style GroupBox layout)
// -----------------------------------------------------------------------------

void DrawMainWindow(AppState& app) {
    const float dpi = app.dpi_scale;

    ImGuiIO& io = ImGui::GetIO();

    ImGui::SetNextWindowPos(
        ImVec2(0.0f, 0.0f),
        ImGuiCond_Always
    );

    ImGui::SetNextWindowSize(
        io.DisplaySize,
        ImGuiCond_Always
    );

    ImGui::PushStyleVar(
        ImGuiStyleVar_WindowPadding,
        ImVec2(0.0f, 0.0f)
    );

    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoNavFocus;

    ImGui::Begin(
        "##PortableAutoClickerRoot",
        nullptr,
        flags
    );

    DrawWindowHeader(app);

    // Content starts below header with margin
    const float margin_x = 10.0f * dpi;
    ImGui::SetCursorPos(
        ImVec2(
            margin_x,
            HEADER_HEIGHT * dpi + 8.0f * dpi
        )
    );

    ClickProfile& profile = app.CurrentProfile();
    bool engine_changed = false;

    // =========================================================================
    // GROUP 1: Activation
    // =========================================================================
    {
        GroupBoxRect gb("Activation", 88.0f * dpi, dpi);

        // Row 1: Activation Key + SELECT...
        gb.ResetCursor();

        const float label_w = 120.0f * dpi;
        const float select_w = 105.0f * dpi;
        const float row_w = gb.InnerWidth(dpi);
        const float key_box_w = (std::max)(120.0f * dpi, row_w - label_w - select_w - 12.0f * dpi);

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Activation Key:");

        ImGui::SameLine(label_w);

        const bool capturing_trigger =
            app.capture_target == CaptureTarget::Trigger;

        std::string key_box_text = capturing_trigger
            ? "PRESS KEY..."
            : TriggerBindingName(profile.trigger);

        // Key display box (read-only look button)
        ImGui::PushStyleColor(ImGuiCol_Button, MakeColor(238, 238, 238));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, MakeColor(228, 236, 248));
        ImGui::PushStyleColor(ImGuiCol_Text, COLOR_TEXT);
        if (ImGui::Button(
                key_box_text.c_str(),
                ImVec2(key_box_w, 26.0f * dpi)
            )) {
            app.capture_target = CaptureTarget::Trigger;
            app.hooks.SetCaptureMode(true);
        }
        ImGui::PopStyleColor(3);

        ImGui::SameLine();

        ImGui::PushStyleColor(ImGuiCol_Button, COLOR_BLUE_BTN);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, COLOR_BLUE_BTN_HOV);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, COLOR_BLUE_BTN_ACT);
        ImGui::PushStyleColor(ImGuiCol_Text, MakeColor(255, 255, 255));

        if (ImGui::Button(
                capturing_trigger ? "CANCEL" : "SELECT...",
                ImVec2(select_w, 26.0f * dpi)
            )) {
            if (capturing_trigger) {
                app.capture_target = CaptureTarget::None;
                app.hooks.SetCaptureMode(false);
            } else {
                app.capture_target = CaptureTarget::Trigger;
                app.hooks.SetCaptureMode(true);
            }
        }
        ImGui::PopStyleColor(4);

        // Row 2: Activation Mode + Panic Key button
        ImGui::SetCursorScreenPos(
            ImVec2(
                gb.content_start.x,
                gb.content_start.y + 36.0f * dpi
            )
        );

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Activation Mode:");

        ImGui::SameLine(label_w);

        bool hold_mode = profile.trigger_mode == TriggerMode::Hold;
        bool toggle_mode = profile.trigger_mode == TriggerMode::Toggle;

        if (ImGui::RadioButton("hold", hold_mode)) {
            profile.trigger_mode = TriggerMode::Hold;
            app.ApplyHookSettings();
        }

        ImGui::SameLine(0.0f, 14.0f * dpi);

        if (ImGui::RadioButton("toggle", toggle_mode)) {
            profile.trigger_mode = TriggerMode::Toggle;
            app.ApplyHookSettings();
        }

        // Panic key button on right
        const bool capturing_panic =
            app.capture_target == CaptureTarget::PanicKey;

        const std::string panic_label = capturing_panic
            ? "PRESS KEY..."
            : "Panic Key: " + KeyboardKeyName(profile.panic_key);

        const float panic_w = 115.0f * dpi;
        ImGui::SameLine(
            (std::max)(
                ImGui::GetCursorPosX() + 8.0f * dpi,
                gb.min.x + gb.InnerWidth(dpi) - panic_w + 10.0f * dpi
            )
        );

        ImGui::PushStyleColor(ImGuiCol_Button, COLOR_BLUE_BTN);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, COLOR_BLUE_BTN_HOV);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, COLOR_BLUE_BTN_ACT);
        ImGui::PushStyleColor(ImGuiCol_Text, MakeColor(255, 255, 255));

        if (ImGui::Button(
                panic_label.c_str(),
                ImVec2(panic_w, 24.0f * dpi)
            )) {
            if (capturing_panic) {
                app.capture_target = CaptureTarget::None;
                app.hooks.SetCaptureMode(false);
            } else {
                app.capture_target = CaptureTarget::PanicKey;
                app.hooks.SetCaptureMode(true);
            }
        }
        ImGui::PopStyleColor(4);

        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Emergency stop key (default F8). Stops clicking immediately."
            );
        }

        gb.AdvanceCursor();
    }

    // =========================================================================
    // GROUP 2: Clicks (mouse button selection with mouse graphic)
    // =========================================================================
    {
        GroupBoxRect gb("Clicks", 162.0f * dpi, dpi);

        gb.ResetCursor();

        const float inner_w = gb.InnerWidth(dpi);
        const float center_x = gb.content_start.x + inner_w * 0.5f;
        const ImVec2 mouse_center(
            center_x,
            gb.content_start.y + 76.0f * dpi
        );

        // Top center: Middle mouse button radio
        {
            const char* mid_label = "middle Mouse Button (Scroll Wheel)";
            const char* mid_sub = "MButton";
            const float mid_w = ImGui::CalcTextSize(mid_label).x;
            const float sub_w = ImGui::CalcTextSize(mid_sub).x;

            ImGui::SetCursorScreenPos(
                ImVec2(
                    center_x - (ImGui::CalcTextSize("o ").x + mid_w) * 0.5f,
                    gb.content_start.y
                )
            );

            bool mid_selected =
                profile.target_mouse_button == MouseButton::Middle;

            if (ImGui::RadioButton(mid_label, mid_selected)) {
                profile.target_mouse_button = MouseButton::Middle;
                engine_changed = true;
            }

            ImGui::SetCursorScreenPos(
                ImVec2(
                    center_x - sub_w * 0.5f,
                    gb.content_start.y + 20.0f * dpi
                )
            );
            ImGui::TextUnformatted(mid_sub);
        }

        // Left mouse button radio (left of mouse graphic)
        {
            const float left_block_w = 148.0f * dpi;
            ImGui::SetCursorScreenPos(
                ImVec2(
                    gb.content_start.x + 4.0f * dpi,
                    mouse_center.y - 14.0f * dpi
                )
            );

            bool left_selected =
                profile.target_mouse_button == MouseButton::Left;

            if (ImGui::RadioButton("left Mouse Button", left_selected)) {
                profile.target_mouse_button = MouseButton::Left;
                engine_changed = true;
            }

            ImGui::SetCursorScreenPos(
                ImVec2(
                    gb.content_start.x + 22.0f * dpi,
                    mouse_center.y + 4.0f * dpi
                )
            );
            ImGui::TextUnformatted("LButton");

            (void)left_block_w;
        }

        // Right mouse button radio (right of mouse graphic)
        {
            ImGui::SetCursorScreenPos(
                ImVec2(
                    center_x + 54.0f * dpi,
                    mouse_center.y - 14.0f * dpi
                )
            );

            bool right_selected =
                profile.target_mouse_button == MouseButton::Right;

            if (ImGui::RadioButton("right Mouse Button", right_selected)) {
                profile.target_mouse_button = MouseButton::Right;
                engine_changed = true;
            }

            ImGui::SetCursorScreenPos(
                ImVec2(
                    center_x + 72.0f * dpi,
                    mouse_center.y + 4.0f * dpi
                )
            );
            ImGui::TextUnformatted("RButton");
        }

        // Draw the mouse graphic in center (clickable)
        {
            // Temporarily move cursor to avoid interfering with drawlist items
            MouseButton selected = profile.target_mouse_button;
            bool mouse_clicked = false;

            // Keep ImGui interactive items working despite custom drawing
            const ImVec2 saved_cursor = ImGui::GetCursorScreenPos();

            DrawMouseDiagram(
                selected,
                dpi,
                mouse_center,
                mouse_clicked
            );

            ImGui::SetCursorScreenPos(saved_cursor);

            if (mouse_clicked &&
                selected != profile.target_mouse_button) {
                profile.target_mouse_button = selected;
                engine_changed = true;
            }
        }

        gb.AdvanceCursor();
    }

    // =========================================================================
    // GROUP 3: Click rate
    // =========================================================================
    {
        GroupBoxRect gb("Click rate", 110.0f * dpi, dpi);

        gb.ResetCursor();

        // Row 1: CPS input + label
        double target_cps = profile.target_cps;

        ImGui::SetNextItemWidth(105.0f * dpi);

        if (ImGui::InputDouble(
                "##target_cps",
                &target_cps,
                0.5,
                5.0,
                "%.2f",
                ImGuiInputTextFlags_CharsDecimal
            )) {
            if (std::isfinite(target_cps)) {
                profile.target_cps = target_cps;
                engine_changed = true;
            }
        }

        if (ImGui::IsItemDeactivatedAfterEdit()) {
            profile.target_cps = std::clamp(
                std::isfinite(profile.target_cps)
                    ? profile.target_cps
                    : 12.0,
                1.0,
                200.0
            );
            engine_changed = true;
        }

        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Clicks per second");

        // Row 2: Duty cycle input + label
        ImGui::SetCursorScreenPos(
            ImVec2(
                gb.content_start.x,
                gb.content_start.y + 34.0f * dpi
            )
        );

        double duty = profile.click_duty_cycle;

        ImGui::SetNextItemWidth(105.0f * dpi);

        if (ImGui::InputDouble(
                "##click_duty_cycle",
                &duty,
                1.0,
                10.0,
                "%.2f",
                ImGuiInputTextFlags_CharsDecimal
            )) {
            if (std::isfinite(duty)) {
                profile.click_duty_cycle = duty;
                engine_changed = true;
            }
        }

        if (ImGui::IsItemDeactivatedAfterEdit()) {
            profile.click_duty_cycle = std::clamp(
                std::isfinite(profile.click_duty_cycle)
                    ? profile.click_duty_cycle
                    : 50.0,
                0.0,
                95.0
            );
            engine_changed = true;
        }

        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Click duty cycle:  %  (0 - 95)");

        // Row 3: Click / Wait summary right-aligned like Speed AutoClicker
        const double cps = std::clamp(profile.target_cps, 1.0, 200.0);
        const double period_ms = 1000.0 / cps;

        const double requested_hold_ms =
            period_ms *
            std::clamp(profile.click_duty_cycle, 0.0, 95.0) /
            100.0;

        const double hold_ms = std::clamp(
            requested_hold_ms,
            0.0,
            period_ms * 0.95
        );

        const double wait_ms = (std::max)(0.0, period_ms - hold_ms);

        char summary[96]{};
        std::snprintf(
            summary,
            sizeof(summary),
            "Click / Wait: %.1f ms / %.1f ms",
            hold_ms,
            wait_ms
        );

        const float summary_w = ImGui::CalcTextSize(summary).x;
        ImGui::SetCursorScreenPos(
            ImVec2(
                gb.max.x - summary_w - 14.0f * dpi,
                gb.content_start.y + 68.0f * dpi
            )
        );
        ImGui::TextUnformatted(summary);

        gb.AdvanceCursor();
    }

    // =========================================================================
    // GROUP 4: Profiles & Misc
    // =========================================================================
    {
        GroupBoxRect gb("Profiles & Misc", 104.0f * dpi, dpi);

        gb.ResetCursor();

        // Row 1: Profile combo + Save + Delete
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Profile:");

        ImGui::SameLine(65.0f * dpi);

        const float combo_w = 190.0f * dpi;

        ImGui::SetNextItemWidth(combo_w);

        if (ImGui::BeginCombo(
                "##profile_selector",
                profile.name.c_str()
            )) {
            for (std::size_t i = 0; i < app.config.profiles.size(); ++i) {
                const bool selected =
                    i == app.selected_profile_index;

                ImGui::PushID(static_cast<int>(i));

                if (ImGui::Selectable(
                        app.config.profiles[i].name.c_str(),
                        selected
                    )) {
                    app.SelectProfile(i);
                }

                if (selected) {
                    ImGui::SetItemDefaultFocus();
                }

                ImGui::PopID();
            }

            ImGui::EndCombo();
        }

        ImGui::SameLine();

        if (ImGui::Button(
                "Save",
                ImVec2(68.0f * dpi, 24.0f * dpi)
            )) {
            app.SaveConfig();
        }

        ImGui::SameLine();

        const bool can_delete = app.config.profiles.size() > 1;

        if (!can_delete) {
            ImGui::BeginDisabled();
        }

        if (ImGui::Button(
                "Delete",
                ImVec2(68.0f * dpi, 24.0f * dpi)
            )) {
            const std::string removed_name =
                app.CurrentProfile().name;

            app.config.profiles.erase(
                app.config.profiles.begin() +
                static_cast<std::ptrdiff_t>(
                    app.selected_profile_index
                )
            );

            if (app.selected_profile_index >= app.config.profiles.size()) {
                app.selected_profile_index =
                    app.config.profiles.size() - 1;
            }

            app.config.selected_profile = app.CurrentProfile().name;

            app.ApplyAllSettings();

            app.notice = "Deleted profile: " + removed_name;
        }

        if (!can_delete) {
            ImGui::EndDisabled();
        }

        // Row 2: Create profile + Always on top
        ImGui::SetCursorScreenPos(
            ImVec2(
                gb.content_start.x,
                gb.content_start.y + 34.0f * dpi
            )
        );

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("New profile:");

        ImGui::SameLine(85.0f * dpi);

        ImGui::SetNextItemWidth(170.0f * dpi);
        ImGui::InputText(
            "##new_profile_name",
            app.new_profile_name.data(),
            app.new_profile_name.size()
        );

        ImGui::SameLine();

        if (ImGui::Button(
                "Create",
                ImVec2(68.0f * dpi, 24.0f * dpi)
            )) {
            std::string requested_name =
                app.new_profile_name.data();

            requested_name = autoclicker::config_detail::
                SanitizeProfileName(std::move(requested_name));

            bool duplicate = false;

            for (const ClickProfile& existing : app.config.profiles) {
                if (AppState::EqualsIgnoreCase(
                        existing.name,
                        requested_name
                    )) {
                    duplicate = true;
                    break;
                }
            }

            if (duplicate) {
                app.notice = "A profile with that name already exists.";
            } else {
                ClickProfile created = app.CurrentProfile();
                created.name = requested_name;

                app.config.profiles.push_back(std::move(created));

                app.selected_profile_index =
                    app.config.profiles.size() - 1;

                app.config.selected_profile = requested_name;

                app.new_profile_name.fill('\0');

                app.ApplyAllSettings();

                app.notice = "Created profile: " + requested_name;
            }
        }

        // Always on top on right
        {
            bool always_on_top = profile.always_on_top;
            const float top_w = 120.0f * dpi;

            ImGui::SameLine(
                (std::max)(
                    ImGui::GetCursorPosX() + 6.0f * dpi,
                    gb.max.x - top_w - 8.0f * dpi
                )
            );

            if (ImGui::Checkbox("Always on Top", &always_on_top)) {
                profile.always_on_top = always_on_top;
                app.ApplyAlwaysOnTop();
            }
        }

        // Notice text line (if any)
        if (!app.notice.empty()) {
            ImGui::SetCursorScreenPos(
                ImVec2(
                    gb.content_start.x,
                    gb.content_start.y + 66.0f * dpi
                )
            );
            ImGui::TextColored(COLOR_TEXT_MUTED, "%s", app.notice.c_str());
        } else {
            ImGui::SetCursorScreenPos(
                ImVec2(
                    gb.content_start.x,
                    gb.content_start.y + 66.0f * dpi
                )
            );
            ImGui::TextColored(
                COLOR_TEXT_MUTED,
                "Config saved beside executable as config.ini"
            );
        }

        gb.AdvanceCursor();
    }

    if (engine_changed) {
        app.ApplyEngineSettings();
    }

    // =========================================================================
    // Bottom buttons: Save & Close / Exit (like OK / EXIT)
    // =========================================================================
    {
        const float footer_y =
            io.DisplaySize.y - 42.0f * dpi;

        const float btn_w = 105.0f * dpi;
        const float btn_h = 28.0f * dpi;

        ImGui::SetCursorPos(
            ImVec2(
                io.DisplaySize.x - margin_x - btn_w * 2.0f - 8.0f * dpi,
                footer_y
            )
        );

        ImGui::PushStyleColor(ImGuiCol_Button, COLOR_BLUE_BTN);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, COLOR_BLUE_BTN_HOV);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, COLOR_BLUE_BTN_ACT);
        ImGui::PushStyleColor(ImGuiCol_Text, MakeColor(255, 255, 255));

        if (ImGui::Button("SAVE", ImVec2(btn_w, btn_h))) {
            app.SaveConfig();
        }

        ImGui::SameLine(0.0f, 8.0f * dpi);

        if (ImGui::Button("EXIT", ImVec2(btn_w, btn_h))) {
            PostMessageW(app.hwnd, WM_CLOSE, 0, 0);
        }

        ImGui::PopStyleColor(4);

        // Engine status in footer left
        ImGui::SetCursorPos(
            ImVec2(margin_x, footer_y + 6.0f * dpi)
        );

        const bool active = app.engine.IsActive();
        if (!app.hooks_ready) {
            ImGui::TextColored(
                COLOR_RED,
                "Hotkeys offline (run as admin or check security)"
            );
        } else if (active) {
            ImGui::TextColored(COLOR_GREEN, "Status: ACTIVE");
        } else {
            ImGui::TextColored(COLOR_TEXT_MUTED, "Status: IDLE");
        }
    }

    ImGui::End();

    ImGui::PopStyleVar();
}

// -----------------------------------------------------------------------------
// Window procedure
// -----------------------------------------------------------------------------

LRESULT CALLBACK MainWindowProc(
    HWND hwnd,
    UINT message,
    WPARAM wparam,
    LPARAM lparam
) noexcept {
    AppState* app = reinterpret_cast<AppState*>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA)
    );

    if (message == WM_NCCREATE) {
        const auto* create_struct =
            reinterpret_cast<const CREATESTRUCTW*>(lparam);

        app = static_cast<AppState*>(create_struct->lpCreateParams);

        if (app != nullptr) {
            app->hwnd = hwnd;

            SetWindowLongPtrW(
                hwnd,
                GWLP_USERDATA,
                reinterpret_cast<LONG_PTR>(app)
            );
        }
    }

    if (ImGui::GetCurrentContext() != nullptr) {
        if (ImGui_ImplWin32_WndProcHandler(
                hwnd,
                message,
                wparam,
                lparam
            )) {
            return 1;
        }
    }

    switch (message) {
        case WM_SIZE:
            if (wparam != SIZE_MINIMIZED) {
                g_graphics.pending_width =
                    static_cast<UINT>(LOWORD(lparam));

                g_graphics.pending_height =
                    static_cast<UINT>(HIWORD(lparam));
            }

            return 0;

        case WM_DPICHANGED:
            if (app != nullptr) {
                const UINT dpi = HIWORD(wparam);

                app->dpi_scale = std::max(
                    0.75f,
                    static_cast<float>(dpi) / 96.0f
                );

                app->dpi_changed = true;
            }

            if (lparam != 0) {
                const auto* suggested_rect =
                    reinterpret_cast<const RECT*>(lparam);

                SetWindowPos(
                    hwnd,
                    nullptr,
                    suggested_rect->left,
                    suggested_rect->top,
                    suggested_rect->right - suggested_rect->left,
                    suggested_rect->bottom - suggested_rect->top,
                    SWP_NOZORDER | SWP_NOACTIVATE
                );
            }

            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_SYSCOMMAND:
            if ((wparam & 0xFFF0) == SC_KEYMENU) {
                return 0;
            }
            break;

        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            if (app != nullptr) {
                app->Shutdown();
            }

            PostQuitMessage(0);
            return 0;

        case WM_NCDESTROY:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;

        default:
            break;
    }

    return DefWindowProcW(
        hwnd,
        message,
        wparam,
        lparam
    );
}

// -----------------------------------------------------------------------------
// Window and runtime initialization
// -----------------------------------------------------------------------------

bool RegisterMainWindowClass(
    HINSTANCE instance
) noexcept {
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_CLASSDC;
    window_class.lpfnWndProc = MainWindowProc;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hbrBackground = nullptr;
    window_class.lpszClassName = WINDOW_CLASS_NAME;

    return RegisterClassExW(&window_class) != 0;
}

HWND CreateMainWindow(
    HINSTANCE instance,
    AppState& app
) noexcept {
    const UINT system_dpi = GetDpiForSystem();

    const float scale = std::max(
        0.75f,
        static_cast<float>(system_dpi) / 96.0f
    );

    const int width = static_cast<int>(
        BASE_WINDOW_WIDTH * scale
    );

    const int height = static_cast<int>(
        BASE_WINDOW_HEIGHT * scale
    );

    const int x =
        (GetSystemMetrics(SM_CXSCREEN) - width) / 2;

    const int y =
        (GetSystemMetrics(SM_CYSCREEN) - height) / 2;

    return CreateWindowExW(
        WS_EX_APPWINDOW,
        WINDOW_CLASS_NAME,
        WINDOW_TITLE,
        WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        x,
        y,
        width,
        height,
        nullptr,
        nullptr,
        instance,
        &app
    );
}

bool InitializeRuntime(AppState& app) noexcept {
    if (!app.engine.Start()) {
        return false;
    }

    app.engine_started = true;

    app.ApplyEngineSettings();

    app.hooks_ready = app.hooks.Start(app.CurrentProfile());

    if (!app.hooks_ready) {
        app.notice =
            "Warning: low-level input hooks could not be installed.";
    }

    app.ApplyAlwaysOnTop();

    return true;
}

// -----------------------------------------------------------------------------
// Rendering and event-driven idle detection
// -----------------------------------------------------------------------------

bool IsCursorOverWindow(HWND hwnd) noexcept {
    POINT cursor{};

    if (!GetCursorPos(&cursor)) {
        return false;
    }

    const HWND window_under_cursor = WindowFromPoint(cursor);

    if (window_under_cursor == nullptr) {
        return false;
    }

    const HWND root = GetAncestor(
        window_under_cursor,
        GA_ROOT
    );

    return root == hwnd;
}

bool IsWindowForeground(HWND hwnd) noexcept {
    return GetForegroundWindow() == hwnd;
}

bool RenderOneFrame(AppState& app) noexcept {
    if (g_graphics.context == nullptr ||
        g_graphics.swap_chain == nullptr ||
        g_graphics.render_target == nullptr) {
        return false;
    }

    if (g_graphics.pending_width != 0 &&
        g_graphics.pending_height != 0) {
        const UINT width = g_graphics.pending_width;
        const UINT height = g_graphics.pending_height;

        g_graphics.pending_width = 0;
        g_graphics.pending_height = 0;

        if (!g_graphics.Resize(width, height)) {
            return false;
        }
    }

    RebuildDpiResources(app);

    ProcessPendingCapture(app);

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();

    ImGui::NewFrame();

    DrawMainWindow(app);

    ImGui::Render();

    constexpr float clear_color[4]{
        240.0f / 255.0f,
        240.0f / 255.0f,
        240.0f / 255.0f,
        1.0f
    };

    g_graphics.context->OMSetRenderTargets(
        1,
        &g_graphics.render_target,
        nullptr
    );

    g_graphics.context->ClearRenderTargetView(
        g_graphics.render_target,
        clear_color
    );

    ImGui_ImplDX11_RenderDrawData(
        ImGui::GetDrawData()
    );

    const HRESULT result = g_graphics.swap_chain->Present(
        1,
        0
    );

    if (result == DXGI_ERROR_DEVICE_REMOVED ||
        result == DXGI_ERROR_DEVICE_RESET ||
        FAILED(result)) {
        return false;
    }

    return true;
}

void RunMessageLoop(AppState& app) {
    MSG message{};

    bool quit = false;

    bool first_frame_rendered = false;
    ULONGLONG last_render_time = 0;

    while (!quit) {
        while (PeekMessageW(
            &message,
            nullptr,
            0,
            0,
            PM_REMOVE
        )) {
            if (message.message == WM_QUIT) {
                quit = true;
                break;
            }

            TranslateMessage(&message);
            DispatchMessageW(&message);
        }

        if (quit) {
            break;
        }

        if (!IsWindow(app.hwnd)) {
            break;
        }

        if (IsIconic(app.hwnd) ||
            !IsWindowVisible(app.hwnd)) {
            WaitMessage();
            continue;
        }

        const bool user_interacting =
            IsWindowForeground(app.hwnd) ||
            IsCursorOverWindow(app.hwnd);

        const bool background_busy =
            app.engine.IsActive() ||
            app.capture_target != CaptureTarget::None;

        const ULONGLONG now = GetTickCount64();

        ULONGLONG interval_ms = IDLE_FRAME_INTERVAL_MS;

        if (user_interacting) {
            interval_ms = ACTIVE_FRAME_INTERVAL_MS;
        } else if (background_busy) {
            interval_ms = BUSY_FRAME_INTERVAL_MS;
        }

        const ULONGLONG elapsed =
            (last_render_time == 0)
                ? interval_ms
                : (now - last_render_time);

        if (first_frame_rendered && elapsed < interval_ms) {
            const DWORD wait_ms = static_cast<DWORD>(
                interval_ms - elapsed
            );

            MsgWaitForMultipleObjects(
                0,
                nullptr,
                FALSE,
                wait_ms,
                QS_ALLINPUT
            );

            continue;
        }

        if (!RenderOneFrame(app)) {
            MessageBoxW(
                app.hwnd,
                L"The Direct3D device or presentation chain failed.",
                L"Portable Auto-Clicker",
                MB_OK | MB_ICONERROR
            );

            break;
        }

        first_frame_rendered = true;
        last_render_time = GetTickCount64();
    }
}

// -----------------------------------------------------------------------------
// Entry point
// -----------------------------------------------------------------------------

} // namespace autoclicker_app

int WINAPI wWinMain(
    HINSTANCE instance,
    HINSTANCE,
    PWSTR,
    int show_command
) {
    using namespace autoclicker_app;

    SetProcessDpiAwarenessContext(
        DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
    );

    AppState app;

    app.InitializeConfig();

    if (!RegisterMainWindowClass(instance)) {
        MessageBoxW(
            nullptr,
            L"Could not register the application window class.",
            L"Portable Auto-Clicker",
            MB_OK | MB_ICONERROR
        );

        return 1;
    }

    app.hwnd = CreateMainWindow(instance, app);

    if (app.hwnd == nullptr) {
        UnregisterClassW(WINDOW_CLASS_NAME, instance);

        MessageBoxW(
            nullptr,
            L"Could not create the application window.",
            L"Portable Auto-Clicker",
            MB_OK | MB_ICONERROR
        );

        return 1;
    }

    const UINT window_dpi = GetDpiForWindow(app.hwnd);

    app.dpi_scale = std::max(
        0.75f,
        static_cast<float>(window_dpi) / 96.0f
    );

    if (!g_graphics.Initialize(app.hwnd)) {
        DestroyWindow(app.hwnd);
        UnregisterClassW(WINDOW_CLASS_NAME, instance);

        MessageBoxW(
            nullptr,
            L"Direct3D 11 initialization failed.",
            L"Portable Auto-Clicker",
            MB_OK | MB_ICONERROR
        );

        return 1;
    }

    if (!InitializeImGui(app)) {
        DestroyWindow(app.hwnd);
        UnregisterClassW(WINDOW_CLASS_NAME, instance);

        MessageBoxW(
            nullptr,
            L"Dear ImGui initialization failed.",
            L"Portable Auto-Clicker",
            MB_OK | MB_ICONERROR
        );

        return 1;
    }

    if (!InitializeRuntime(app)) {
        app.Shutdown();

        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();

        DestroyWindow(app.hwnd);
        UnregisterClassW(WINDOW_CLASS_NAME, instance);

        MessageBoxW(
            nullptr,
            L"The click engine worker could not be started.",
            L"Portable Auto-Clicker",
            MB_OK | MB_ICONERROR
        );

        return 1;
    }

    if (show_command == SW_HIDE) {
        show_command = SW_SHOWNORMAL;
    }

    ShowWindow(app.hwnd, show_command);
    UpdateWindow(app.hwnd);
    SetForegroundWindow(app.hwnd);
    SetFocus(app.hwnd);

    RunMessageLoop(app);

    app.Shutdown();

    if (IsWindow(app.hwnd)) {
        DestroyWindow(app.hwnd);
    }

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    g_graphics.ReleaseAll();

    UnregisterClassW(WINDOW_CLASS_NAME, instance);

    return 0;
}
