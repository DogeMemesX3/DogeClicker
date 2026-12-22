#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cctype>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <random>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace autoclicker {

// -----------------------------------------------------------------------------
// Enumerations
// -----------------------------------------------------------------------------

enum class MouseButton : int {
    Left = 0,
    Right = 1,
    Middle = 2
};

enum class TriggerType : int {
    Keyboard = 0,
    Mouse = 1
};

enum class MouseTriggerButton : int {
    Left = 1,
    Right = 2,
    Middle = 3,
    X1 = 4,
    X2 = 5
};

enum class TriggerMode : int {
    Hold = 0,
    Toggle = 1
};

// -----------------------------------------------------------------------------
// Configuration structures
// -----------------------------------------------------------------------------

struct TriggerBinding {
    TriggerType type{TriggerType::Keyboard};

    // Keyboard: Windows virtual-key code.
    // Mouse: MouseTriggerButton numeric value.
    int code{VK_F6};
};

struct ClickProfile {
    std::string name{"Default"};

    double target_cps{12.0};
    double cps_variance{0.0};
    double click_duty_cycle{50.0};
    double min_hold_floor_ms{0.0};

    MouseButton target_mouse_button{MouseButton::Left};

    TriggerBinding trigger{};

    TriggerMode trigger_mode{TriggerMode::Hold};

    bool block_original_input{false};

    int panic_key{VK_F8};

    bool always_on_top{false};
};

struct AppConfig {
    std::string selected_profile{"Default"};

    std::vector<ClickProfile> profiles;
};

// -----------------------------------------------------------------------------
// Configuration helpers
// -----------------------------------------------------------------------------

