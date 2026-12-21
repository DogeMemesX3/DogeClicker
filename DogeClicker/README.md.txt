# Portable Auto-Clicker

A lightweight, portable Windows auto-clicker written in C++20 using Win32, Direct3D 11, and Dear ImGui.

Designed for Windows 10 and Windows 11, with configurable click timing, randomized CPS, mouse-button selection, global keyboard and mouse triggers, named profiles, and a compact dark gaming-style interface.

## Features

### Click engine

- Configurable click speed from 1 to 200 CPS.
- CPS randomization.
- Adjustable click duty cycle from 5% to 95%.
- Configurable minimum hold-time floor from 0.5 ms to 40 ms.
- Left, right, and middle mouse-button injection.
- Dedicated high-priority worker thread.
- QueryPerformanceCounter-based timing.
- Hybrid Sleep and spin-wait scheduling.
- Automatic mouse-button release when clicking is stopped.

### Global hotkeys

- Low-level Windows keyboard and mouse hooks.
- Keyboard binding capture, including function keys, letters, modifiers, and numpad keys.
- Mouse binding capture for left, right, middle, X1, and X2 buttons.
- Hold and Toggle activation modes.
- Optional blocking of the original physical trigger input.
- Configurable emergency panic key, defaulting to F8.

### Profiles

Three built-in profiles:

- Default
- BedWars Bridge
- PvP Hit-Reg

Profiles can be created, selected, saved, and deleted. Settings are persisted in `config.ini` next to the executable.

### Interface

- Compact 460 × 390 logical-pixel window.
- Three tabs: Clicker, Keybinds, and Profiles.
- Dark obsidian and slate styling.
- Neon-green active status indicator.
- Live hold/release timing visualization.
- Custom minimize, close, and window-drag controls.
- Segoe UI typography with a built-in ImGui font fallback.
- Per-monitor DPI awareness.

## Portability and privacy

The application is designed to run without an installer.

The executable uses the statically linked MSVC runtime (`/MT`). Dear ImGui is compiled into the executable rather than loaded as an external runtime library.

The application is designed with the following runtime restrictions:

- No application network requests.
- No telemetry.
- No application Registry writes.
- No administrator elevation requirement.
- No application configuration outside its portable directory.
- Configuration stored in `config.ini` beside the executable.

The application uses Windows system components, including Win32, Direct3D 11, DXGI, multimedia timer functions, and Windows input hooks. These are operating-system components, not bundled third-party runtime DLLs.

**Important:** The directory containing the executable must be writable for profile persistence. A portable folder outside protected locations such as `Program Files` is recommended.

Dear ImGui is retrieved from its upstream repository during the build and compiled into the application. This is a build-time dependency, not an application runtime network dependency.

## How click timing works

The click engine uses `QueryPerformanceCounter` as its high-resolution timing source.

Each click cycle is divided into two periods:

1. **Hold:** The selected virtual mouse button is pressed.
2. **Release:** The matching UP event is sent.

The requested cycle period is calculated from the target CPS:

\[
T_{\text{cycle}} = \frac{1,000,000}{CPS}
\]

The requested hold duration is derived from the click duty cycle:

\[
T_{\text{hold}} =
T_{\text{cycle}} \times \frac{CDC}{100}
\]

The configured minimum hold-time floor is then applied, subject to the engine's maximum 95% hold-time limit. The remaining period becomes the release duration.

### Hybrid scheduler

The worker uses a hybrid waiting strategy:

1. QueryPerformanceCounter reads the current high-resolution timestamp.
2. For longer waits, the worker uses short `Sleep(1)` intervals.
3. As the target approaches, it stops requesting scheduler sleeps.
4. During the final short interval, it uses `_mm_pause()` while checking the timestamp.
5. The click event is injected when the target timestamp is reached.

The worker requests a 1 ms multimedia timer resolution while clicking is active and releases that request when clicking stops.

### Timing limitations

Windows is a general-purpose operating system. Other processes, interrupt activity, driver scheduling, and system load can affect the time at which a thread executes.

Consequently, QueryPerformanceCounter provides a high-resolution clock, but this design cannot promise exact microsecond execution, zero scheduling jitter, or hardware-level mouse injection.

`SendInput` injects Windows input events. It does not emulate a physical USB mouse or bypass application-level input restrictions.

The engine's existing variance setting is percentage-based internally. The interface converts the requested absolute CPS variance to a percentage, with the engine enforcing its existing 100% relative-variance cap. At low target CPS values, this can limit the effective variance below the requested absolute amount.

## Idle rendering and resource usage

The UI uses a message-driven rendering strategy.

When the window is minimized, hidden, occluded, or unfocused with the pointer outside it, the UI thread calls `WaitMessage()` rather than continuously rendering frames.

Window visibility is checked through DXGI's presentation test. When the interface is active or hovered, the application renders with:

```cpp
Present(1, 0);
```

