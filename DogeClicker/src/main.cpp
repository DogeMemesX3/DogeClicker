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
#include <cstddef>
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

constexpr float BASE_WINDOW_WIDTH = 524.0f;
constexpr float BASE_WINDOW_HEIGHT = 680.0f;

constexpr float BASE_FONT_SIZE = 15.5f;
constexpr float HEADER_HEIGHT = 38.0f;

constexpr double MIN_VARIANCE_CPS = 0.0;
constexpr double MAX_VARIANCE_CPS = 10.0;

// Render pacing (ms). UI-only; does NOT affect ClickEngine timing.
constexpr ULONGLONG ACTIVE_FRAME_INTERVAL_MS = 33;  // ~30 FPS max when interacting
constexpr ULONGLONG BUSY_FRAME_INTERVAL_MS = 100;   // 10 FPS when clicking in background
constexpr ULONGLONG IDLE_FRAME_INTERVAL_MS = 500;   // 2 FPS when idle visible

// -----------------------------------------------------------------------------
// Black & green color palette
// -----------------------------------------------------------------------------

constexpr ImVec4 MakeColor(
    float r,
    float g,
    float b,
    float a = 1.0f
) noexcept {
    return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a);
}

constexpr ImVec4 COLOR_WINDOW_BG   = MakeColor(11, 12, 14);
constexpr ImVec4 COLOR_HEADER_BG   = MakeColor(15, 17, 20);
constexpr ImVec4 COLOR_CARD        = MakeColor(20, 22, 26);
constexpr ImVec4 COLOR_CARD_HOVER  = MakeColor(28, 32, 38);
constexpr ImVec4 COLOR_BORDER      = MakeColor(38, 43, 50);
constexpr ImVec4 COLOR_FRAME_BG    = MakeColor(13, 15, 18);
constexpr ImVec4 COLOR_FRAME_HOV   = MakeColor(24, 28, 33);
constexpr ImVec4 COLOR_FRAME_ACT   = MakeColor(30, 36, 42);
constexpr ImVec4 COLOR_TEXT        = MakeColor(230, 234, 238);
constexpr ImVec4 COLOR_TEXT_MUTED  = MakeColor(130, 140, 150);
constexpr ImVec4 COLOR_GREEN       = MakeColor(68, 214, 44);
constexpr ImVec4 COLOR_GREEN_DARK  = MakeColor(32, 115, 22);
constexpr ImVec4 COLOR_GREEN_HOV   = MakeColor(82, 232, 58);
constexpr ImVec4 COLOR_RED         = MakeColor(225, 75, 75);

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
        // Single backbuffer with DXGI_SWAP_EFFECT_DISCARD (BitBlt model) saves
        // one full-size backbuffer in RAM vs BufferCount = 2.
        swap_desc.BufferCount = 1;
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

    // Cached binding names so DrawMainWindow does zero heap allocations and
    // zero Win32 key-name queries per frame.
    std::string cached_trigger_name;
    std::string cached_panic_name;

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

    void RefreshBindingLabels();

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
        RefreshBindingLabels();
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
        RefreshBindingLabels();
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

void AppState::RefreshBindingLabels() {
    const ClickProfile& profile = CurrentProfile();
    cached_trigger_name = TriggerBindingName(profile.trigger);
    cached_panic_name = KeyboardKeyName(profile.panic_key);
}

// -----------------------------------------------------------------------------
// ImGui style and font setup (clean black & green theme)
// -----------------------------------------------------------------------------