namespace config_detail {

inline std::string Trim(std::string value) {
    const auto is_space = [](unsigned char ch) noexcept {
        return std::isspace(ch) != 0;
    };

    const auto first = std::find_if_not(
        value.begin(),
        value.end(),
        is_space
    );

    if (first == value.end()) {
        return {};
    }

    const auto last = std::find_if_not(
        value.rbegin(),
        value.rend(),
        is_space
    ).base();

    return std::string(first, last);
}

inline std::string Lower(std::string value) {
    // Only convert ASCII characters. This preserves UTF-8 profile names.
    for (char& ch : value) {
        const unsigned char c = static_cast<unsigned char>(ch);

        if (c >= 'A' && c <= 'Z') {
            ch = static_cast<char>(c - 'A' + 'a');
        }
    }

    return value;
}

inline bool ParseDouble(
    const std::string& value,
    double& output
) noexcept {
    errno = 0;

    char* end = nullptr;

    const double parsed = std::strtod(
        value.c_str(),
        &end
    );

    if (end == value.c_str() ||
        errno == ERANGE ||
        !std::isfinite(parsed)) {
        return false;
    }

    while (*end != '\0') {
        if (!std::isspace(static_cast<unsigned char>(*end))) {
            return false;
        }

        ++end;
    }

    output = parsed;
    return true;
}

inline bool ParseInt(
    const std::string& value,
    int& output
) noexcept {
    errno = 0;

    char* end = nullptr;

    const long parsed = std::strtol(
        value.c_str(),
        &end,
        10
    );

    if (end == value.c_str() ||
        errno == ERANGE ||
        parsed < static_cast<long>(INT_MIN) ||
        parsed > static_cast<long>(INT_MAX)) {
        return false;
    }

    while (*end != '\0') {
        if (!std::isspace(static_cast<unsigned char>(*end))) {
            return false;
        }

        ++end;
    }

    output = static_cast<int>(parsed);
    return true;
}

inline bool ParseBool(
    const std::string& value,
    bool& output
) {
    const std::string lower = Lower(Trim(value));

    if (lower == "1" ||
        lower == "true" ||
        lower == "yes" ||
        lower == "on") {
        output = true;
        return true;
    }

    if (lower == "0" ||
        lower == "false" ||
        lower == "no" ||
        lower == "off") {
        output = false;
        return true;
    }

    return false;
}

inline const char* MouseButtonName(
    MouseButton button
) noexcept {
    switch (button) {
        case MouseButton::Left:
            return "Left";

        case MouseButton::Right:
            return "Right";

        case MouseButton::Middle:
            return "Middle";

        default:
            return "Left";
    }
}

inline bool TryParseMouseButton(
    const std::string& value,
    MouseButton& output
) noexcept {
    const std::string lower = Lower(Trim(value));

    if (lower == "left") {
        output = MouseButton::Left;
        return true;
    }

    if (lower == "right") {
        output = MouseButton::Right;
        return true;
    }

    if (lower == "middle") {
        output = MouseButton::Middle;
        return true;
    }

    return false;
}

inline MouseButton ParseMouseButton(
    const std::string& value
) noexcept {
    MouseButton result = MouseButton::Left;

    TryParseMouseButton(value, result);

    return result;
}

// -----------------------------------------------------------------------------
// Profile sanitization
// -----------------------------------------------------------------------------

inline std::string SanitizeProfileName(std::string name) {
    name = Trim(std::move(name));

    // Section names must not contain characters that can corrupt
    // the INI section structure or introduce additional lines.
    name.erase(
        std::remove_if(
            name.begin(),
            name.end(),
            [](unsigned char ch) noexcept {
                return ch == '[' ||
                       ch == ']' ||
                       ch == '\r' ||
                       ch == '\n';
            }
        ),
        name.end()
    );

    name = Trim(std::move(name));

    if (name.empty()) {
        name = "Default";
    }

    return name;
}

inline void SanitizeProfile(ClickProfile& profile) noexcept {
    // Target click rate.
    profile.target_cps = std::clamp(
        std::isfinite(profile.target_cps)
            ? profile.target_cps
            : 12.0,
        1.0,
        200.0
    );

    // CPS variance.
    profile.cps_variance = std::clamp(
        std::isfinite(profile.cps_variance)
            ? profile.cps_variance
            : 0.0,
        0.0,
        100.0
    );

    // Click duty cycle: allow 0% through 95% (matches engine/UI).
    profile.click_duty_cycle = std::clamp(
        std::isfinite(profile.click_duty_cycle)
            ? profile.click_duty_cycle
            : 50.0,
        0.0,
        95.0
    );

    // Minimum hold-time floor: allow 0 ms through 40 ms (matches engine/UI).
    profile.min_hold_floor_ms = std::clamp(
        std::isfinite(profile.min_hold_floor_ms)
            ? profile.min_hold_floor_ms
            : 0.0,
        0.0,
        40.0
    );

    // Target mouse button.
    switch (profile.target_mouse_button) {
        case MouseButton::Left:
        case MouseButton::Right:
        case MouseButton::Middle:
            break;

        default:
            profile.target_mouse_button = MouseButton::Left;
            break;
    }

    // Trigger device and binding code.
    switch (profile.trigger.type) {
        case TriggerType::Keyboard:
            profile.trigger.code = std::clamp(
                profile.trigger.code,
                1,
                255
            );
            break;

        case TriggerType::Mouse:
            profile.trigger.code = std::clamp(
                profile.trigger.code,
                1,
                5
            );
            break;

        default:
            profile.trigger.type = TriggerType::Keyboard;
            profile.trigger.code = VK_F6;
            break;
    }

    // Trigger activation mode.
    switch (profile.trigger_mode) {
        case TriggerMode::Hold:
        case TriggerMode::Toggle:
            break;

        default:
            profile.trigger_mode = TriggerMode::Hold;
            break;
    }

    // Zero explicitly disables the panic shortcut.
    profile.panic_key = std::clamp(
        profile.panic_key,
        0,
        255
    );
}

// -----------------------------------------------------------------------------
// Profile lookup
// -----------------------------------------------------------------------------

inline ClickProfile* FindProfile(
    std::vector<ClickProfile>& profiles,
    const std::string& name
) {
    const std::string wanted = Lower(name);

    const auto iterator = std::find_if(
        profiles.begin(),
        profiles.end(),
        [&wanted](const ClickProfile& profile) {
            return Lower(profile.name) == wanted;
        }
    );

    if (iterator == profiles.end()) {
        return nullptr;
    }

    return &(*iterator);
}

inline const ClickProfile* FindProfile(
    const std::vector<ClickProfile>& profiles,
    const std::string& name
) {
    const std::string wanted = Lower(name);

    const auto iterator = std::find_if(
        profiles.begin(),
        profiles.end(),
        [&wanted](const ClickProfile& profile) {
            return Lower(profile.name) == wanted;
        }
    );

    if (iterator == profiles.end()) {
        return nullptr;
    }

    return &(*iterator);
}

inline ClickProfile& FindOrCreateProfile(
    std::vector<ClickProfile>& profiles,
    const std::string& name
) {
    const std::string sanitized_name =
        SanitizeProfileName(name);

    if (ClickProfile* existing = FindProfile(
            profiles,
            sanitized_name
        )) {
        return *existing;
    }

    ClickProfile profile{};

    profile.name = sanitized_name;

    profiles.push_back(std::move(profile));

    return profiles.back();
}

// -----------------------------------------------------------------------------
// Error reporting
// -----------------------------------------------------------------------------

inline void SetError(
    std::string* error,
    const char* message
) noexcept {
    if (error == nullptr) {
        return;
    }

    try {
        *error = message != nullptr ? message : "";
    } catch (...) {
        // Error reporting must not throw.
    }
}

inline void ClearError(
    std::string* error
) noexcept {
    if (error == nullptr) {
        return;
    }

    try {
        error->clear();
    } catch (...) {
        // Error reporting must not throw.
    }
}

} // namespace config_detail

