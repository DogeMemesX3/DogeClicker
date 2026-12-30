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
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "config.hpp"
#include "click_engine.hpp"

namespace autoclicker {

class InputHooks {
public:
    explicit InputHooks(ClickEngine& engine) noexcept
        : engine_(engine) {
    }

    InputHooks(const InputHooks&) = delete;
    InputHooks& operator=(const InputHooks&) = delete;

    ~InputHooks() {
        Stop();
    }

    bool Start(const ClickProfile& profile) noexcept {
        std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);

        if (running_.load(std::memory_order_acquire)) {
            return true;
        }

        InputHooks* expected_instance = nullptr;

        if (!active_instance_.compare_exchange_strong(
                expected_instance,
                this,
                std::memory_order_acq_rel,
                std::memory_order_acquire
            )) {
            return false;
        }

        UpdateSettings(profile);

        {
            std::lock_guard<std::mutex> startup_lock(startup_mutex_);
            startup_complete_ = false;
            startup_success_ = false;
        }

        hook_thread_id_.store(0, std::memory_order_release);
        running_.store(true, std::memory_order_release);

        try {
            hook_thread_ = std::thread(
                &InputHooks::HookThreadMain,
                this
            );
        } catch (...) {
            running_.store(false, std::memory_order_release);

            InputHooks* expected = this;

            active_instance_.compare_exchange_strong(
                expected,
                nullptr,
                std::memory_order_acq_rel,
                std::memory_order_acquire
            );

            return false;
        }

        bool startup_ok = false;

        {
            std::unique_lock<std::mutex> startup_lock(startup_mutex_);

            const bool signalled = startup_cv_.wait_for(
                startup_lock,
                std::chrono::seconds(5),
                [this] {
                    return startup_complete_;
                }
            );

            startup_ok = signalled && startup_success_;
        }

        if (!startup_ok) {
            running_.store(false, std::memory_order_release);

            const DWORD thread_id =
                hook_thread_id_.load(std::memory_order_acquire);

            if (thread_id != 0) {
                PostThreadMessageW(
                    thread_id,
                    WM_QUIT,
                    0,
                    0
                );
            }

            if (hook_thread_.joinable()) {
                try {
                    hook_thread_.join();
                } catch (...) {
                }
            }

            InputHooks* expected = this;

            active_instance_.compare_exchange_strong(
                expected,
                nullptr,
                std::memory_order_acq_rel,
                std::memory_order_acquire
            );

            hook_thread_id_.store(0, std::memory_order_release);

            return false;
        }

        return true;
    }

    void Stop() noexcept {
        std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);

        running_.store(false, std::memory_order_release);
        trigger_down_.store(false, std::memory_order_release);
        trigger_down_blocked_.store(false, std::memory_order_release);
        capture_mode_.store(false, std::memory_order_release);

        engine_.SetActive(false);

        InputHooks* expected = this;

        active_instance_.compare_exchange_strong(
            expected,
            nullptr,
            std::memory_order_acq_rel,
            std::memory_order_acquire
        );

        const DWORD thread_id =
            hook_thread_id_.load(std::memory_order_acquire);

        if (thread_id != 0) {
            PostThreadMessageW(
                thread_id,
                WM_QUIT,
                0,
                0
            );
        }

        if (hook_thread_.joinable()) {
            try {
                hook_thread_.join();
            } catch (...) {
            }
        }