This enables VSync presentation rather than an unrestricted render loop.

The click worker operates independently of the UI thread, so minimizing the interface does not interrupt an active click session.

**CPU usage qualification:** The UI thread can sleep while idle, but the previously defined click engine uses a `Sleep(1)` polling loop while inactive. Windows background services and the desktop compositor may also consume resources. Therefore, literal 0.0% total process CPU or GPU usage cannot be guaranteed.

## Building from source

### Requirements

- Windows 10 or Windows 11.
- Visual Studio 2022 with the Desktop development with C++ workload.
- MSVC C++20 compiler.
- CMake 3.24 or newer.
- Git.
- Internet access during the initial configuration to retrieve Dear ImGui through CMake FetchContent.

No administrator privileges are required for a normal build.

### 1. Clone the repository

```powershell
git clone https://github.com/YOUR_USERNAME/YOUR_REPOSITORY.git

cd YOUR_REPOSITORY
```

Replace the repository URL with your actual GitHub repository.

### 2. Configure the x64 Release build

Run from a Visual Studio Developer PowerShell or another environment with MSVC available:

```powershell
cmake -S . -B build -A x64 `
    -DCMAKE_BUILD_TYPE=Release `
    -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded
```

CMake retrieves Dear ImGui v1.91.8 and configures its source files for compilation.

### 3. Compile

```powershell
cmake --build build --config Release --parallel
```

The executable is produced at:

```text
build/
└── out/
    └── PortableAutoClicker.exe
```

### 4. Run

```powershell
.\build\out\PortableAutoClicker.exe
```

The application creates `config.ini` beside the executable when its configuration is saved.

## GitHub Actions automated builds

The repository includes:

```text
.github/
└── workflows/
    └── build.yml
```

The workflow builds the Release x64 executable on `windows-latest`.

### Automatic builds

Push your source changes to the configured `main` or `master` branch.

GitHub Actions will:

1. Check out the repository.
2. Configure CMake for x64.
3. Compile the Release executable.
4. Package the executable into a portable ZIP.
5. Upload the ZIP as a downloadable workflow artifact.

No Git tag is required to obtain the build artifact.

### Download the portable executable

1. Open your GitHub repository.
2. Select **Actions**.
3. Open the latest successful Windows Portable Build.
4. Find the Artifacts section.
5. Download `PortableAutoClicker-windows-x64`.

The ZIP contains:

```text
PortableAutoClicker-windows-x64.zip
└── PortableAutoClicker.exe
```

### Creating a GitHub Release

Push a version tag:

```powershell
git tag v1.0.0

git push origin v1.0.0
```

The workflow builds the application and attaches the portable ZIP to the corresponding GitHub Release.

A manual workflow dispatch can also specify a release tag.

## Project structure

```text
PortableAutoClicker/
│
├── .github/
│   └── workflows/
│       └── build.yml
│
├── src/
│   ├── app.manifest
│   ├── config.hpp
│   ├── click_engine.hpp
│   ├── input_hooks.hpp
│   └── main.cpp
│
├── CMakeLists.txt
└── README.md
```

`config.ini` is generated beside the executable when configuration is saved.

## Configuration

The configuration file contains an application section and named profile sections.

Example:

```ini
[App]
SelectedProfile=Default

[Profile:Default]
TargetCPS=12.000
CPSVariance=0.000
ClickDutyCycle=50.000
MinHoldFloorMs=4.000
TargetMouseButton=Left
TriggerType=0
TriggerCode=117
TriggerMode=Hold
BlockOriginalInput=false
PanicKey=119
AlwaysOnTop=false
```

Keyboard bindings use Windows virtual-key codes. Mouse trigger bindings use the application's defined mouse-button codes.

The application includes built-in defaults if no configuration file exists.

## Safety and cleanup

The application provides several cleanup paths:

- Releasing a Hold-mode trigger stops clicking.
- Switching clicking off requests a matching mouse UP event.
- The panic shortcut stops clicking and releases the injected button.
- Closing the application stops the hooks and click worker.
- The click worker performs final input cleanup when it exits.

Windows may still reject injected input events under certain security or integrity restrictions. No user-mode input injector can guarantee recovery from every possible operating-system failure.

The application does not install a driver, use kernel-mode input injection, or request administrator elevation.

## Development notes

- Keep configuration parsing separate from click scheduling.
- Keep input-hook callbacks short and free of file I/O.
- Preserve matching mouse DOWN and UP events.
- Forward original low-level hook arguments to `CallNextHookEx` for events that are not swallowed.
- Keep the ImGui interface independent from the click worker.
- Test behavior with both keyboard and mouse triggers.
- Test startup, panic, trigger release, window close, and profile switching.
- Verify the behavior of the input hooks on the Windows versions being supported.

## License

Choose and include a repository-level open-source license before distributing the project. Dear ImGui is distributed under its own upstream license; retain its license and copyright notices when distributing its source or compiled work.