// -----------------------------------------------------------------------------
// Default application configuration
// -----------------------------------------------------------------------------

inline AppConfig MakeDefaultConfig() {
    AppConfig config{};

    ClickProfile default_profile{};
    default_profile.name = "Default";
    default_profile.target_cps = 12.0;
    default_profile.cps_variance = 0.0;
    default_profile.click_duty_cycle = 50.0;
    default_profile.min_hold_floor_ms = 0.0;

    ClickProfile bridge_profile{};
    bridge_profile.name = "BedWars Bridge";
    bridge_profile.target_cps = 15.0;
    bridge_profile.cps_variance = 0.0;
    bridge_profile.click_duty_cycle = 50.0;
    bridge_profile.min_hold_floor_ms = 0.0;

    ClickProfile pvp_profile{};
    pvp_profile.name = "PvP Hit-Reg";
    pvp_profile.target_cps = 12.0;
    pvp_profile.cps_variance = 0.0;
    pvp_profile.click_duty_cycle = 50.0;
    pvp_profile.min_hold_floor_ms = 0.0;

    config.profiles.reserve(3);

    config.profiles.push_back(std::move(default_profile));
    config.profiles.push_back(std::move(bridge_profile));
    config.profiles.push_back(std::move(pvp_profile));

    config.selected_profile = "Default";

    return config;
}

// -----------------------------------------------------------------------------
// Configuration file reader and writer
// -----------------------------------------------------------------------------

class ConfigStore {
public:
    ConfigStore() noexcept = default;

    ConfigStore(const ConfigStore&) = delete;
    ConfigStore& operator=(const ConfigStore&) = delete;

    // -------------------------------------------------------------------------
    // Executable directory
    // -------------------------------------------------------------------------

    static std::filesystem::path GetExecutableDirectory() noexcept {
        try {
            constexpr std::size_t MAXIMUM_PATH_LENGTH = 32768;

            std::vector<wchar_t> buffer(MAX_PATH, L'\0');

            for (;;) {
                const DWORD capacity =
                    static_cast<DWORD>(buffer.size());

                const DWORD copied = GetModuleFileNameW(
                    nullptr,
                    buffer.data(),
                    capacity
                );

                if (copied == 0) {
                    return {};
                }

                // A returned length smaller than the buffer capacity
                // indicates that the complete path was retrieved.
                if (copied < capacity) {
                    const std::filesystem::path executable_path(
                        std::wstring(buffer.data(), copied)
                    );

                    return executable_path.parent_path();
                }

                // GetModuleFileNameW reports a truncated path by returning
                // the buffer size. Grow the buffer and retry.
                if (buffer.size() >= MAXIMUM_PATH_LENGTH) {
                    return {};
                }

                const std::size_t next_size = std::min(
                    buffer.size() * 2,
                    MAXIMUM_PATH_LENGTH
                );

                if (next_size <= buffer.size()) {
                    return {};
                }

                buffer.resize(next_size, L'\0');
            }
        } catch (...) {
            return {};
        }
    }

    // -------------------------------------------------------------------------
    // Configuration file path
    // -------------------------------------------------------------------------

    static std::filesystem::path GetConfigPath() noexcept {
        try {
            const std::filesystem::path directory =
                GetExecutableDirectory();

            if (directory.empty()) {
                return {};
            }

            return directory / L"config.ini";
        } catch (...) {
            return {};
        }
    }