        hook_thread_id_.store(0, std::memory_order_release);
    }

    void UpdateSettings(const ClickProfile& profile) noexcept {
        engine_.SetActive(false);

        trigger_down_.store(false, std::memory_order_release);

        trigger_type_.store(
            static_cast<int>(profile.trigger.type),
            std::memory_order_relaxed
        );

        trigger_code_.store(
            profile.trigger.code,
            std::memory_order_relaxed
        );

        trigger_mode_.store(
            static_cast<int>(profile.trigger_mode),
            std::memory_order_relaxed
        );

        block_original_input_.store(
            profile.block_original_input,
            std::memory_order_relaxed
        );

        panic_key_.store(
            std::clamp(profile.panic_key, 0, 255),
            std::memory_order_relaxed
        );
    }

    void SetCaptureMode(bool enabled) noexcept {
        if (enabled) {
            capture_mode_.store(true, std::memory_order_release);

            engine_.SetActive(false);

            trigger_down_.store(
                false,
                std::memory_order_release
            );

            captured_type_.store(
                static_cast<int>(TriggerType::Keyboard),
                std::memory_order_relaxed
            );

            captured_code_.store(
                0,
                std::memory_order_relaxed
            );

            captured_state_.store(
                0,
                std::memory_order_release
            );
        } else {
            capture_mode_.store(
                false,
                std::memory_order_release
            );
        }
    }

    bool IsCapturing() const noexcept {
        return capture_mode_.load(std::memory_order_acquire);
    }

    bool TryConsumeCapturedBinding(
        TriggerBinding& binding
    ) noexcept {
        int expected_state = 2;

        if (!captured_state_.compare_exchange_strong(
                expected_state,
                0,
                std::memory_order_acq_rel,
                std::memory_order_acquire
            )) {
            return false;
        }

        binding.type = static_cast<TriggerType>(
            captured_type_.load(std::memory_order_relaxed)
        );

        binding.code =
            captured_code_.load(std::memory_order_relaxed);

        capture_mode_.store(
            false,
            std::memory_order_release
        );

        return true;
    }

    bool IsRunning() const noexcept {
        return running_.load(std::memory_order_acquire);
    }

