#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <mmsystem.h>
#include <intrin.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "config.hpp"

namespace autoclicker {

class ClickEngine {
public:
    ClickEngine() noexcept = default;

    ClickEngine(const ClickEngine&) = delete;
    ClickEngine& operator=(const ClickEngine&) = delete;

    ~ClickEngine() {
        Shutdown();
    }

    bool Start() noexcept {
        std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);

        if (running_.load(std::memory_order_acquire)) {
            return true;
        }

        if (wake_event_ == nullptr) {
            wake_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        }

        try {
            running_.store(true, std::memory_order_release);
            worker_ = std::thread(&ClickEngine::WorkerMain, this);
            return true;
        } catch (...) {
            running_.store(false, std::memory_order_release);
            return false;
        }
    }

    void Shutdown() noexcept {
        std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);

        running_.store(false, std::memory_order_release);
        SetActive(false);

        if (wake_event_ != nullptr) {
            SetEvent(wake_event_);
        }

        if (worker_.joinable()) {
            try {
                worker_.join();
            } catch (...) {
            }
        }

        if (wake_event_ != nullptr) {
            CloseHandle(wake_event_);
            wake_event_ = nullptr;
        }

        ReleaseMouseButton();
    }

    void UpdateSettings(const ClickProfile& profile) noexcept {
        const double cps = std::isfinite(profile.target_cps)
            ? std::clamp(profile.target_cps, 1.0, 200.0)
            : 12.0;

        const double variance = std::isfinite(profile.cps_variance)
            ? std::clamp(profile.cps_variance, 0.0, 100.0)
            : 0.0;

        // Allow 0% duty cycle through 95%.
        const double duty = std::isfinite(profile.click_duty_cycle)
            ? std::clamp(profile.click_duty_cycle, 0.0, 95.0)
            : 50.0;

        // Allow 0 ms hold floor.
        const double hold_floor =
            std::isfinite(profile.min_hold_floor_ms)
                ? std::clamp(profile.min_hold_floor_ms, 0.0, 40.0)
                : 0.0;

        target_cps_.store(cps, std::memory_order_relaxed);
        cps_variance_.store(variance, std::memory_order_relaxed);
        click_duty_cycle_.store(duty, std::memory_order_relaxed);
        min_hold_floor_ms_.store(hold_floor, std::memory_order_relaxed);

        target_mouse_button_.store(
            static_cast<int>(profile.target_mouse_button),
            std::memory_order_relaxed
        );
    }

    void SetActive(bool enabled) noexcept {
        std::lock_guard<std::mutex> control_lock(control_mutex_);
        SetActiveLocked(enabled);
    }

    void ToggleActive() noexcept {
        std::lock_guard<std::mutex> control_lock(control_mutex_);

        const bool currently_active =
            active_.load(std::memory_order_acquire);

        SetActiveLocked(!currently_active);
    }

    void PanicStop() noexcept {
        SetActive(false);
    }

    bool IsRunning() const noexcept {
        return running_.load(std::memory_order_acquire);
    }

    bool IsActive() const noexcept {
        return active_.load(std::memory_order_acquire);
    }