void ApplyStyle(float dpi_scale) {
    ImGuiStyle& style = ImGui::GetStyle();

    style = ImGuiStyle{};

    style.WindowRounding = 0.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 3.0f;
    style.TabRounding = 4.0f;

    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;

    style.WindowPadding = ImVec2(0.0f, 0.0f);
    style.FramePadding = ImVec2(8.0f, 4.0f);
    style.ItemSpacing = ImVec2(8.0f, 6.0f);
    style.ItemInnerSpacing = ImVec2(6.0f, 4.0f);

    style.IndentSpacing = 16.0f;
    style.ScrollbarSize = 10.0f;
    style.GrabMinSize = 10.0f;

    style.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    style.ButtonTextAlign = ImVec2(0.5f, 0.5f);
    style.SelectableTextAlign = ImVec2(0.0f, 0.5f);

    style.Colors[ImGuiCol_Text] = COLOR_TEXT;
    style.Colors[ImGuiCol_TextDisabled] = COLOR_TEXT_MUTED;

    style.Colors[ImGuiCol_WindowBg] = COLOR_WINDOW_BG;
    style.Colors[ImGuiCol_ChildBg] = COLOR_CARD;
    style.Colors[ImGuiCol_PopupBg] = MakeColor(17, 19, 23);

    style.Colors[ImGuiCol_Border] = COLOR_BORDER;
    style.Colors[ImGuiCol_BorderShadow] = MakeColor(0, 0, 0, 0);

    style.Colors[ImGuiCol_FrameBg] = COLOR_FRAME_BG;
    style.Colors[ImGuiCol_FrameBgHovered] = COLOR_FRAME_HOV;
    style.Colors[ImGuiCol_FrameBgActive] = COLOR_FRAME_ACT;

    style.Colors[ImGuiCol_TitleBg] = COLOR_HEADER_BG;
    style.Colors[ImGuiCol_TitleBgActive] = COLOR_HEADER_BG;
    style.Colors[ImGuiCol_TitleBgCollapsed] = COLOR_HEADER_BG;

    style.Colors[ImGuiCol_MenuBarBg] = COLOR_HEADER_BG;

    style.Colors[ImGuiCol_ScrollbarBg] = MakeColor(13, 15, 18);
    style.Colors[ImGuiCol_ScrollbarGrab] = MakeColor(55, 62, 70);
    style.Colors[ImGuiCol_ScrollbarGrabHovered] = MakeColor(76, 86, 96);
    style.Colors[ImGuiCol_ScrollbarGrabActive] = COLOR_GREEN_DARK;

    style.Colors[ImGuiCol_CheckMark] = COLOR_GREEN;
    style.Colors[ImGuiCol_SliderGrab] = COLOR_GREEN;
    style.Colors[ImGuiCol_SliderGrabActive] = COLOR_GREEN_HOV;

    style.Colors[ImGuiCol_Button] = MakeColor(28, 32, 38);
    style.Colors[ImGuiCol_ButtonHovered] = MakeColor(42, 50, 58);
    style.Colors[ImGuiCol_ButtonActive] = MakeColor(32, 78, 28);

    style.Colors[ImGuiCol_Header] = MakeColor(30, 36, 42);
    style.Colors[ImGuiCol_HeaderHovered] = MakeColor(42, 52, 48);
    style.Colors[ImGuiCol_HeaderActive] = MakeColor(40, 86, 34);

    style.Colors[ImGuiCol_Separator] = COLOR_BORDER;
    style.Colors[ImGuiCol_SeparatorHovered] = COLOR_GREEN_DARK;
    style.Colors[ImGuiCol_SeparatorActive] = COLOR_GREEN;

    style.Colors[ImGuiCol_ResizeGrip] = MakeColor(0, 0, 0, 0);
    style.Colors[ImGuiCol_ResizeGripHovered] = MakeColor(0, 0, 0, 0);
    style.Colors[ImGuiCol_ResizeGripActive] = MakeColor(0, 0, 0, 0);

    style.Colors[ImGuiCol_TextSelectedBg] = MakeColor(68, 214, 44, 70);
    style.Colors[ImGuiCol_NavHighlight] = COLOR_GREEN;
    style.Colors[ImGuiCol_ModalWindowDimBg] = MakeColor(0, 0, 0, 140);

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
        // 2x1 oversampling + PixelSnapH keeps horizontal text crisp while
        // using half the atlas memory of 2x2.
        font_config.OversampleH = 2;
        font_config.OversampleV = 1;
        font_config.PixelSnapH = true;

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

    // ImGui_ImplDX11_Init() does not upload the font atlas immediately;
    // create device objects first so the GPU texture is built from valid
    // TexPixels data.
    ImGui_ImplDX11_CreateDeviceObjects();

    // Now the GPU texture exists. Free CPU copies of the font atlas and the
    // raw TTF input data. (Freed BEFORE upload this caused garbled text.)
    io.Fonts->ClearTexData();
    io.Fonts->ClearInputData();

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

    // Re-uploaded to GPU; drop CPU copies and raw TTF input again.
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->ClearTexData();
    io.Fonts->ClearInputData();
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
                "Panic key must be a keyboard key. Select again.";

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
// Card layout helper (modern dark card)
// -----------------------------------------------------------------------------

struct CardLayout {
    ImVec2 min;
    ImVec2 max;
    ImVec2 content;
    float inner_width;

    CardLayout(
        const char* title,
        float width,
        float height,
        float dpi,
        bool green_title = false
    ) noexcept {
        min = ImGui::GetCursorScreenPos();
        max = ImVec2(min.x + width, min.y + height);

        ImDrawList* dl = ImGui::GetWindowDrawList();

        dl->AddRectFilled(
            min,
            max,
            ImGui::ColorConvertFloat4ToU32(COLOR_CARD),
            6.0f * dpi
        );
        dl->AddRect(
            min,
            max,
            ImGui::ColorConvertFloat4ToU32(COLOR_BORDER),
            6.0f * dpi,
            0,
            1.0f
        );

        dl->AddText(
            ImVec2(min.x + 12.0f * dpi, min.y + 8.0f * dpi),
            ImGui::ColorConvertFloat4ToU32(
                green_title ? COLOR_GREEN : COLOR_TEXT_MUTED
            ),
            title
        );

        content = ImVec2(
            min.x + 12.0f * dpi,
            min.y + 30.0f * dpi
        );
        inner_width = width - 24.0f * dpi;
    }

    void Advance(float dpi) const noexcept {
        ImGui::SetCursorScreenPos(
            ImVec2(min.x, max.y + 10.0f * dpi)
        );
    }
};

// -----------------------------------------------------------------------------
// Custom mouse selector graphic (clean capsule mouse in dark/green theme)
// -----------------------------------------------------------------------------

void DrawMouseSelector(
    MouseButton& target_button,
    float dpi,
    ImVec2 mouse_center,
    bool& changed
) {
    changed = false;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiIO& io = ImGui::GetIO();

    const float body_w = 64.0f * dpi;
    const float body_h = 92.0f * dpi;
    const float half_w = body_w * 0.5f;
    const float half_h = body_h * 0.5f;
    const float rounding = body_w * 0.48f;

    const ImVec2 min(mouse_center.x - half_w, mouse_center.y - half_h);
    const ImVec2 max(mouse_center.x + half_w, mouse_center.y + half_h);

    const float top_h = body_h * 0.44f;
    const float mid_x = mouse_center.x;

    bool hover_left = false;
    bool hover_mid = false;
    bool hover_right = false;

    const bool mouse_clicked =
        ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        !ImGui::IsAnyItemHovered() &&
        ImGui::IsWindowHovered();

    if (io.MousePos.x >= min.x && io.MousePos.x <= max.x &&
        io.MousePos.y >= min.y && io.MousePos.y <= min.y + top_h) {
        if (std::abs(io.MousePos.x - mid_x) <= 11.0f * dpi &&
            io.MousePos.y <= min.y + top_h * 0.85f) {
            hover_mid = true;
            if (mouse_clicked) {
                target_button = MouseButton::Middle;
                changed = true;
            }
        } else if (io.MousePos.x < mid_x - 3.0f * dpi) {
            hover_left = true;
            if (mouse_clicked) {
                target_button = MouseButton::Left;
                changed = true;
            }
        } else if (io.MousePos.x > mid_x + 3.0f * dpi) {
            hover_right = true;
            if (mouse_clicked) {
                target_button = MouseButton::Right;
                changed = true;
            }
        }
    }

    const ImU32 body_fill   = ImGui::ColorConvertFloat4ToU32(MakeColor(30, 34, 40));
    const ImU32 body_border = ImGui::ColorConvertFloat4ToU32(MakeColor(78, 88, 98));
    const ImU32 divider_col = ImGui::ColorConvertFloat4ToU32(MakeColor(60, 68, 78));

    const ImU32 btn_normal  = ImGui::ColorConvertFloat4ToU32(MakeColor(40, 46, 54));
    const ImU32 btn_hover   = ImGui::ColorConvertFloat4ToU32(MakeColor(50, 58, 68));
    const ImU32 btn_active  = ImGui::ColorConvertFloat4ToU32(MakeColor(36, 118, 26));
    const ImU32 btn_sel     = ImGui::ColorConvertFloat4ToU32(COLOR_GREEN);

    // Body silhouette
    dl->AddRectFilled(min, max, body_fill, rounding);
    dl->AddRect(min, max, body_border, rounding, 0, 1.5f);

    // Clip buttons to silhouette
    dl->PushClipRect(min, max, true);

    // Left button
    ImU32 left_col = btn_normal;
    if (target_button == MouseButton::Left) {
        left_col = btn_active;
    } else if (hover_left) {
        left_col = btn_hover;
    }

    dl->AddRectFilled(
        min,
        ImVec2(mid_x - 2.0f * dpi, min.y + top_h),
        left_col,
        rounding,
        ImDrawFlags_RoundCornersTopLeft
    );

    // Right button
    ImU32 right_col = btn_normal;
    if (target_button == MouseButton::Right) {
        right_col = btn_active;
    } else if (hover_right) {
        right_col = btn_hover;
    }

    dl->AddRectFilled(
        ImVec2(mid_x + 2.0f * dpi, min.y),
        ImVec2(max.x, min.y + top_h),
        right_col,
        rounding,
        ImDrawFlags_RoundCornersTopRight
    );

    // Middle scroll wheel
    ImU32 mid_col = ImGui::ColorConvertFloat4ToU32(MakeColor(64, 72, 82));
    if (target_button == MouseButton::Middle) {
        mid_col = btn_active;
    } else if (hover_mid) {
        mid_col = btn_hover;
    }

    const ImVec2 wheel_min(
        mid_x - 5.0f * dpi,
        min.y + 6.0f * dpi
    );
    const ImVec2 wheel_max(
        mid_x + 5.0f * dpi,
        min.y + top_h - 6.0f * dpi
    );

    dl->AddRectFilled(
        wheel_min,
        wheel_max,
        mid_col,
        4.0f * dpi
    );
    dl->AddRect(
        wheel_min,
        wheel_max,
        divider_col,
        4.0f * dpi,
        0,
        1.0f
    );

    dl->PopClipRect();

    // Divider lines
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

    // Subtle green rim on selected side
    if (target_button == MouseButton::Left) {
        dl->AddRect(
            min,
            ImVec2(mid_x - 2.0f * dpi, min.y + top_h),
            btn_sel,
            rounding,
            ImDrawFlags_RoundCornersTopLeft,
            1.5f
        );
    } else if (target_button == MouseButton::Right) {
        dl->AddRect(
            ImVec2(mid_x + 2.0f * dpi, min.y),
            ImVec2(max.x, min.y + top_h),
            btn_sel,
            rounding,
            ImDrawFlags_RoundCornersTopRight,
            1.5f
        );
    } else if (target_button == MouseButton::Middle) {
        dl->AddRect(
            wheel_min,
            wheel_max,
            btn_sel,
            4.0f * dpi,
            0,
            1.5f
        );
    }
}

// -----------------------------------------------------------------------------
// Window header (clean dark bar with status pill only; no title text)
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

    draw_list->AddLine(
        ImVec2(
            window_position.x,
            window_position.y + header_height
        ),
        ImVec2(
            window_position.x + window_size.x,
            window_position.y + header_height
        ),
        ImGui::ColorConvertFloat4ToU32(COLOR_BORDER),
        1.0f
    );

    // Status pill on left (no title text).
    const bool active = app.engine.IsActive();
    const char* status_label = active ? "ACTIVE" : "IDLE";

    const ImVec2 badge_min(
        window_position.x + 12.0f * dpi,
        window_position.y + 8.0f * dpi
    );
    const ImVec2 badge_max(
        badge_min.x + 78.0f * dpi,
        badge_min.y + 22.0f * dpi
    );

    const ImU32 badge_bg = active
        ? ImGui::ColorConvertFloat4ToU32(MakeColor(22, 60, 20))
        : ImGui::ColorConvertFloat4ToU32(MakeColor(32, 36, 42));

    draw_list->AddRectFilled(
        badge_min,
        badge_max,
        badge_bg,
        11.0f * dpi
    );

    const ImVec2 dot_pos(
        badge_min.x + 11.0f * dpi,
        badge_min.y + 11.0f * dpi
    );

    draw_list->AddCircleFilled(
        dot_pos,
        3.5f * dpi,
        active
            ? ImGui::ColorConvertFloat4ToU32(COLOR_GREEN)
            : ImGui::ColorConvertFloat4ToU32(COLOR_TEXT_MUTED)
    );

    draw_list->AddText(
        ImVec2(
            badge_min.x + 20.0f * dpi,
            badge_min.y + 3.0f * dpi
        ),
        ImGui::ColorConvertFloat4ToU32(
            active ? COLOR_GREEN : COLOR_TEXT_MUTED
        ),
        status_label
    );

    // Drag area from right of badge to min/close buttons.
    const float drag_left = 100.0f * dpi;
    const float buttons_width = 76.0f * dpi;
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

    // Min / Close buttons
    ImGui::SetCursorScreenPos(
        ImVec2(
            window_position.x + window_size.x - 72.0f * dpi,
            window_position.y + 6.0f * dpi
        )
    );

    ImGui::PushStyleVar(
        ImGuiStyleVar_FramePadding,
        ImVec2(6.0f * dpi, 2.0f * dpi)
    );
    ImGui::PushStyleColor(ImGuiCol_Button, MakeColor(24, 28, 33));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, MakeColor(42, 50, 58));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, MakeColor(55, 65, 75));

    if (ImGui::Button("-", ImVec2(28.0f * dpi, 24.0f * dpi))) {
        ShowWindow(app.hwnd, SW_MINIMIZE);
    }

    ImGui::SameLine(0.0f, 4.0f * dpi);

    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, MakeColor(130, 40, 40));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, MakeColor(165, 48, 48));

    if (ImGui::Button("X", ImVec2(28.0f * dpi, 24.0f * dpi))) {
        PostMessageW(app.hwnd, WM_CLOSE, 0, 0);
    }

    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar();
}