private:
    static LRESULT CALLBACK KeyboardHookProc(
        int code,
        WPARAM message,
        LPARAM data
    ) noexcept {
        if (code < 0) {
            return CallNextHookEx(
                nullptr,
                code,
                message,
                data
            );
        }

        InputHooks* instance =
            active_instance_.load(std::memory_order_acquire);

        if (instance == nullptr ||
            data == 0 ||
            !instance->running_.load(std::memory_order_acquire)) {
            return CallNextHookEx(
                nullptr,
                code,
                message,
                data
            );
        }

        const auto* keyboard =
            reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);

        if ((keyboard->flags & LLKHF_INJECTED) != 0) {
            return CallNextHookEx(
                nullptr,
                code,
                message,
                data
            );
        }

        const bool is_down =
            message == WM_KEYDOWN ||
            message == WM_SYSKEYDOWN;

        const bool is_up =
            message == WM_KEYUP ||
            message == WM_SYSKEYUP;

        if (!is_down && !is_up) {
            return CallNextHookEx(
                nullptr,
                code,
                message,
                data
            );
        }

        const int virtual_key =
            static_cast<int>(keyboard->vkCode);

        if (virtual_key < 1 || virtual_key > 255) {
            return CallNextHookEx(
                nullptr,
                code,
                message,
                data
            );
        }

        return instance->HandleKeyboardEvent(
            code,
            message,
            data,
            virtual_key,
            is_down
        );
    }

    static LRESULT CALLBACK MouseHookProc(
        int code,
        WPARAM message,
        LPARAM data
    ) noexcept {
        if (code < 0) {
            return CallNextHookEx(
                nullptr,
                code,
                message,
                data
            );
        }

        InputHooks* instance =
            active_instance_.load(std::memory_order_acquire);

        if (instance == nullptr ||
            data == 0 ||
            !instance->running_.load(std::memory_order_acquire)) {
            return CallNextHookEx(
                nullptr,
                code,
                message,
                data
            );
        }

        const auto* mouse =
            reinterpret_cast<const MSLLHOOKSTRUCT*>(data);

        if ((mouse->flags & LLMHF_INJECTED) != 0) {
            return CallNextHookEx(
                nullptr,
                code,
                message,
                data
            );
        }

        int mouse_code = 0;
        bool is_down = false;

        switch (message) {
            case WM_LBUTTONDOWN:
                mouse_code =
                    static_cast<int>(MouseTriggerButton::Left);
                is_down = true;
                break;

            case WM_LBUTTONUP:
                mouse_code =
                    static_cast<int>(MouseTriggerButton::Left);
                is_down = false;
                break;

            case WM_RBUTTONDOWN:
                mouse_code =
                    static_cast<int>(MouseTriggerButton::Right);
                is_down = true;
                break;

            case WM_RBUTTONUP:
                mouse_code =
                    static_cast<int>(MouseTriggerButton::Right);
                is_down = false;
                break;

            case WM_MBUTTONDOWN:
                mouse_code =
                    static_cast<int>(MouseTriggerButton::Middle);
                is_down = true;
                break;

            case WM_MBUTTONUP:
                mouse_code =
                    static_cast<int>(MouseTriggerButton::Middle);
                is_down = false;
                break;

            case WM_XBUTTONDOWN: {
                const WORD button =
                    HIWORD(mouse->mouseData);

                if (button == XBUTTON1) {
                    mouse_code =
                        static_cast<int>(MouseTriggerButton::X1);
                } else if (button == XBUTTON2) {
                    mouse_code =
                        static_cast<int>(MouseTriggerButton::X2);
                }

                is_down = true;
                break;
            }

            case WM_XBUTTONUP: {
                const WORD button =
                    HIWORD(mouse->mouseData);

                if (button == XBUTTON1) {
                    mouse_code =
                        static_cast<int>(MouseTriggerButton::X1);
                } else if (button == XBUTTON2) {
                    mouse_code =
                        static_cast<int>(MouseTriggerButton::X2);
                }

                is_down = false;
                break;
            }

            default:
                return CallNextHookEx(
                    nullptr,
                    code,
                    message,
                    data
                );
        }

        if (mouse_code == 0) {
            return CallNextHookEx(
                nullptr,
                code,
                message,
                data
            );
        }

        return instance->HandleMouseEvent(
            code,
            message,
            data,
            mouse_code,
            is_down
        );
    }

    LRESULT HandleKeyboardEvent(
        int hook_code,
        WPARAM hook_message,
        LPARAM hook_data,
        int virtual_key,
        bool is_down
    ) noexcept {
        if (is_down &&
            capture_mode_.load(std::memory_order_acquire)) {
            CaptureBinding(
                TriggerType::Keyboard,
                virtual_key
            );

            return CallNextHookEx(
                nullptr,
                hook_code,
                hook_message,
                hook_data
            );
        }

        if (is_down) {
            const int panic_key =
                panic_key_.load(std::memory_order_relaxed);

            if (panic_key != 0 && virtual_key == panic_key) {
                trigger_down_.store(
                    false,
                    std::memory_order_release
                );

                engine_.PanicStop();

                return CallNextHookEx(
                    nullptr,
                    hook_code,
                    hook_message,
                    hook_data
                );
            }
        }

        const bool is_matching_trigger =
            trigger_type_.load(std::memory_order_relaxed) ==
                static_cast<int>(TriggerType::Keyboard) &&
            trigger_code_.load(std::memory_order_relaxed) ==
                virtual_key;

        if (!is_matching_trigger) {
            return CallNextHookEx(
                nullptr,
                hook_code,
                hook_message,
                hook_data
            );
        }

        if (is_down) {
            const bool was_already_down =
                trigger_down_.exchange(
                    true,
                    std::memory_order_acq_rel
                );

            if (!was_already_down) {
                const int mode =
                    trigger_mode_.load(std::memory_order_relaxed);

                if (mode == static_cast<int>(TriggerMode::Toggle)) {
                    engine_.ToggleActive();
                } else {
                    engine_.SetActive(true);
                }
            }

            const bool blocked =
                block_original_input_.load(std::memory_order_relaxed);

            trigger_down_blocked_.store(
                blocked,
                std::memory_order_release
            );

            if (blocked) {
                return 1;
            }
        } else {
            // Verify the physical key is actually released before honoring
            // this UP event. Anti-cheat (Roblox Hyperion) and Windows
            // focus-change handlers can emit spurious UP events while the
            // key is still physically held; rejecting them prevents Hold
            // mode from flipping to IDLE mid-hold.
            const bool physically_held =
                (GetAsyncKeyState(virtual_key) & 0x8000) != 0;

            if (!physically_held) {
                const bool was_down =
                    trigger_down_.exchange(
                        false,
                        std::memory_order_acq_rel
                    );

                const int mode =
                    trigger_mode_.load(std::memory_order_relaxed);

                if (was_down &&
                    mode == static_cast<int>(TriggerMode::Hold)) {
                    engine_.SetActive(false);
                }
            }

            if (trigger_down_blocked_.exchange(
                    false,
                    std::memory_order_acq_rel
                )) {
                return 1;
            }
        }

        return CallNextHookEx(
            nullptr,
            hook_code,
            hook_message,
            hook_data
        );
    }

    LRESULT HandleMouseEvent(
        int hook_code,
        WPARAM hook_message,
        LPARAM hook_data,
        int mouse_code,
        bool is_down
    ) noexcept {
        if (is_down &&
            capture_mode_.load(std::memory_order_acquire)) {
            CaptureBinding(
                TriggerType::Mouse,
                mouse_code
            );

            return CallNextHookEx(
                nullptr,
                hook_code,
                hook_message,
                hook_data
            );
        }

        const bool is_matching_trigger =
            trigger_type_.load(std::memory_order_relaxed) ==
                static_cast<int>(TriggerType::Mouse) &&
            trigger_code_.load(std::memory_order_relaxed) ==
                mouse_code;

        if (!is_matching_trigger) {
            return CallNextHookEx(
                nullptr,
                hook_code,
                hook_message,
                hook_data
            );
        }

        if (is_down) {
            const bool was_already_down =
                trigger_down_.exchange(
                    true,
                    std::memory_order_acq_rel
                );

            if (!was_already_down) {
                const int mode =
                    trigger_mode_.load(std::memory_order_relaxed);

                if (mode == static_cast<int>(TriggerMode::Toggle)) {
                    engine_.ToggleActive();
                } else {
                    engine_.SetActive(true);
                }
            }

            const bool blocked =
                block_original_input_.load(std::memory_order_relaxed);

            trigger_down_blocked_.store(
                blocked,
                std::memory_order_release
            );

            if (blocked) {
                return 1;
            }
        } else {
            // Mirror keyboard handling: verify the physical button is
            // actually released before honoring this UP event.
            int vk_check = 0;
            switch (mouse_code) {
                case static_cast<int>(MouseTriggerButton::Left):
                    vk_check = VK_LBUTTON;
                    break;

                case static_cast<int>(MouseTriggerButton::Right):
                    vk_check = VK_RBUTTON;
                    break;

                case static_cast<int>(MouseTriggerButton::Middle):
                    vk_check = VK_MBUTTON;
                    break;

                case static_cast<int>(MouseTriggerButton::X1):
                    vk_check = VK_XBUTTON1;
                    break;

                case static_cast<int>(MouseTriggerButton::X2):
                    vk_check = VK_XBUTTON2;
                    break;
            }

            const bool physically_held =
                (vk_check != 0) &&
                ((GetAsyncKeyState(vk_check) & 0x8000) != 0);

            if (!physically_held) {
                const bool was_down =
                    trigger_down_.exchange(
                        false,
                        std::memory_order_acq_rel
                    );

                const int mode =
                    trigger_mode_.load(std::memory_order_relaxed);

                if (was_down &&
                    mode == static_cast<int>(TriggerMode::Hold)) {
                    engine_.SetActive(false);
                }
            }

            if (trigger_down_blocked_.exchange(
                    false,
                    std::memory_order_acq_rel
                )) {
                return 1;
            }
        }

        return CallNextHookEx(
            nullptr,
            hook_code,
            hook_message,
            hook_data
        );
    }

    void CaptureBinding(
        TriggerType type,
        int code
    ) noexcept {
        if (!capture_mode_.load(std::memory_order_acquire)) {
            return;
        }

        int expected_state = 0;

        if (!captured_state_.compare_exchange_strong(
                expected_state,
                1,
                std::memory_order_acq_rel,
                std::memory_order_acquire
            )) {
            return;
        }

        captured_type_.store(
            static_cast<int>(type),
            std::memory_order_relaxed
        );

        captured_code_.store(
            code,
            std::memory_order_relaxed
        );

        captured_state_.store(
            2,
            std::memory_order_release
        );

        capture_mode_.store(
            false,
            std::memory_order_release
        );
    }

    void SignalStartup(bool success) noexcept {
        {
            std::lock_guard<std::mutex> startup_lock(startup_mutex_);

            startup_success_ = success;
            startup_complete_ = true;
        }

        startup_cv_.notify_all();
    }

    void HookThreadMain() noexcept {
        MSG message{};

        PeekMessageW(
            &message,
            nullptr,
            WM_USER,
            WM_USER,
            PM_NOREMOVE
        );

        hook_thread_id_.store(
            GetCurrentThreadId(),
            std::memory_order_release
        );

        HINSTANCE module = GetModuleHandleW(nullptr);

        if (module == nullptr) {
            running_.store(false, std::memory_order_release);
            SignalStartup(false);

            hook_thread_id_.store(
                0,
                std::memory_order_release
            );

            return;
        }

        keyboard_hook_ = SetWindowsHookExW(
            WH_KEYBOARD_LL,
            &InputHooks::KeyboardHookProc,
            module,
            0
        );

        mouse_hook_ = SetWindowsHookExW(
            WH_MOUSE_LL,
            &InputHooks::MouseHookProc,
            module,
            0
        );

        if (keyboard_hook_ == nullptr ||
            mouse_hook_ == nullptr) {
            if (keyboard_hook_ != nullptr) {
                UnhookWindowsHookEx(keyboard_hook_);
                keyboard_hook_ = nullptr;
            }

            if (mouse_hook_ != nullptr) {
                UnhookWindowsHookEx(mouse_hook_);
                mouse_hook_ = nullptr;
            }

            running_.store(false, std::memory_order_release);
            SignalStartup(false);

            hook_thread_id_.store(
                0,
                std::memory_order_release
            );

            return;
        }

        SignalStartup(true);

        while (running_.load(std::memory_order_acquire)) {
            const BOOL result = GetMessageW(
                &message,
                nullptr,
                0,
                0
            );

            if (result <= 0) {
                break;
            }

            TranslateMessage(&message);
            DispatchMessageW(&message);
        }

        if (keyboard_hook_ != nullptr) {
            UnhookWindowsHookEx(keyboard_hook_);
            keyboard_hook_ = nullptr;
        }

        if (mouse_hook_ != nullptr) {
            UnhookWindowsHookEx(mouse_hook_);
            mouse_hook_ = nullptr;
        }

        running_.store(false, std::memory_order_release);

        hook_thread_id_.store(
            0,
            std::memory_order_release
        );
    }

