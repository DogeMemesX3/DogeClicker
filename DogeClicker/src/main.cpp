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
constexpr wchar_t WINDOW_TITLE[] = L"Portable Auto-Clicker";

constexpr float BASE_WINDOW_WIDTH = 460.0f;
constexpr float BASE_WINDOW_HEIGHT = 390.0f;

constexpr float BASE_FONT_SIZE = 17.0f;
constexpr float HEADER_HEIGHT = 42.0f;

constexpr double MIN_VARIANCE_CPS = 0.0;
constexpr double MAX_VARIANCE_CPS = 10.0;

// -----------------------------------------------------------------------------
// Color helpers
// -----------------------------------------------------------------------------

constexpr ImVec4 Color(
    float r,
    float g,
    float b,
    float a = 1.0f
) noexcept {
    return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a);
}

constexpr ImVec4 COLOR_BACKGROUND = Color(11, 12, 14);
constexpr ImVec4 COLOR_CARD = Color(20, 22, 25);
constexpr ImVec4 COLOR_CARD_HOVER = Color(27, 30, 34);
constexpr ImVec4 COLOR_BORDER = Color(36, 40, 46);
constexpr ImVec4 COLOR_TEXT = Color(224, 228, 232);
constexpr ImVec4 COLOR_TEXT_MUTED = Color(135, 143, 151);
constexpr ImVec4 COLOR_GREEN = Color(68, 214, 44);
constexpr ImVec4 COLOR_GREEN_DARK = Color(35, 125, 24);
constexpr ImVec4 COLOR_RED = Color(225, 75, 75);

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

        UINT creation_flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;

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

        // Fall back to WARP if a hardware D3D11 device is unavailable.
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
        if (swap_chain == nullptr ||
            width == 0 ||
            height == 0) {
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

        // The UI exposes absolute CPS variance from 0 to 10 CPS.
        // Normalize existing values before they are displayed.
        for (ClickProfile& profile : config.profiles) {
            profile.target_cps = std::clamp(
                std::isfinite(profile.target_cps)
                    ? profile.target_cps
                    : 12.0,
                1.0,
                200.0
            );

            profile.cps_variance = std::clamp(
                std::isfinite(profile.cps_variance)
                    ? profile.cps_variance
                    : 0.0,
                MIN_VARIANCE_CPS,
                MAX_VARIANCE_CPS
            );

            profile.click_duty_cycle = std::clamp(
                std::isfinite(profile.click_duty_cycle)
                    ? profile.click_duty_cycle
                    : 50.0,
                5.0,
                95.0
            );

            profile.min_hold_floor_ms = std::clamp(
                std::isfinite(profile.min_hold_floor_ms)
                    ? profile.min_hold_floor_ms
                    : 4.0,
                0.5,
                40.0
            );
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

        // The existing ClickEngine interprets cps_variance as a percentage
        // of target CPS. Convert the UI's absolute CPS variance into that
        // representation. The engine itself safely caps this at 100%.
        const double target = std::clamp(
            std::isfinite(profile.target_cps)
                ? profile.target_cps
                : 12.0,
            1.0,
            200.0
        );

        const double absolute_variance = std::clamp(
            std::isfinite(profile.cps_variance)
                ? profile.cps_variance
                : 0.0,
            MIN_VARIANCE_CPS,
            MAX_VARIANCE_CPS
        );

        settings.cps_variance = std::clamp(
            (absolute_variance / target) * 100.0,
            0.0,
            100.0
        );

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

        // Stop accepting physical trigger events before stopping the engine.
        hooks.Stop();

        // Shutdown releases any injected mouse button that is still down.
        engine.Shutdown();

        // Persist the final profile state after the workers have stopped.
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
            return "Left Mouse";

        case 2:
            return "Right Mouse";

        case 3:
            return "Middle Mouse";

        case 4:
            return "Mouse 4 (X1)";

        case 5:
            return "Mouse 5 (X2)";

        default:
            return "Unknown Mouse Button";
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
            return "Left Shift";

        case VK_RSHIFT:
            return "Right Shift";

        case VK_SHIFT:
            return "Shift";

        case VK_LCONTROL:
            return "Left Ctrl";

        case VK_RCONTROL:
            return "Right Ctrl";

        case VK_CONTROL:
            return "Ctrl";

        case VK_LMENU:
            return "Left Alt";

        case VK_RMENU:
            return "Right Alt";

        case VK_MENU:
            return "Alt";

        case VK_LWIN:
            return "Left Windows";

        case VK_RWIN:
            return "Right Windows";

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
            return "Page Up";

        case VK_NEXT:
            return "Page Down";

        case VK_UP:
            return "Up";

        case VK_DOWN:
            return "Down";

        case VK_LEFT:
            return "Left";

        case VK_RIGHT:
            return "Right";

        case VK_CAPITAL:
            return "Caps Lock";

        case VK_NUMLOCK:
            return "Num Lock";

        case VK_SCROLL:
            return "Scroll Lock";

        case VK_SNAPSHOT:
            return "Print Screen";

        case VK_PAUSE:
            return "Pause";

        case VK_OEM_1:
            return "Semicolon";

        case VK_OEM_PLUS:
            return "Equals";

        case VK_OEM_COMMA:
            return "Comma";

        case VK_OEM_MINUS:
            return "Minus";

        case VK_OEM_PERIOD:
            return "Period";

        case VK_OEM_2:
            return "Slash";

        case VK_OEM_3:
            return "Backtick";

        case VK_OEM_4:
            return "Left Bracket";

        case VK_OEM_5:
            return "Backslash";

        case VK_OEM_6:
            return "Right Bracket";

        case VK_OEM_7:
            return "Quote";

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
// ImGui style and font setup
// -----------------------------------------------------------------------------

void ApplyStyle(float dpi_scale) {
    ImGuiStyle& style = ImGui::GetStyle();

    style = ImGuiStyle{};

    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 3.0f;
    style.TabRounding = 4.0f;

    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;

    style.WindowPadding = ImVec2(0.0f, 0.0f);
    style.FramePadding = ImVec2(9.0f, 5.0f);
    style.ItemSpacing = ImVec2(8.0f, 7.0f);
    style.ItemInnerSpacing = ImVec2(6.0f, 5.0f);

    style.IndentSpacing = 18.0f;
    style.ScrollbarSize = 10.0f;
    style.GrabMinSize = 10.0f;

    style.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    style.ButtonTextAlign = ImVec2(0.5f, 0.5f);
    style.SelectableTextAlign = ImVec2(0.0f, 0.5f);

    style.Colors[ImGuiCol_Text] = COLOR_TEXT;
    style.Colors[ImGuiCol_TextDisabled] = COLOR_TEXT_MUTED;

    style.Colors[ImGuiCol_WindowBg] = COLOR_BACKGROUND;
    style.Colors[ImGuiCol_ChildBg] = COLOR_CARD;
    style.Colors[ImGuiCol_PopupBg] = Color(17, 19, 22);

    style.Colors[ImGuiCol_Border] = COLOR_BORDER;
    style.Colors[ImGuiCol_BorderShadow] = Color(0, 0, 0, 0);

    style.Colors[ImGuiCol_FrameBg] = Color(26, 29, 33);
    style.Colors[ImGuiCol_FrameBgHovered] = Color(36, 42, 47);
    style.Colors[ImGuiCol_FrameBgActive] = Color(43, 49, 54);

    style.Colors[ImGuiCol_TitleBg] = Color(15, 17, 19);
    style.Colors[ImGuiCol_TitleBgActive] = Color(15, 17, 19);
    style.Colors[ImGuiCol_TitleBgCollapsed] = Color(15, 17, 19);

    style.Colors[ImGuiCol_MenuBarBg] = COLOR_CARD;

    style.Colors[ImGuiCol_ScrollbarBg] = Color(13, 15, 17);
    style.Colors[ImGuiCol_ScrollbarGrab] = Color(55, 61, 67);
    style.Colors[ImGuiCol_ScrollbarGrabHovered] = Color(76, 84, 92);
    style.Colors[ImGuiCol_ScrollbarGrabActive] = COLOR_GREEN_DARK;

    style.Colors[ImGuiCol_CheckMark] = COLOR_GREEN;
    style.Colors[ImGuiCol_SliderGrab] = COLOR_GREEN;
    style.Colors[ImGuiCol_SliderGrabActive] = Color(92, 235, 65);

    style.Colors[ImGuiCol_Button] = Color(28, 32, 36);
    style.Colors[ImGuiCol_ButtonHovered] = Color(42, 48, 53);
    style.Colors[ImGuiCol_ButtonActive] = Color(48, 58, 50);

    style.Colors[ImGuiCol_Header] = Color(32, 37, 41);
    style.Colors[ImGuiCol_HeaderHovered] = Color(43, 49, 54);
    style.Colors[ImGuiCol_HeaderActive] = Color(47, 61, 45);

    style.Colors[ImGuiCol_Separator] = COLOR_BORDER;
    style.Colors[ImGuiCol_SeparatorHovered] = COLOR_GREEN_DARK;
    style.Colors[ImGuiCol_SeparatorActive] = COLOR_GREEN;

    style.Colors[ImGuiCol_ResizeGrip] = Color(68, 214, 44, 90);
    style.Colors[ImGuiCol_ResizeGripHovered] = COLOR_GREEN;
    style.Colors[ImGuiCol_ResizeGripActive] = Color(100, 240, 75);

    style.Colors[ImGuiCol_Tab] = Color(22, 25, 28);
    style.Colors[ImGuiCol_TabHovered] = Color(39, 47, 39);
    style.Colors[ImGuiCol_TabSelected] = Color(30, 39, 29);
    style.Colors[ImGuiCol_TabDimmed] = Color(17, 19, 21);
    style.Colors[ImGuiCol_TabDimmedSelected] = Color(26, 31, 26);

    style.Colors[ImGuiCol_PlotLines] = Color(120, 130, 140);
    style.Colors[ImGuiCol_PlotLinesHovered] = COLOR_GREEN;
    style.Colors[ImGuiCol_PlotHistogram] = COLOR_GREEN;
    style.Colors[ImGuiCol_PlotHistogramHovered] = Color(120, 240, 90);

    style.Colors[ImGuiCol_TableHeaderBg] = Color(24, 28, 31);
    style.Colors[ImGuiCol_TableBorderStrong] = COLOR_BORDER;
    style.Colors[ImGuiCol_TableBorderLight] = Color(32, 36, 41);
    style.Colors[ImGuiCol_TableRowBg] = Color(0, 0, 0, 0);
    style.Colors[ImGuiCol_TableRowBgAlt] = Color(255, 255, 255, 3);

    style.Colors[ImGuiCol_TextSelectedBg] = Color(68, 214, 44, 65);
    style.Colors[ImGuiCol_NavHighlight] = COLOR_GREEN;
    style.Colors[ImGuiCol_NavWindowingHighlight] = Color(255, 255, 255, 150);
    style.Colors[ImGuiCol_NavWindowingDimBg] = Color(0, 0, 0, 120);
    style.Colors[ImGuiCol_ModalWindowDimBg] = Color(0, 0, 0, 150);

    style.ScaleAllSizes(std::max(0.75f, dpi_scale));
}

void BuildFontAtlas(float dpi_scale) {
    ImGuiIO& io = ImGui::GetIO();

    io.Fonts->Clear();

    const float font_size = BASE_FONT_SIZE * dpi_scale;

    ImFont* selected_font = nullptr;

    // Load the native Windows Segoe UI font when the standard font file
    // is available. The path is deliberately local and no download occurs.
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

    // Dear ImGui's built-in font is the safe fallback.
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
            "Trigger bound to " + TriggerBindingName(captured) + ".";

        app.capture_target = CaptureTarget::None;
        return;
    }

    if (app.capture_target == CaptureTarget::PanicKey) {
        if (captured.type != TriggerType::Keyboard) {
            app.notice =
                "The panic shortcut must be a keyboard key. Bind it again.";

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
// Custom controls
// -----------------------------------------------------------------------------

void DrawStatusBadge(bool active, float dpi_scale) {
    const ImVec2 position = ImGui::GetCursorScreenPos();

    const float height = 23.0f * dpi_scale;
    const float width = 91.0f * dpi_scale;

    ImDrawList* draw_list = ImGui::GetWindowDrawList();

    const ImVec2 minimum = position;
    const ImVec2 maximum(
        position.x + width,
        position.y + height
    );

    const ImVec4 background = active
        ? Color(23, 49, 20)
        : Color(38, 41, 45);

    const ImU32 background_color =
        ImGui::ColorConvertFloat4ToU32(background);

    const ImVec4 accent = active
        ? COLOR_GREEN
        : COLOR_TEXT_MUTED;

    draw_list->AddRectFilled(
        minimum,
        maximum,
        background_color,
        5.0f * dpi_scale
    );

    const ImVec2 indicator(
        minimum.x + 13.0f * dpi_scale,
        minimum.y + height * 0.5f
    );

    if (active) {
        // Two simple flat circles create a restrained status glow.
        // No blur shader or continuous animation is used.
        draw_list->AddCircleFilled(
            indicator,
            6.0f * dpi_scale,
            IM_COL32(68, 214, 44, 35)
        );

        draw_list->AddCircleFilled(
            indicator,
            3.2f * dpi_scale,
            IM_COL32(68, 214, 44, 255)
        );
    } else {
        draw_list->AddCircleFilled(
            indicator,
            3.2f * dpi_scale,
            IM_COL32(130, 138, 146, 255)
        );
    }

    const char* label = active ? "ACTIVE" : "IDLE";

    const ImVec2 text_size = ImGui::CalcTextSize(label);

    draw_list->AddText(
        ImVec2(
            indicator.x + 11.0f * dpi_scale,
            minimum.y + (height - text_size.y) * 0.5f
        ),
        ImGui::ColorConvertFloat4ToU32(accent),
        label
    );

    ImGui::Dummy(ImVec2(width, height));
}

void DrawTimingBar(
    const ClickProfile& profile,
    float dpi_scale
) {
    const double cps = std::clamp(
        profile.target_cps,
        1.0,
        200.0
    );

    const double period_ms = 1000.0 / cps;

    const double requested_hold_ms =
        period_ms *
        std::clamp(profile.click_duty_cycle, 5.0, 95.0) /
        100.0;

    const double hold_floor_ms = std::clamp(
        profile.min_hold_floor_ms,
        0.5,
        40.0
    );

    const double hold_ms = std::clamp(
        (std::max)(requested_hold_ms, hold_floor_ms),
        0.001,
        period_ms * 0.95
    );

    const double release_ms = (std::max)(0.0, period_ms - hold_ms);

    const float hold_ratio = static_cast<float>(
        std::clamp(hold_ms / period_ms, 0.0, 0.95)
    );

    const float dpi = std::max(0.75f, dpi_scale);

    ImGui::Dummy(ImVec2(0.0f, 2.0f * dpi));

    ImGui::TextDisabled("LIVE CLICK CYCLE");
    ImGui::SameLine();

    char period_label[64]{};

    std::snprintf(
        period_label,
        sizeof(period_label),
        "%.2f ms total",
        period_ms
    );

    const float label_width = ImGui::CalcTextSize(period_label).x;

    ImGui::SetCursorPosX(
        ImGui::GetCursorPosX() +
        ImGui::GetContentRegionAvail().x -
        label_width
    );

    ImGui::TextDisabled("%s", period_label);

    const ImVec2 bar_position = ImGui::GetCursorScreenPos();

    const float bar_width = ImGui::GetContentRegionAvail().x;
    const float bar_height = 15.0f * dpi;

    const float hold_width = bar_width * hold_ratio;

    ImDrawList* draw_list = ImGui::GetWindowDrawList();

    draw_list->AddRectFilled(
        bar_position,
        ImVec2(
            bar_position.x + bar_width,
            bar_position.y + bar_height
        ),
        IM_COL32(35, 40, 46, 255),
        4.0f * dpi
    );

    if (hold_width > 0.0f) {
        draw_list->AddRectFilled(
            bar_position,
            ImVec2(
                bar_position.x + hold_width,
                bar_position.y + bar_height
            ),
            IM_COL32(68, 214, 44, 255),
            4.0f * dpi
        );
    }

    draw_list->AddRect(
        bar_position,
        ImVec2(
            bar_position.x + bar_width,
            bar_position.y + bar_height
        ),
        IM_COL32(55, 61, 67, 255),
        4.0f * dpi
    );

    ImGui::Dummy(
        ImVec2(
            bar_width,
            bar_height + 3.0f * dpi
        )
    );

    ImGui::TextColored(
        COLOR_GREEN,
        "HOLD  %.2f ms",
        hold_ms
    );

    ImGui::SameLine();

    ImGui::TextColored(
        COLOR_TEXT_MUTED,
        "RELEASE  %.2f ms",
        release_ms
    );
}

// -----------------------------------------------------------------------------
// Header and window movement
// -----------------------------------------------------------------------------

void DrawWindowHeader(AppState& app) {
    const float dpi = app.dpi_scale;

    const ImVec2 window_position = ImGui::GetWindowPos();
    const ImVec2 window_size = ImGui::GetWindowSize();

    const float header_height = HEADER_HEIGHT * dpi;

    ImDrawList* draw_list = ImGui::GetWindowDrawList();

    draw_list->AddRectFilled(
        window_position,
        ImVec2(
            window_position.x + window_size.x,
            window_position.y + header_height
        ),
        IM_COL32(15, 17, 19, 255),
        6.0f * dpi,
        ImDrawFlags_RoundCornersTop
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
        IM_COL32(36, 40, 46, 255),
        1.0f
    );

    ImGui::SetCursorScreenPos(
        ImVec2(
            window_position.x + 15.0f * dpi,
            window_position.y + 12.0f * dpi
        )
    );

    ImGui::TextColored(COLOR_GREEN, "///");

    ImGui::SameLine(0.0f, 8.0f * dpi);

    ImGui::TextUnformatted("PORTABLE CLICKER");

    // The middle header region acts as the drag surface. Buttons occupy
    // separate regions so dragging cannot accidentally close the window.
    const float drag_left = 145.0f * dpi;
    const float button_region = 83.0f * dpi;

    const float drag_width =
        (std::max)(
            20.0f * dpi,
            window_size.x - drag_left - button_region
        );

    ImGui::SetCursorScreenPos(
        ImVec2(
            window_position.x + drag_left,
            window_position.y + 5.0f * dpi
        )
    );

    ImGui::InvisibleButton(
        "##header_drag",
        ImVec2(drag_width, 31.0f * dpi)
    );

    if (ImGui::IsItemActivated()) {
        POINT cursor{};

        if (GetCursorPos(&cursor)) {
            RECT window_rect{};

            if (GetWindowRect(app.hwnd, &window_rect)) {
                app.drag_offset_x =
                    cursor.x - window_rect.left;

                app.drag_offset_y =
                    cursor.y - window_rect.top;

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

    ImGui::SetCursorScreenPos(
        ImVec2(
            window_position.x + window_size.x - 77.0f * dpi,
            window_position.y + 7.0f * dpi
        )
    );

    ImGui::PushStyleVar(
        ImGuiStyleVar_FramePadding,
        ImVec2(7.0f * dpi, 3.0f * dpi)
    );

    ImGui::PushStyleColor(
        ImGuiCol_Button,
        Color(25, 28, 31)
    );

    ImGui::PushStyleColor(
        ImGuiCol_ButtonHovered,
        Color(48, 54, 59)
    );

    ImGui::PushStyleColor(
        ImGuiCol_ButtonActive,
        Color(60, 68, 73)
    );

    if (ImGui::Button("—", ImVec2(29.0f * dpi, 25.0f * dpi))) {
        ShowWindow(app.hwnd, SW_MINIMIZE);
    }

    ImGui::SameLine(0.0f, 5.0f * dpi);

    ImGui::PushStyleColor(
        ImGuiCol_ButtonHovered,
        Color(105, 35, 35)
    );

    ImGui::PushStyleColor(
        ImGuiCol_ButtonActive,
        Color(150, 42, 42)
    );

    if (ImGui::Button("X", ImVec2(29.0f * dpi, 25.0f * dpi))) {
        PostMessageW(app.hwnd, WM_CLOSE, 0, 0);
    }

    ImGui::PopStyleColor(2);
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar();
}

// -----------------------------------------------------------------------------
// Clicker tab
// -----------------------------------------------------------------------------

void DrawClickerTab(AppState& app) {
    ClickProfile& profile = app.CurrentProfile();

    const float dpi = app.dpi_scale;

    ImGui::SetCursorPosY(
        ImGui::GetCursorPosY() + 2.0f * dpi
    );

    ImGui::TextDisabled("ENGINE STATUS");

    ImGui::SameLine();

    DrawStatusBadge(
        app.engine.IsActive(),
        dpi
    );

    if (!app.hooks_ready) {
        ImGui::SameLine();

        ImGui::TextColored(
            COLOR_RED,
            "HOTKEYS OFFLINE"
        );
    }

    ImGui::SetCursorPosY(
        ImGui::GetCursorPosY() + 1.0f * dpi
    );

    bool engine_settings_changed = false;

    float target_cps = static_cast<float>(profile.target_cps);

    ImGui::SetNextItemWidth(-1.0f);

    if (ImGui::SliderFloat(
            "Target CPS",
            &target_cps,
            1.0f,
            200.0f,
            "%.1f CPS"
        )) {
        profile.target_cps = target_cps;
        engine_settings_changed = true;
    }

    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Target click rate. Ctrl+Click the slider to enter a decimal value."
        );
    }

    float variance = static_cast<float>(profile.cps_variance);

    ImGui::SetNextItemWidth(-1.0f);

    if (ImGui::SliderFloat(
            "Randomization Variance",
            &variance,
            0.0f,
            10.0f,
            "+/- %.1f CPS"
        )) {
        profile.cps_variance = variance;
        engine_settings_changed = true;
    }

    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Requested absolute CPS variance. The existing engine caps "
            "relative variance at 100%% of the target CPS."
        );
    }

    float duty = static_cast<float>(profile.click_duty_cycle);

    ImGui::SetNextItemWidth(-1.0f);

    if (ImGui::SliderFloat(
            "Click Duty Cycle",
            &duty,
            5.0f,
            95.0f,
            "%.0f%%"
        )) {
        profile.click_duty_cycle = duty;
        engine_settings_changed = true;
    }

    float minimum_hold =
        static_cast<float>(profile.min_hold_floor_ms);

    ImGui::SetNextItemWidth(-1.0f);

    if (ImGui::SliderFloat(
            "Min Hold Floor",
            &minimum_hold,
            0.5f,
            40.0f,
            "%.1f ms"
        )) {
        profile.min_hold_floor_ms = minimum_hold;
        engine_settings_changed = true;
    }

    int mouse_button =
        static_cast<int>(profile.target_mouse_button);

    constexpr const char* mouse_button_names[]{
        "Left",
        "Right",
        "Middle"
    };

    ImGui::SetNextItemWidth(-1.0f);

    if (ImGui::Combo(
            "Target Mouse Button",
            &mouse_button,
            mouse_button_names,
            IM_ARRAYSIZE(mouse_button_names)
        )) {
        if (mouse_button == static_cast<int>(MouseButton::Right)) {
            profile.target_mouse_button = MouseButton::Right;
        } else if (mouse_button ==
                   static_cast<int>(MouseButton::Middle)) {
            profile.target_mouse_button = MouseButton::Middle;
        } else {
            profile.target_mouse_button = MouseButton::Left;
        }

        engine_settings_changed = true;
    }

    if (engine_settings_changed) {
        app.ApplyEngineSettings();
    }

    ImGui::Separator();

    DrawTimingBar(profile, dpi);
}

// -----------------------------------------------------------------------------
// Keybinds tab
// -----------------------------------------------------------------------------

void DrawKeybindsTab(AppState& app) {
    ClickProfile& profile = app.CurrentProfile();

    const float dpi = app.dpi_scale;

    ImGui::TextDisabled("TRIGGER BINDING");

    std::string trigger_label;

    if (app.capture_target == CaptureTarget::Trigger) {
        trigger_label = "PRESS A KEY OR MOUSE BUTTON...";
    } else {
        trigger_label =
            "Click to Bind  [" +
            TriggerBindingName(profile.trigger) +
            "]";
    }

    ImGui::SetNextItemWidth(-1.0f);

    if (ImGui::Button(
            trigger_label.c_str(),
            ImVec2(0.0f, 34.0f * dpi)
        )) {
        app.capture_target = CaptureTarget::Trigger;
        app.hooks.SetCaptureMode(true);
    }

    ImGui::SetCursorPosY(
        ImGui::GetCursorPosY() + 5.0f * dpi
    );

    ImGui::TextDisabled("TRIGGER MODE");

    ImGui::SameLine();

    bool hold_mode =
        profile.trigger_mode == TriggerMode::Hold;

    bool toggle_mode =
        profile.trigger_mode == TriggerMode::Toggle;

    if (ImGui::RadioButton("Hold", hold_mode)) {
        profile.trigger_mode = TriggerMode::Hold;
        app.ApplyHookSettings();
    }

    ImGui::SameLine(0.0f, 20.0f * dpi);

    if (ImGui::RadioButton("Toggle", toggle_mode)) {
        profile.trigger_mode = TriggerMode::Toggle;
        app.ApplyHookSettings();
    }

    ImGui::Separator();

    bool block_original = profile.block_original_input;

    if (ImGui::Checkbox(
            "Block Original Trigger Input",
            &block_original
        )) {
        profile.block_original_input = block_original;
        app.ApplyHookSettings();
    }

    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Swallows the physical trigger DOWN and UP events when enabled."
        );
    }

    ImGui::Separator();

    ImGui::TextDisabled("EMERGENCY PANIC");

    const std::string panic_name =
        KeyboardKeyName(profile.panic_key);

    std::string panic_label;

    if (app.capture_target == CaptureTarget::PanicKey) {
        panic_label = "PRESS A KEY...";
    } else {
        panic_label = "Bind Panic Key  [" + panic_name + "]";
    }

    ImGui::SetNextItemWidth(-1.0f);

    if (ImGui::Button(
            panic_label.c_str(),
            ImVec2(0.0f, 34.0f * dpi)
        )) {
        app.capture_target = CaptureTarget::PanicKey;
        app.hooks.SetCaptureMode(true);
    }

    ImGui::TextDisabled(
        "Default: F8. Stops clicking and releases a held button."
    );
}

// -----------------------------------------------------------------------------
// Profiles tab
// -----------------------------------------------------------------------------

void DrawProfilesTab(AppState& app) {
    const float dpi = app.dpi_scale;

    ClickProfile& profile = app.CurrentProfile();

    ImGui::TextDisabled("ACTIVE PROFILE");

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

    ImGui::SetCursorPosY(
        ImGui::GetCursorPosY() + 4.0f * dpi
    );

    ImGui::TextDisabled("CREATE PROFILE");

    ImGui::SetNextItemWidth(-1.0f);

    ImGui::InputText(
        "##new_profile_name",
        app.new_profile_name.data(),
        app.new_profile_name.size()
    );

    if (ImGui::Button(
            "Create",
            ImVec2(105.0f * dpi, 29.0f * dpi)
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

    ImGui::SameLine();

    if (ImGui::Button(
            "Save Profile",
            ImVec2(105.0f * dpi, 29.0f * dpi)
        )) {
        app.SaveConfig();
    }

    ImGui::SameLine();

    const bool can_delete =
        app.config.profiles.size() > 1;

    if (!can_delete) {
        ImGui::BeginDisabled();
    }

    if (ImGui::Button(
            "Delete",
            ImVec2(75.0f * dpi, 29.0f * dpi)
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

    ImGui::Separator();

    bool always_on_top = profile.always_on_top;

    if (ImGui::Checkbox(
            "Always on Top",
            &always_on_top
        )) {
        profile.always_on_top = always_on_top;
        app.ApplyAlwaysOnTop();
    }

    ImGui::TextDisabled(
        "Profiles are stored in config.ini beside the executable."
    );

    if (!app.notice.empty()) {
        ImGui::Separator();

        ImGui::TextWrapped(
            "%s",
            app.notice.c_str()
        );
    }
}

// -----------------------------------------------------------------------------
// Main ImGui window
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

    ImGui::SetCursorPos(
        ImVec2(
            13.0f * dpi,
            (HEADER_HEIGHT + 5.0f) * dpi
        )
    );

    if (ImGui::BeginTabBar(
            "##main_tabs",
            ImGuiTabBarFlags_None
        )) {
        if (ImGui::BeginTabItem("Clicker")) {
            DrawClickerTab(app);
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Keybinds")) {
            DrawKeybindsTab(app);
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Profiles")) {
            DrawProfilesTab(app);
            ImGui::EndTabItem();
        }

        ImGui::EndTabBar();
    }

    ImGui::End();

    ImGui::PopStyleVar();
}

// -----------------------------------------------------------------------------
// Window procedure
// -----------------------------------------------------------------------------

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND hWnd,
    UINT msg,
    WPARAM wParam,
    LPARAM lParam
);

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

bool IsWindowOccluded() noexcept {
    const HRESULT result = g_graphics.TestVisibility();

    return result == DXGI_STATUS_OCCLUDED;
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

    while (!quit) {
        // Drain all pending main-window messages before deciding whether
        // another rendered frame is necessary.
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

        // A minimized or hidden window does not need a render frame.
        if (IsIconic(app.hwnd) ||
            !IsWindowVisible(app.hwnd)) {
            WaitMessage();
            continue;
        }

        // DXGI's present test detects an occluded swap chain without
        // continuously rendering frames behind another window.
        if (IsWindowOccluded()) {
            WaitMessage();
            continue;
        }

        const bool foreground =
            IsWindowForeground(app.hwnd);

        const bool hovered =
            IsCursorOverWindow(app.hwnd);

        // When the window is neither foreground nor under the pointer,
        // the UI thread sleeps until Windows delivers another message.
        //
        // The independent click worker remains responsible for click
        // scheduling while the UI is waiting.
        if (!foreground && !hovered) {
            WaitMessage();
            continue;
        }

        // Active UI rendering is capped by VSync in Present(1, 0).
        if (!RenderOneFrame(app)) {
            MessageBoxW(
                app.hwnd,
                L"The Direct3D device or presentation chain failed.",
                L"Portable Auto-Clicker",
                MB_OK | MB_ICONERROR
            );

            break;
        }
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

    // The manifest already requests PerMonitorV2. This call is retained
    // as an additional declaration for compatible Windows 10/11 systems.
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

    ShowWindow(app.hwnd, show_command);
    UpdateWindow(app.hwnd);

    RunMessageLoop(app);

    // Also clean up if the message loop exits without WM_DESTROY.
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
```[cite: 6]

Paste this into `DogeClicker/src/main.cpp` on GitHub, commit it, and check **Actions** to see if the build gets past `main.cpp`[cite: 6, 7].