// -----------------------------------------------------------------------------
// Main unified dark/green UI
// -----------------------------------------------------------------------------

void DrawMainWindow(AppState& app) {
    const float dpi = app.dpi_scale;
    ImGuiIO& io = ImGui::GetIO();

    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(io.DisplaySize, ImGuiCond_Always);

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

    const float margin_x = 14.0f * dpi;
    const float card_width =
        ImGui::GetWindowSize().x - 2.0f * margin_x;

    ImGui::SetCursorScreenPos(
        ImVec2(
            margin_x,
            HEADER_HEIGHT * dpi + 10.0f * dpi
        )
    );

    ClickProfile& profile = app.CurrentProfile();
    bool engine_changed = false;

    // =========================================================================
    // CARD 1: ACTIVATION
    // =========================================================================
    {
        CardLayout card("ACTIVATION", card_width, 108.0f * dpi, dpi);

        // Row 1: Activation key + SELECT...
        ImGui::SetCursorScreenPos(card.content);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Activation Key");

        const float key_box_x = card.content.x + 120.0f * dpi;
        const float key_box_w = 228.0f * dpi;
        const float select_w = 98.0f * dpi;
        const float select_x = card.max.x - 12.0f * dpi - select_w;

        ImGui::SetCursorScreenPos(
            ImVec2(key_box_x, card.content.y - 2.0f * dpi)
        );

        const bool capturing_trigger =
            app.capture_target == CaptureTarget::Trigger;

        char key_box_text[64]{};
        if (capturing_trigger) {
            std::snprintf(
                key_box_text,
                sizeof(key_box_text),
                "PRESS A KEY..."
            );
        } else {
            std::snprintf(
                key_box_text,
                sizeof(key_box_text),
                "%s",
                app.cached_trigger_name.c_str()
            );
        }

        ImGui::PushStyleColor(ImGuiCol_Button, COLOR_FRAME_BG);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, COLOR_FRAME_HOV);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, COLOR_FRAME_ACT);

        if (ImGui::Button(
                key_box_text,
                ImVec2(key_box_w, 28.0f * dpi)
            )) {
            app.capture_target = CaptureTarget::Trigger;
            app.hooks.SetCaptureMode(true);
        }
        ImGui::PopStyleColor(3);

        ImGui::SetCursorScreenPos(
            ImVec2(select_x, card.content.y - 2.0f * dpi)
        );

        ImGui::PushStyleColor(ImGuiCol_Button, COLOR_GREEN_DARK);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, MakeColor(45, 145, 30));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, MakeColor(25, 90, 18));

        if (ImGui::Button(
                capturing_trigger ? "CANCEL" : "SELECT...",
                ImVec2(select_w, 28.0f * dpi)
            )) {
            if (capturing_trigger) {
                app.capture_target = CaptureTarget::None;
                app.hooks.SetCaptureMode(false);
            } else {
                app.capture_target = CaptureTarget::Trigger;
                app.hooks.SetCaptureMode(true);
            }
        }
        ImGui::PopStyleColor(3);

        // Row 2: Mode + Panic key
        const float row2_y = card.content.y + 38.0f * dpi;

        ImGui::SetCursorScreenPos(
            ImVec2(card.content.x, row2_y)
        );
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Activation Mode");

        ImGui::SetCursorScreenPos(
            ImVec2(key_box_x, row2_y)
        );

        bool hold_mode = profile.trigger_mode == TriggerMode::Hold;
        bool toggle_mode = profile.trigger_mode == TriggerMode::Toggle;

        if (ImGui::RadioButton("Hold", hold_mode)) {
            profile.trigger_mode = TriggerMode::Hold;
            app.ApplyHookSettings();
        }

        ImGui::SameLine(0.0f, 18.0f * dpi);

        if (ImGui::RadioButton("Toggle", toggle_mode)) {
            profile.trigger_mode = TriggerMode::Toggle;
            app.ApplyHookSettings();
        }

        const bool capturing_panic =
            app.capture_target == CaptureTarget::PanicKey;

        char panic_label[80]{};
        if (capturing_panic) {
            std::snprintf(
                panic_label,
                sizeof(panic_label),
                "PRESS KEY..."
            );
        } else {
            std::snprintf(
                panic_label,
                sizeof(panic_label),
                "Panic Key: %s",
                app.cached_panic_name.c_str()
            );
        }

        ImGui::SetCursorScreenPos(
            ImVec2(select_x, row2_y - 2.0f * dpi)
        );

        ImGui::PushStyleColor(ImGuiCol_Button, MakeColor(28, 34, 40));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, MakeColor(44, 54, 62));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, MakeColor(55, 68, 78));

        if (ImGui::Button(
                panic_label,
                ImVec2(select_w, 28.0f * dpi)
            )) {
            if (capturing_panic) {
                app.capture_target = CaptureTarget::None;
                app.hooks.SetCaptureMode(false);
            } else {
                app.capture_target = CaptureTarget::PanicKey;
                app.hooks.SetCaptureMode(true);
            }
        }
        ImGui::PopStyleColor(3);

        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Emergency stop key (default F8). Stops clicking and releases held button."
            );
        }

        card.Advance(dpi);
    }

    // =========================================================================
    // CARD 2: TARGET MOUSE BUTTON
    // =========================================================================
    {
        CardLayout card("TARGET MOUSE BUTTON", card_width, 176.0f * dpi, dpi);

        const float center_x = card.min.x + card_width * 0.5f;
        const float mouse_cy = card.content.y + 80.0f * dpi;
        const ImVec2 mouse_center(center_x, mouse_cy);

        // Top: Middle mouse radio
        {
            const char* mid_label = "Middle Mouse Button (Scroll Wheel)";
            const float text_w = ImGui::CalcTextSize(mid_label).x;
            const float radio_w =
                ImGui::GetFrameHeight() +
                ImGui::GetStyle().ItemInnerSpacing.x;

            ImGui::SetCursorScreenPos(
                ImVec2(
                    center_x - (text_w + radio_w) * 0.5f,
                    card.content.y - 2.0f * dpi
                )
            );

            bool mid_sel =
                profile.target_mouse_button == MouseButton::Middle;

            if (ImGui::RadioButton(mid_label, mid_sel)) {
                profile.target_mouse_button = MouseButton::Middle;
                engine_changed = true;
            }
        }

        // Left: Left mouse radio
        {
            ImGui::SetCursorScreenPos(
                ImVec2(
                    card.content.x + 4.0f * dpi,
                    mouse_cy - 12.0f * dpi
                )
            );

            bool left_sel =
                profile.target_mouse_button == MouseButton::Left;

            if (ImGui::RadioButton("Left Mouse Button", left_sel)) {
                profile.target_mouse_button = MouseButton::Left;
                engine_changed = true;
            }
        }

        // Right: Right mouse radio
        {
            ImGui::SetCursorScreenPos(
                ImVec2(
                    card.max.x - 162.0f * dpi,
                    mouse_cy - 12.0f * dpi
                )
            );

            bool right_sel =
                profile.target_mouse_button == MouseButton::Right;

            if (ImGui::RadioButton("Right Mouse Button", right_sel)) {
                profile.target_mouse_button = MouseButton::Right;
                engine_changed = true;
            }
        }

        // Center mouse graphic
        {
            MouseButton selected = profile.target_mouse_button;
            bool mouse_clicked = false;

            DrawMouseSelector(
                selected,
                dpi,
                mouse_center,
                mouse_clicked
            );

            if (mouse_clicked &&
                selected != profile.target_mouse_button) {
                profile.target_mouse_button = selected;
                engine_changed = true;
            }
        }

        card.Advance(dpi);
    }

    // =========================================================================
    // CARD 3: CLICK RATE
    // =========================================================================
    {
        CardLayout card("CLICK RATE", card_width, 136.0f * dpi, dpi);

        const float input_x = card.content.x + 104.0f * dpi;
        const float input_w = 92.0f * dpi;
        const float step_w = 24.0f * dpi;
        const float minus_x = input_x + input_w + 6.0f * dpi;
        const float plus_x = minus_x + step_w + 4.0f * dpi;
        const float suffix_x = plus_x + step_w + 10.0f * dpi;

        // Row 1: Target CPS
        ImGui::SetCursorScreenPos(card.content);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Target CPS");

        double target_cps = profile.target_cps;

        ImGui::SetCursorScreenPos(
            ImVec2(input_x, card.content.y - 2.0f * dpi)
        );
        ImGui::SetNextItemWidth(input_w);

        if (ImGui::InputDouble(
                "##target_cps",
                &target_cps,
                0.0,
                0.0,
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

        // Minus / Plus buttons
        ImGui::SetCursorScreenPos(
            ImVec2(minus_x, card.content.y - 2.0f * dpi)
        );
        if (ImGui::Button("-##cps_minus", ImVec2(step_w, 28.0f * dpi))) {
            profile.target_cps = std::clamp(
                profile.target_cps - 0.5,
                1.0,
                200.0
            );
            engine_changed = true;
        }

        ImGui::SetCursorScreenPos(
            ImVec2(plus_x, card.content.y - 2.0f * dpi)
        );
        if (ImGui::Button("+##cps_plus", ImVec2(step_w, 28.0f * dpi))) {
            profile.target_cps = std::clamp(
                profile.target_cps + 0.5,
                1.0,
                200.0
            );
            engine_changed = true;
        }

        ImGui::SetCursorScreenPos(
            ImVec2(suffix_x, card.content.y)
        );
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Clicks per second (1 - 200)");

        // Row 2: Click Duty Cycle
        const float row2_y = card.content.y + 36.0f * dpi;

        ImGui::SetCursorScreenPos(
            ImVec2(card.content.x, row2_y)
        );
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Click Duty Cycle");

        double duty = profile.click_duty_cycle;

        ImGui::SetCursorScreenPos(
            ImVec2(input_x, row2_y - 2.0f * dpi)
        );
        ImGui::SetNextItemWidth(input_w);

        if (ImGui::InputDouble(
                "##click_duty_cycle",
                &duty,
                0.0,
                0.0,
                "%.1f",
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

        ImGui::SetCursorScreenPos(
            ImVec2(minus_x, row2_y - 2.0f * dpi)
        );
        if (ImGui::Button("-##duty_minus", ImVec2(step_w, 28.0f * dpi))) {
            profile.click_duty_cycle = std::clamp(
                profile.click_duty_cycle - 1.0,
                0.0,
                95.0
            );
            engine_changed = true;
        }

        ImGui::SetCursorScreenPos(
            ImVec2(plus_x, row2_y - 2.0f * dpi)
        );
        if (ImGui::Button("+##duty_plus", ImVec2(step_w, 28.0f * dpi))) {
            profile.click_duty_cycle = std::clamp(
                profile.click_duty_cycle + 1.0,
                0.0,
                95.0
            );
            engine_changed = true;
        }

        ImGui::SetCursorScreenPos(
            ImVec2(suffix_x, row2_y)
        );
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%  (0 - 95)");

        // Row 3: Click / Wait summary + live bar
        const double cps = std::clamp(profile.target_cps, 1.0, 200.0);
        const double period_ms = 1000.0 / cps;
        const double requested_hold_ms =
            period_ms * std::clamp(profile.click_duty_cycle, 0.0, 95.0) / 100.0;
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
        const float row3_y = card.content.y + 72.0f * dpi;

        ImGui::SetCursorScreenPos(
            ImVec2(
                card.max.x - 12.0f * dpi - summary_w,
                row3_y
            )
        );
        ImGui::TextColored(COLOR_GREEN, "%s", summary);

        // Thin hold/release bar inside card
        const float bar_y = row3_y + 20.0f * dpi;
        const float bar_x = card.content.x;
        const float bar_w = card.inner_width;
        const float bar_h = 6.0f * dpi;
        const float hold_ratio = static_cast<float>(
            std::clamp(hold_ms / period_ms, 0.0, 0.95)
        );

        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(
            ImVec2(bar_x, bar_y),
            ImVec2(bar_x + bar_w, bar_y + bar_h),
            ImGui::ColorConvertFloat4ToU32(MakeColor(34, 38, 44)),
            bar_h * 0.5f
        );

        if (hold_ratio > 0.0f) {
            dl->AddRectFilled(
                ImVec2(bar_x, bar_y),
                ImVec2(bar_x + bar_w * hold_ratio, bar_y + bar_h),
                ImGui::ColorConvertFloat4ToU32(COLOR_GREEN),
                bar_h * 0.5f
            );
        }

        card.Advance(dpi);
    }

    // =========================================================================
    // CARD 4: PROFILES & OPTIONS
    // =========================================================================
    {
        CardLayout card("PROFILES & OPTIONS", card_width, 118.0f * dpi, dpi);

        const float combo_x = card.content.x + 76.0f * dpi;
        const float combo_w = 186.0f * dpi;
        const float save_x = combo_x + combo_w + 8.0f * dpi;
        const float btn_w = 68.0f * dpi;
        const float del_x = save_x + btn_w + 6.0f * dpi;

        // Row 1: Profile + Save + Delete
        ImGui::SetCursorScreenPos(card.content);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Profile");

        ImGui::SetCursorScreenPos(
            ImVec2(combo_x, card.content.y - 2.0f * dpi)
        );
        ImGui::SetNextItemWidth(combo_w);

        if (ImGui::BeginCombo(
                "##profile_selector",
                profile.name.c_str()
            )) {
            for (std::size_t i = 0; i < app.config.profiles.size(); ++i) {
                const bool selected = i == app.selected_profile_index;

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

        ImGui::SetCursorScreenPos(
            ImVec2(save_x, card.content.y - 2.0f * dpi)
        );
        if (ImGui::Button("Save", ImVec2(btn_w, 28.0f * dpi))) {
            app.SaveConfig();
        }

        ImGui::SetCursorScreenPos(
            ImVec2(del_x, card.content.y - 2.0f * dpi)
        );

        const bool can_delete = app.config.profiles.size() > 1;
        if (!can_delete) {
            ImGui::BeginDisabled();
        }

        if (ImGui::Button("Delete", ImVec2(btn_w, 28.0f * dpi))) {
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

        // Row 2: New profile + Create + Always on Top
        const float row2_y = card.content.y + 36.0f * dpi;

        ImGui::SetCursorScreenPos(
            ImVec2(card.content.x, row2_y)
        );
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("New profile");

        ImGui::SetCursorScreenPos(
            ImVec2(combo_x, row2_y - 2.0f * dpi)
        );
        ImGui::SetNextItemWidth(combo_w);
        ImGui::InputText(
            "##new_profile_name",
            app.new_profile_name.data(),
            app.new_profile_name.size()
        );

        ImGui::SetCursorScreenPos(
            ImVec2(save_x, row2_y - 2.0f * dpi)
        );
        if (ImGui::Button("Create", ImVec2(btn_w, 28.0f * dpi))) {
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

        // Always on Top
        {
            bool always_on_top = profile.always_on_top;
            ImGui::SetCursorScreenPos(
                ImVec2(del_x + 4.0f * dpi, row2_y)
            );
            if (ImGui::Checkbox("Always on Top", &always_on_top)) {
                profile.always_on_top = always_on_top;
                app.ApplyAlwaysOnTop();
            }
        }

        // Row 3: Only show notice if non-empty; otherwise quiet hint.
        ImGui::SetCursorScreenPos(
            ImVec2(card.content.x, card.content.y + 68.0f * dpi)
        );
        if (!app.notice.empty()) {
            ImGui::TextColored(COLOR_GREEN, "%s", app.notice.c_str());
        } else {
            ImGui::TextDisabled("config.ini is saved beside the executable");
        }

        card.Advance(dpi);
    }

    if (engine_changed) {
        app.ApplyEngineSettings();
    }

    // =========================================================================
    // Footer bar
    // =========================================================================
    {
        const float footer_y =
            io.DisplaySize.y - 42.0f * dpi;
        const float btn_w = 102.0f * dpi;
        const float btn_h = 28.0f * dpi;

        ImGui::SetCursorPos(
            ImVec2(
                io.DisplaySize.x - margin_x - btn_w * 2.0f - 8.0f * dpi,
                footer_y
            )
        );

        // 3 colors pushed for SAVE
        ImGui::PushStyleColor(ImGuiCol_Button, COLOR_GREEN_DARK);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, MakeColor(45, 145, 30));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, MakeColor(25, 95, 18));

        if (ImGui::Button("SAVE", ImVec2(btn_w, btn_h))) {
            app.SaveConfig();
        }

        ImGui::SameLine(0.0f, 8.0f * dpi);

        // 3 more colors pushed for EXIT (total 6)
        ImGui::PushStyleColor(ImGuiCol_Button, MakeColor(34, 38, 44));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, MakeColor(50, 58, 66));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, MakeColor(65, 75, 85));

        if (ImGui::Button("EXIT", ImVec2(btn_w, btn_h))) {
            PostMessageW(app.hwnd, WM_CLOSE, 0, 0);
        }

        // Pop all 6 colors
        ImGui::PopStyleColor(6);

        // Status text bottom left
        ImGui::SetCursorPos(
            ImVec2(margin_x, footer_y + 6.0f * dpi)
        );

        const bool active = app.engine.IsActive();
        if (!app.hooks_ready) {
            ImGui::TextColored(
                COLOR_RED,
                "Status: HOTKEYS OFFLINE"
            );
        } else if (active) {
            ImGui::TextColored(COLOR_GREEN, "Status: ACTIVE");
        } else {
            ImGui::TextDisabled("Status: IDLE");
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
        11.0f / 255.0f,
        12.0f / 255.0f,
        14.0f / 255.0f,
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