private:
    ClickEngine& engine_;

    std::atomic<bool> running_{false};

    std::atomic<int> trigger_type_{
        static_cast<int>(TriggerType::Keyboard)
    };

    std::atomic<int> trigger_code_{VK_F6};

    std::atomic<int> trigger_mode_{
        static_cast<int>(TriggerMode::Hold)
    };

    std::atomic<bool> block_original_input_{false};

    std::atomic<int> panic_key_{VK_F8};

    std::atomic<bool> trigger_down_{false};

    std::atomic<bool> trigger_down_blocked_{false};

    std::atomic<bool> capture_mode_{false};

    std::atomic<int> captured_state_{0};

    std::atomic<int> captured_type_{
        static_cast<int>(TriggerType::Keyboard)
    };

    std::atomic<int> captured_code_{0};

    std::thread hook_thread_;

    std::atomic<DWORD> hook_thread_id_{0};

    HHOOK keyboard_hook_{nullptr};
    HHOOK mouse_hook_{nullptr};

    std::mutex lifecycle_mutex_;

    std::mutex startup_mutex_;

    std::condition_variable startup_cv_;

    bool startup_complete_{false};
    bool startup_success_{false};

    inline static std::atomic<InputHooks*> active_instance_{nullptr};
};

} // namespace autoclicker