private:
    void SetActiveLocked(bool enabled) noexcept {
        if (enabled &&
            !running_.load(std::memory_order_acquire)) {
            enabled = false;
        }

        const bool was_active =
            active_.exchange(enabled, std::memory_order_acq_rel);

        if (enabled && !was_active) {
            const MMRESULT result = timeBeginPeriod(1);

            if (result == TIMERR_NOERROR) {
                timer_resolution_active_ = true;
            }
        }

        if (!enabled) {
            if (timer_resolution_active_) {
                timeEndPeriod(1);
                timer_resolution_active_ = false;
            }

            ReleaseMouseButton();
        }

        if (wake_event_ != nullptr) {
            SetEvent(wake_event_);
        }
    }

    static std::mt19937& ThreadRandomGenerator() {
        thread_local std::mt19937 generator = [] {
            std::array<std::uint32_t, 4> seed_values{};

            LARGE_INTEGER counter{};
            QueryPerformanceCounter(&counter);

            seed_values[0] = static_cast<std::uint32_t>(
                counter.QuadPart & 0xFFFFFFFFULL
            );

            seed_values[1] = static_cast<std::uint32_t>(
                (static_cast<unsigned long long>(counter.QuadPart) >> 32) &
                0xFFFFFFFFULL
            );

            seed_values[2] = GetCurrentThreadId();
            seed_values[3] = static_cast<std::uint32_t>(GetTickCount64());

            try {
                std::random_device random_device;
                seed_values[0] ^= random_device();
                seed_values[1] ^= random_device();
                seed_values[2] ^= random_device();
                seed_values[3] ^= random_device();
            } catch (...) {
            }

            std::seed_seq seed_sequence(
                seed_values.begin(),
                seed_values.end()
            );

            return std::mt19937(seed_sequence);
        }();

        return generator;
    }

    static double RandomizedCps(
        double target_cps,
        double variance_percent
    ) {
        if (variance_percent <= 0.0) {
            return target_cps;
        }

        std::uniform_real_distribution<double> distribution(
            -variance_percent,
            variance_percent
        );

        const double offset = distribution(ThreadRandomGenerator());

        return std::clamp(
            target_cps * (1.0 + offset / 100.0),
            1.0,
            200.0
        );
    }

    static LONGLONG MicrosecondsToTicks(
        double microseconds,
        LONGLONG frequency
    ) noexcept {
        const long double ticks =
            static_cast<long double>(microseconds) *
            static_cast<long double>(frequency) /
            1000000.0L;

        if (ticks <= 0.0L) {
            return 0;
        }

        const long double max_ticks =
            static_cast<long double>(
                (std::numeric_limits<LONGLONG>::max)()
            );

        if (ticks >= max_ticks) {
            return (std::numeric_limits<LONGLONG>::max)();
        }

        // Round to the nearest tick instead of truncating to reduce
        // cumulative timing bias.
        return static_cast<LONGLONG>(ticks + 0.5L);
    }

    bool WaitUntil(
        LONGLONG deadline,
        LONGLONG frequency
    ) const noexcept {
        for (;;) {
            if (!running_.load(std::memory_order_acquire) ||
                !active_.load(std::memory_order_acquire)) {
                return false;
            }

            LARGE_INTEGER current{};

            if (!QueryPerformanceCounter(&current)) {
                return false;
            }

            const LONGLONG remaining_ticks =
                deadline - current.QuadPart;

            if (remaining_ticks <= 0) {
                return true;
            }

            const double remaining_microseconds =
                static_cast<double>(remaining_ticks) *
                1000000.0 /
                static_cast<double>(frequency);

            if (remaining_microseconds > 3000.0) {
                Sleep(1);
                continue;
            }

            _mm_pause();
        }
    }

    static DWORD MouseDownFlag(MouseButton button) noexcept {
        switch (button) {
            case MouseButton::Right:
                return MOUSEEVENTF_RIGHTDOWN;

            case MouseButton::Middle:
                return MOUSEEVENTF_MIDDLEDOWN;

            case MouseButton::Left:
            default:
                return MOUSEEVENTF_LEFTDOWN;
        }
    }

    static DWORD MouseUpFlag(MouseButton button) noexcept {
        switch (button) {
            case MouseButton::Right:
                return MOUSEEVENTF_RIGHTUP;

            case MouseButton::Middle:
                return MOUSEEVENTF_MIDDLEUP;

            case MouseButton::Left:
            default:
                return MOUSEEVENTF_LEFTUP;
        }
    }

    bool InjectMouseButton(bool down) noexcept {
        std::lock_guard<std::mutex> input_lock(input_mutex_);

        if (down) {
            if (!running_.load(std::memory_order_acquire) ||
                !active_.load(std::memory_order_acquire) ||
                virtual_button_down_) {
                return false;
            }

            const int raw_button =
                target_mouse_button_.load(std::memory_order_relaxed);

            MouseButton button = MouseButton::Left;

            if (raw_button == static_cast<int>(MouseButton::Right)) {
                button = MouseButton::Right;
            } else if (raw_button ==
                       static_cast<int>(MouseButton::Middle)) {
                button = MouseButton::Middle;
            }

            INPUT input{};
            input.type = INPUT_MOUSE;
            input.mi.dwFlags = MouseDownFlag(button);

            const UINT sent = SendInput(1, &input, sizeof(INPUT));

            if (sent != 1) {
                return false;
            }

            held_mouse_button_ = button;
            virtual_button_down_ = true;
            return true;
        }

        if (!virtual_button_down_) {
            return true;
        }

        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = MouseUpFlag(held_mouse_button_);

        const UINT sent = SendInput(1, &input, sizeof(INPUT));

        if (sent != 1) {
            return false;
        }

        virtual_button_down_ = false;
        return true;
    }

    void ReleaseMouseButton() noexcept {
        InjectMouseButton(false);
    }

    void WorkerMain() noexcept {
        SetThreadPriority(
            GetCurrentThread(),
            THREAD_PRIORITY_HIGHEST
        );

        LARGE_INTEGER frequency{};

        if (!QueryPerformanceFrequency(&frequency) ||
            frequency.QuadPart <= 0) {
            running_.store(false, std::memory_order_release);
            SetActive(false);
            return;
        }

        LARGE_INTEGER next_cycle_start{};
        bool has_schedule = false;

        while (running_.load(std::memory_order_acquire)) {
            if (!active_.load(std::memory_order_acquire)) {
                has_schedule = false;

                // Block until activated or shutdown instead of polling Sleep(1).
                // ~0% CPU when idle; SetActive() signals wake_event_.
                if (wake_event_ != nullptr) {
                    WaitForSingleObject(wake_event_, 100);
                } else {
                    Sleep(1);
                }
                continue;
            }

            const double target_cps = std::clamp(
                target_cps_.load(std::memory_order_relaxed),
                1.0,
                200.0
            );

            const double variance = std::clamp(
                cps_variance_.load(std::memory_order_relaxed),
                0.0,
                100.0
            );

            const double duty_cycle = std::clamp(
                click_duty_cycle_.load(std::memory_order_relaxed),
                0.0,
                95.0
            );

            const double hold_floor_ms = std::clamp(
                min_hold_floor_ms_.load(std::memory_order_relaxed),
                0.0,
                40.0
            );

            const double randomized_cps =
                RandomizedCps(target_cps, variance);

            const double period_us =
                1000000.0 / randomized_cps;

            const double requested_hold_us =
                period_us * duty_cycle / 100.0;

            const double floor_hold_us =
                hold_floor_ms * 1000.0;

            const double maximum_hold_us = period_us * 0.95;

            // 0% duty cycle + 0 ms floor means 0 us hold.
            const double hold_us = std::clamp(
                (std::max)(requested_hold_us, floor_hold_us),
                0.0,
                maximum_hold_us
            );

            const LONGLONG period_ticks =
                MicrosecondsToTicks(period_us, frequency.QuadPart);

            const LONGLONG hold_ticks =
                MicrosecondsToTicks(hold_us, frequency.QuadPart);

            LARGE_INTEGER now{};

            if (!QueryPerformanceCounter(&now)) {
                Sleep(1);
                continue;
            }

            // Initialize or resync the schedule if we just became active or
            // have fallen more than one full period behind.
            if (!has_schedule ||
                now.QuadPart > next_cycle_start.QuadPart + period_ticks) {
                next_cycle_start = now;
                has_schedule = true;
            }

            const LARGE_INTEGER cycle_start = next_cycle_start;
            next_cycle_start.QuadPart += period_ticks;

            const LONGLONG cycle_deadline =
                cycle_start.QuadPart + period_ticks;

            // If the scheduled start is still in the future, wait for it.
            if (cycle_start.QuadPart > now.QuadPart) {
                if (!WaitUntil(cycle_start.QuadPart, frequency.QuadPart)) {
                    ReleaseMouseButton();
                    continue;
                }
            }

            if (!InjectMouseButton(true)) {
                ReleaseMouseButton();
                WaitUntil(cycle_deadline, frequency.QuadPart);
                continue;
            }

            // Measure hold duration from the actual down event so duty cycle
            // stays accurate even if the down injection was slightly delayed.
            LARGE_INTEGER down_time{};
            if (!QueryPerformanceCounter(&down_time)) {
                down_time = cycle_start;
            }

            const LONGLONG hold_deadline =
                down_time.QuadPart + hold_ticks;

            if (!WaitUntil(hold_deadline, frequency.QuadPart)) {
                ReleaseMouseButton();
                continue;
            }

            if (!InjectMouseButton(false)) {
                ReleaseMouseButton();
            }

            if (!WaitUntil(cycle_deadline, frequency.QuadPart)) {
                ReleaseMouseButton();
            }
        }

        ReleaseMouseButton();
    }

private:
    std::atomic<bool> running_{false};
    std::atomic<bool> active_{false};

    std::atomic<double> target_cps_{12.0};
    std::atomic<double> cps_variance_{0.0};
    std::atomic<double> click_duty_cycle_{50.0};
    std::atomic<double> min_hold_floor_ms_{0.0};

    std::atomic<int> target_mouse_button_{
        static_cast<int>(MouseButton::Left)
    };

    std::mutex control_mutex_;
    bool timer_resolution_active_{false};

    std::mutex input_mutex_;
    bool virtual_button_down_{false};
    MouseButton held_mouse_button_{MouseButton::Left};

    std::mutex lifecycle_mutex_;
    std::thread worker_;
    HANDLE wake_event_{nullptr};
};

} // namespace autoclicker