    // -------------------------------------------------------------------------
    // Load configuration
    // -------------------------------------------------------------------------

    bool Load(
        AppConfig& destination,
        std::string* error = nullptr
    ) const noexcept {
        try {
            // Always begin with a complete set of built-in defaults.
            destination = MakeDefaultConfig();

            const std::filesystem::path path = GetConfigPath();

            if (path.empty()) {
                config_detail::SetError(
                    error,
                    "Could not determine the executable directory."
                );

                return false;
            }

            std::error_code filesystem_error;

            const bool file_exists = std::filesystem::exists(
                path,
                filesystem_error
            );

            if (filesystem_error) {
                config_detail::SetError(
                    error,
                    "Could not inspect config.ini."
                );

                return false;
            }

            // A missing configuration file is a normal first-run condition.
            if (!file_exists) {
                config_detail::ClearError(error);
                return true;
            }

            std::ifstream input(
                path,
                std::ios::in | std::ios::binary
            );

            if (!input.is_open()) {
                config_detail::SetError(
                    error,
                    "Could not open config.ini for reading."
                );

                return false;
            }

            std::string line;
            std::string current_section;

            while (std::getline(input, line)) {
                // Remove a UTF-8 BOM if present on the first line.
                if (line.size() >= 3 &&
                    static_cast<unsigned char>(line[0]) == 0xEF &&
                    static_cast<unsigned char>(line[1]) == 0xBB &&
                    static_cast<unsigned char>(line[2]) == 0xBF) {
                    line.erase(0, 3);
                }

                line = config_detail::Trim(std::move(line));

                if (line.empty()) {
                    continue;
                }

                // Ignore INI comments.
                if (line.front() == ';' ||
                    line.front() == '#') {
                    continue;
                }

                // Parse section declarations.
                if (line.front() == '[') {
                    if (line.size() < 2 || line.back() != ']') {
                        current_section.clear();
                        continue;
                    }

                    current_section = config_detail::Trim(
                        line.substr(1, line.size() - 2)
                    );

                    continue;
                }

                const std::size_t equals_position =
                    line.find('=');

                if (equals_position == std::string::npos) {
                    continue;
                }

                const std::string key =
                    config_detail::Lower(
                        config_detail::Trim(
                            line.substr(0, equals_position)
                        )
                    );

                const std::string value =
                    config_detail::Trim(
                        line.substr(equals_position + 1)
                    );

                if (key.empty()) {
                    continue;
                }

                const std::string normalized_section =
                    config_detail::Lower(current_section);

                // -------------------------------------------------------------
                // Application section
                // -------------------------------------------------------------

                if (normalized_section == "app") {
                    if (key == "selectedprofile") {
                        destination.selected_profile =
                            config_detail::SanitizeProfileName(value);
                    }

                    continue;
                }

                // -------------------------------------------------------------
                // Profile sections
                // -------------------------------------------------------------

                constexpr char PROFILE_PREFIX[] = "profile:";

                constexpr std::size_t PROFILE_PREFIX_LENGTH =
                    sizeof(PROFILE_PREFIX) - 1;

                if (normalized_section.size() <=
                    PROFILE_PREFIX_LENGTH) {
                    continue;
                }

                if (normalized_section.compare(
                        0,
                        PROFILE_PREFIX_LENGTH,
                        PROFILE_PREFIX
                    ) != 0) {
                    continue;
                }

                const std::string profile_name =
                    config_detail::SanitizeProfileName(
                        current_section.substr(PROFILE_PREFIX_LENGTH)
                    );

                ClickProfile& profile =
                    config_detail::FindOrCreateProfile(
                        destination.profiles,
                        profile_name
                    );

                double double_value = 0.0;
                int int_value = 0;
                bool bool_value = false;

                // Target CPS.
                if (key == "targetcps") {
                    if (config_detail::ParseDouble(
                            value,
                            double_value
                        )) {
                        profile.target_cps = double_value;
                    }
                }

                // Randomized CPS variance.
                else if (key == "cpsvariance") {
                    if (config_detail::ParseDouble(
                            value,
                            double_value
                        )) {
                        profile.cps_variance = double_value;
                    }
                }

                // Click duty cycle.
                else if (key == "clickdutycycle") {
                    if (config_detail::ParseDouble(
                            value,
                            double_value
                        )) {
                        profile.click_duty_cycle = double_value;
                    }
                }

                // Minimum hold-time floor.
                else if (key == "minholdfloorms") {
                    if (config_detail::ParseDouble(
                            value,
                            double_value
                        )) {
                        profile.min_hold_floor_ms = double_value;
                    }
                }

                // Target injected mouse button.
                else if (key == "targetmousebutton") {
                    MouseButton parsed_button{};

                    if (config_detail::TryParseMouseButton(
                            value,
                            parsed_button
                        )) {
                        profile.target_mouse_button =
                            parsed_button;
                    }
                }

                // Trigger device.
                else if (key == "triggertype") {
                    if (config_detail::ParseInt(
                            value,
                            int_value
                        )) {
                        if (int_value ==
                            static_cast<int>(TriggerType::Keyboard)) {
                            profile.trigger.type =
                                TriggerType::Keyboard;
                        } else if (int_value ==
                                   static_cast<int>(TriggerType::Mouse)) {
                            profile.trigger.type =
                                TriggerType::Mouse;
                        }
                    }
                }

                // Trigger key or mouse-button code.
                else if (key == "triggercode") {
                    if (config_detail::ParseInt(
                            value,
                            int_value
                        )) {
                        profile.trigger.code = int_value;
                    }
                }

                // Hold or Toggle activation.
                else if (key == "triggermode") {
                    const std::string mode =
                        config_detail::Lower(value);

                    if (mode == "toggle" || mode == "1") {
                        profile.trigger_mode =
                            TriggerMode::Toggle;
                    } else if (mode == "hold" || mode == "0") {
                        profile.trigger_mode =
                            TriggerMode::Hold;
                    }
                }

                // Block original physical trigger input.
                else if (key == "blockoriginalinput") {
                    if (config_detail::ParseBool(
                            value,
                            bool_value
                        )) {
                        profile.block_original_input =
                            bool_value;
                    }
                }

                // Emergency panic key.
                else if (key == "panickey" || key == "pankey") {
                    if (config_detail::ParseInt(
                            value,
                            int_value
                        )) {
                        profile.panic_key = int_value;
                    }
                }

                // Always-on-top preference.
                else if (key == "alwaysontop") {
                    if (config_detail::ParseBool(
                            value,
                            bool_value
                        )) {
                        profile.always_on_top = bool_value;
                    }
                }
            }

            if (input.bad()) {
                config_detail::SetError(
                    error,
                    "An I/O error occurred while reading config.ini."
                );

                return false;
            }

            input.close();

            // Sanitize all loaded settings.
            for (ClickProfile& profile : destination.profiles) {
                profile.name =
                    config_detail::SanitizeProfileName(
                        std::move(profile.name)
                    );

                config_detail::SanitizeProfile(profile);
            }

            // A valid configuration must always contain at least one profile.
            if (destination.profiles.empty()) {
                destination = MakeDefaultConfig();
            }

            // Validate the selected profile.
            ClickProfile* selected =
                config_detail::FindProfile(
                    destination.profiles,
                    destination.selected_profile
                );

            if (selected == nullptr) {
                selected = config_detail::FindProfile(
                    destination.profiles,
                    "Default"
                );
            }

            if (selected == nullptr) {
                destination.selected_profile =
                    destination.profiles.front().name;
            } else {
                destination.selected_profile =
                    selected->name;
            }

            config_detail::ClearError(error);

            return true;
        } catch (const std::exception&) {
            config_detail::SetError(
                error,
                "An exception occurred while loading config.ini."
            );

            return false;
        } catch (...) {
            config_detail::SetError(
                error,
                "An unknown error occurred while loading config.ini."
            );

            return false;
        }
    }

    // -------------------------------------------------------------------------
    // Save configuration
    // -------------------------------------------------------------------------

    bool Save(
        const AppConfig& source,
        std::string* error = nullptr
    ) const noexcept {
        try {
            const std::filesystem::path path = GetConfigPath();

            if (path.empty()) {
                config_detail::SetError(
                    error,
                    "Could not determine the executable directory."
                );

                return false;
            }

            // Use a unique temporary file in the executable directory.
            // This avoids leaving a partially written config.ini if the
            // process terminates during serialization.
            static std::atomic<std::uint64_t> temporary_counter{0};

            const std::uint64_t counter =
                temporary_counter.fetch_add(
                    1,
                    std::memory_order_relaxed
                );

            std::filesystem::path temporary_path = path;

            temporary_path +=
                L"." +
                std::to_wstring(GetCurrentProcessId()) +
                L"." +
                std::to_wstring(counter) +
                L".tmp";

            std::ofstream output(
                temporary_path,
                std::ios::out |
                std::ios::trunc |
                std::ios::binary
            );

            if (!output.is_open()) {
                config_detail::SetError(
                    error,
                    "Could not create the temporary configuration file."
                );

                return false;
            }

            // Ensure decimal values are serialized consistently regardless
            // of the user's regional number-format settings.
            output.imbue(std::locale::classic());

            output << "; PortableAutoClicker configuration\n";
            output << "; UTF-8 text file stored beside the executable.\n";
            output << "; Generated automatically by the application.\n\n";

            // -------------------------------------------------------------
            // Application section
            // -------------------------------------------------------------

            const std::string selected_profile =
                config_detail::SanitizeProfileName(
                    source.selected_profile
                );

            output << "[App]\n";
            output << "SelectedProfile="
                   << selected_profile
                   << "\n\n";

            output << std::fixed << std::setprecision(3);

            // -------------------------------------------------------------
            // Named profiles
            // -------------------------------------------------------------

            for (const ClickProfile& original_profile : source.profiles) {
                ClickProfile profile = original_profile;

                profile.name =
                    config_detail::SanitizeProfileName(
                        std::move(profile.name)
                    );

                config_detail::SanitizeProfile(profile);

                output << "[Profile:"
                       << profile.name
                       << "]\n";

                output << "TargetCPS="
                       << profile.target_cps
                       << "\n";

                output << "CPSVariance="
                       << profile.cps_variance
                       << "\n";

                output << "ClickDutyCycle="
                       << profile.click_duty_cycle
                       << "\n";

                output << "MinHoldFloorMs="
                       << profile.min_hold_floor_ms
                       << "\n";

                output << "TargetMouseButton="
                       << config_detail::MouseButtonName(
                              profile.target_mouse_button
                          )
                       << "\n";

                output << "TriggerType="
                       << static_cast<int>(
                              profile.trigger.type
                          )
                       << "\n";

                output << "TriggerCode="
                       << profile.trigger.code
                       << "\n";

                output << "TriggerMode="
                       << (
                            profile.trigger_mode == TriggerMode::Toggle
                                ? "Toggle"
                                : "Hold"
                        )
                       << "\n";

                output << "BlockOriginalInput="
                       << (
                            profile.block_original_input
                                ? "true"
                                : "false"
                        )
                       << "\n";

                output << "PanicKey="
                       << profile.panic_key
                       << "\n";

                output << "AlwaysOnTop="
                       << (
                            profile.always_on_top
                                ? "true"
                                : "false"
                        )
                       << "\n\n";
            }

            // -------------------------------------------------------------
            // Finalize temporary file
            // -------------------------------------------------------------

            output.flush();

            if (!output.good()) {
                output.close();

                DeleteFileW(temporary_path.c_str());

                config_detail::SetError(
                    error,
                    "An I/O error occurred while writing config.ini."
                );

                return false;
            }

            output.close();

            if (output.fail()) {
                DeleteFileW(temporary_path.c_str());

                config_detail::SetError(
                    error,
                    "Could not finish writing the temporary configuration file."
                );

                return false;
            }

            // -------------------------------------------------------------
            // Replace the previous configuration atomically
            // -------------------------------------------------------------

            const BOOL replaced = MoveFileExW(
                temporary_path.c_str(),
                path.c_str(),
                MOVEFILE_REPLACE_EXISTING |
                MOVEFILE_WRITE_THROUGH
            );

            if (!replaced) {
                DeleteFileW(temporary_path.c_str());

                config_detail::SetError(
                    error,
                    "Could not replace config.ini. Check directory permissions."
                );

                return false;
            }

            config_detail::ClearError(error);

            return true;
        } catch (const std::exception&) {
            config_detail::SetError(
                error,
                "An exception occurred while saving config.ini."
            );

            return false;
        } catch (...) {
            config_detail::SetError(
                error,
                "An unknown error occurred while saving config.ini."
            );

            return false;
        }
    }
};

} // namespace autoclicker
