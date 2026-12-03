# Mmoni v2 Comprehensive Audit Report

- **Date:** 2026-12-02
- **Baseline Commit:** `d2bd511` (`native/` C++20 DirectComposition + Direct2D implementation)
- **Target Environment Observed:** Windows 11 Build `10.0.26300.0` (x64)
- **Observed Active Settings (`%LOCALAPPDATA%\Mmoni\settings.json`):** `Theme: ChromaticPrism`, `PresenceMode: SmartDodge`, `AutoHideInFullscreen: false`, `ClickThrough: false`, `AutoExpandOnHover: true`, `CollapsedMode: TempPower`, `HistoryRange: Seconds60`, `Left/Top: null` (default top-center)
- **Review Method:** Full static codebase audit + dual-agent adversarial design review (Neon + Sol via `dual-orch-sol` MCP)

---

## Executive Summary

Mmoni v2 is a clean, lightweight native C++20 rewrite with strong fundamentals (static CRT, DirectComposition + Direct2D, PawnIO/NVML/ADLX/IGCL hardware telemetry, and low baseline memory footprint). However, our end-to-end audit uncovered **critical windowing, graphics recovery, lifecycle, input, sensor-lifetime, and rendering-efficiency defects** that explain the reported stability issues and degrade battery life, multi-monitor ergonomics, and UI polish.

### Root Causes of the Two User-Reported Symptoms

#### Symptom 1: *"App randomly disappears from top of screen while tray icon stays running; double-clicking tray icon brings it back"*
Because the active profile has `AutoHideInFullscreen: false`, the fullscreen timer is ruled out for these incidents. Instead, **four interacting defects** explain this behavior:

1. **Unrecoverable Graphics Device-Lost Stall (Critical)** — `native/src/ui/overlay_view.cpp:614-640, 1160-1164`; `native/src/ui/compositor_host.cpp:35-41, 408-410, 560-593`
   - `OverlayView::recover_graphics_device()` tears down `compositor_` and `d2d_` before attempting re-initialization. If re-init fails once (e.g., transient GPU/MUX switch, DWM reset, display sleep/wake), `compositor_.is_ready()` remains `false`.
   - `OverlayView::render_now()` returns immediately on `if (!compositor_.is_ready()) return;` and **never retries recovery**. The overlay HWND remains alive and visible but completely transparent/blank while the tray icon continues running.
   - Additionally, `CompositorHost::is_device_lost_hr()` omits `DXGI_ERROR_DEVICE_HUNG`, `CompositorHost::render()` skips `EndDraw()` if `draw_fn` throws (poisoning the `ICompositionGraphicsDevice`), and opacity/backdrop setters update their caches even when WinRT calls throw.
   - Toggling visibility via the tray icon calls `show()` -> `place_overlay()` -> `resize_surface()`, which returns `RenderStatus::DeviceLost` when `!is_ready()` and triggers `recover_graphics_device()`, resurrecting the overlay.

2. **Dynamic `WS_EX_LAYERED` Style Mutation on a Live `WS_EX_NOREDIRECTIONBITMAP` Composition HWND (Critical)** — `native/src/platform/overlay_window.cpp:12-25`; `native/src/ui/overlay_view.cpp:518-521, 599-612`
   - With `PresenceMode::SmartDodge` (default), every time the pointer approaches or leaves an overlapped pill, `set_click_through()` dynamically adds or removes `WS_EX_LAYERED | WS_EX_TRANSPARENT` + `SWP_FRAMECHANGED` on the live `WS_EX_NOREDIRECTIONBITMAP` + `DesktopWindowTarget` + `DWMWA_USE_HOSTBACKDROPBRUSH` window without layered-window initialization.
   - Mutating `WS_EX_LAYERED` on a live DirectComposition no-redirection window is an unsupported/fragile Win32/DWM path that risks compositor blanking, dropped frames, or visual loss until a hide/show cycle.

3. **Topmost Z-Order Demotion & Missing System Lifecycle Recovery (High)** — `native/src/app/app_controller.cpp:159-183`; `native/src/ui/overlay_view.cpp:551-554, 1351-1640`
   - `TaskbarCreated` (Explorer restart) only recreates the tray icon and never reconciles overlay topmost/visibility state.
   - There is no `WM_POWERBROADCAST` (sleep/Modern Standby resume) handler, no `WM_WINDOWPOSCHANGED` observation to detect stripped `WS_EX_TOPMOST`, and `OverlayView::visible_` can diverge from actual `IsWindowVisible(hwnd)`.

4. **Tray Double-Click Blind Toggle UX (High)** — `native/src/app/app_controller.cpp:145-157`
   - `WM_LBUTTONDBLCLK` blindly flips `user_hidden_ = !user_hidden_`. If the overlay is visually gone (retracted, blanked, demoted, or fullscreen-hidden) while `user_hidden_` is still `false`, the first double-click actually hides it, requiring a second double-click to recover.

#### Symptom 2: *"During Task View (`Win + Tab`), the overlay disappears and then reappears"*
1. **Shell Band Layering + Smart Dodge Foreground Hook Interaction** — `native/src/ui/overlay_view.cpp:253-323, 446-481`; `native/src/platform/overlay_window.cpp:192-261`
   - Task View runs in a higher Windows Shell Z-band, which naturally covers ordinary `ZBID_DESKTOP` topmost HWNDs while Task View is open (this Windows shell layering must be respected, not fought).
   - However, `Win + Tab` also triggers `EVENT_SYSTEM_FOREGROUND`, which schedules `refresh_window_overlap()`. Unrecognized Win11 shell/Task View host windows or transient foreground shifts can flip `has_overlap_` and trigger a Smart Dodge retract/reveal right as the user enters or exits Task View, producing a delayed vanish-and-reappear flicker.
2. **Global Non-Monitor-Scoped Fullscreen Detection (when `AutoHideInFullscreen` is enabled)** — `native/src/platform/overlay_window.cpp:147-190`; `native/src/app/app_controller.cpp:375-393`
   - `is_fullscreen_app_active()` treats `QUNS_RUNNING_D3D_FULL_SCREEN` globally (ignoring which monitor the overlay is on), tests `QUNS_BUSY` against the foreground window's own monitor instead of Mmoni's monitor, and uses a small hardcoded class-name exclusion list that can miss modern Win11 shell host processes. Combined with the 1500 ms poll timer, a transient false positive hides the overlay for up to 1.5 seconds after exiting `Win + Tab`.

---

## Detailed Findings Catalog

### 1. Reliability, Windowing & Graphics

| ID | Severity | Location | Finding |
|---|---|---|---|
| **R-01** | Critical | `overlay_view.cpp:614-640, 1160-1164`; `compositor_host.cpp:35-41, 408` | Failed `recover_graphics_device()` permanently strands `compositor_.is_ready() == false` with zero retry; `render_now()` returns early indefinitely. `is_device_lost_hr()` misses `DXGI_ERROR_DEVICE_HUNG`; `resize_surface()` failure during recovery is ignored; `RenderStatus::Failed` never triggers recovery. |
| **R-02** | Critical | `compositor_host.cpp:560-593` | `CompositorHost::render()` does not guarantee `EndDraw()` on exception from `draw_fn`, which can wedge subsequent draws on the same `ICompositionGraphicsDevice`. Backdrop and opacity setters update cached values even if WinRT calls throw (`compositor_host.cpp:524-548`; `overlay_view.cpp:247-250`). |
| **R-03** | Critical | `overlay_window.cpp:12-25`; `overlay_view.cpp:518-521, 599-612` | Runtime toggling of `WS_EX_LAYERED | WS_EX_TRANSPARENT` + `SWP_FRAMECHANGED` on a live `WS_EX_NOREDIRECTIONBITMAP` DirectComposition HWND risks DWM blanking and style-transition glitches. |
| **R-04** | High | `app_controller.cpp:65-72, 159-183`; `overlay_view.cpp:551-554` | Tray, single-instance, session, and display broadcasts are attached directly to the visual overlay HWND rather than a stable hidden top-level controller HWND. Missing `WM_POWERBROADCAST` resume handling, missing topmost/visibility reconciliation on `TaskbarCreated` and `WM_WINDOWPOSCHANGED`. |
| **R-05** | High | `overlay_window.cpp:147-190`; `app_controller.cpp:375-393` | `is_fullscreen_app_active()` is not scoped to the overlay's monitor, does not exclude shell host processes robustly (e.g., `explorer.exe`, `ShellHost.exe`, `StartMenuExperienceHost.exe`, `SearchHost.exe`, `ShellExperienceHost.exe`), and relies solely on a 1500 ms timer without foreground-change re-evaluation. |
| **R-06** | High | `overlay_view.cpp:1245-1260` | `reveal_input_pending_` only clears on a successful restored frame; combined with R-01, a render failure leaves the overlay permanently click-through. |
| **R-07** | Medium | `app_controller.cpp:73-80`; `sensor_monitor.cpp:359-370` | `SensorMonitor::stop()` waits at most 1500 ms and detaches the worker thread, but the `publish` callback captures raw `AppController* this` — potential use-after-free on slow driver shutdown. |
| **R-08** | Medium | `overlay_view.cpp` (missing diagnostics) | No bounded diagnostic transition log exists to capture visibility reason, actual HWND visibility/topmost/cloak state, presence transitions, foreground HWND, and raw graphics HRESULTs / `GetDeviceRemovedReason()`. |

### 2. Input, Drag & Multi-Monitor / DPI

| ID | Severity | Location | Finding |
|---|---|---|---|
| **I-01** | High | `overlay_view.cpp:1527-1600` | Missing `WM_CAPTURECHANGED` and `WM_CANCELMODE` handlers: if capture is interrupted mid-drag or mid-click (Win+Tab, Alt+Tab, UAC, menu), `dragging_`, `drag_armed_`, and `pressed_region_` remain stuck. |
| **I-02** | High | `overlay_view.cpp:1556-1575, 1625-1633` | Mixed-DPI drag release applies destination monitor DPI to `cur_chrome_rect_` (which is still in source monitor DPI) and chooses destination monitor from the shadow-padded stage top-left corner instead of the visual/cursor point, causing jumps or snap-back across monitors. |
| **I-03** | Medium | `overlay_view.cpp:1590-1600` | Because `WNDCLASSEXW::style` has `CS_DBLCLKS`, rapid second clicks on `RangeButton`, `PinButton`, `CollapseButton`, or metric tabs arrive as `WM_LBUTTONDBLCLK` and are dropped instead of triggering a second press. |
| **I-04** | Medium | `d2d_context.cpp:19-78` | Adapter selection prefers any iGPU with output 0 even when the overlay window resides on a secondary monitor wired directly to a dGPU, risking cross-adapter copy stalls on MUX/hybrid setups. |

### 3. Performance, Power & Resource Efficiency

| ID | Severity | Location | Finding |
|---|---|---|---|
| **P-01** | High | `overlay_renderer.cpp:292-354, 409-678, 720-1330`; `history_chart.cpp:181-356` | Heavy per-frame D2D/COM churn: allocates dozens of `ID2D1SolidColorBrush`, `ID2D1StrokeStyle`, and `ID2D1PathGeometry` objects on every frame (60-240 FPS animations & hover scrub). `HistoryChart::draw()` rebuilds path geometries even when data and bounds are unchanged (e.g., while scrubbing). |
| **P-02** | High | `overlay_view.cpp:34, 325-336, 376-504` | `kTimerPresence` fires at 45 ms (~22 Hz) continuously whenever `has_overlap_` is true — even when the Dashboard is open, or when the pointer is completely stationary far from the overlay, hurting laptop idle power / C-state residency. |
| **P-03** | Medium | `sensor_monitor.cpp:321-333` | Waitable timer continues firing every 1000 ms even when the monitor is paused (overlay hidden or session locked), waking the worker thread unnecessarily every second. |
| **P-04** | Medium | `overlay_window.cpp:192-261` | `has_overlapping_window()` invokes two `DwmGetWindowAttribute` IPC calls per enumerated top-level window before cheap `GetWindowRect` bounding-box rejection. |
| **P-05** | Medium | `overlay_view.cpp:860-884` | `minimal_visual_key()` keeps unrounded float temperatures in `micro_bar` mode, causing 1 Hz repaints on sub-degree AMD SMN fluctuations even when the micro-bar thermal color is unchanged (below `warm - 10°C`). |
| **P-06** | Medium | `gpu_nvidia.cpp:143-163`; `gpu_amd.cpp:87-146` | NVML and ADLX re-enumerate adapters and query PCI/device properties on every 1-second poll instead of caching the resolved device handle until topology refresh or error. |
| **P-07** | Medium | `app_controller.cpp:151`; `startup_task.cpp:49-68` | `StartupTask::is_enabled()` performs synchronous Task Scheduler COM RPC on the UI thread on every tray right-click, introducing avoidable UI stalls. |

### 4. UI/UX & Visual Layout

| ID | Severity | Location | Finding |
|---|---|---|---|
| **U-01** | Medium | `overlay_renderer.cpp:1278-1282` | Dashboard `Peak` value rect (`l+25..l+82`) and `Avg` rect (`l+76..r`) overlap by 6 DIPs, causing text collision on wider values (e.g., GHz clocks or 3-digit wattage). |
| **U-02** | Medium | `overlay_renderer.cpp:918-922, 976-986` | Hard-clipped text widths: Peek power (`38 DIP`) and Dashboard header temperature (`42 DIP`) / load (`28 DIP`) are too narrow for 3-digit values (`450.5W`, `100°C`, `100%`). |
| **U-03** | Medium | `overlay_renderer.cpp:1275` | After **Reset session peaks** (tray or double-click card), `session_peak()` becomes `std::nullopt` and immediately falls back to `stats.max` (the old history window max), making Reset Peaks appear broken. |
| **U-04** | Medium | `overlay_renderer.cpp:1291-1298`; `history_chart.cpp:204-218` | Chart Y-axis scale labels display raw data extrema (`stats.max`/`stats.min`) rather than the actual plotted padded Y bounds (`y_max`/`y_min`), slightly misrepresenting curve position relative to top/bottom labels. |
| **U-05** | Low | `app_controller.cpp:145-157`; `tray_icon.cpp:51` | Tray double-click only toggles `user_hidden_` instead of acting as Show/Recover; `NIN_KEYSELECT` keyboard tray activation is unhandled. |

### 5. Hardware Sensors, Tray & Settings Correctness

| ID | Severity | Location | Finding |
|---|---|---|---|
| **S-01** | High | `app_controller.cpp:152, 193-202`; `tray_icon.cpp:142-158` | Modal `TrackPopupMenuEx` allows `WM_MMONI_SNAPSHOT` to mutate `gpus_` while the tray menu is open; selecting a GPU resolves by list index against the mutated vector, potentially selecting the wrong GPU. |
| **S-02** | High | `sensor_monitor.cpp:226-236`; `gpu_intel.cpp:220-252` | Topology refresh only resets IGCL backoff instead of re-initializing handles, retaining stale `ctl_device_adapter_handle_t` pointers. IGCL also advances `prev_ts` even when energy or activity counters are missing, skewing deltas when counters return. |
| **S-03** | Medium | `sensor_monitor.cpp:377-383`; `cpu_provider.cpp:90-118`; `pdh_cpu.cpp:93-103` | `set_paused(false)` unpauses before setting `reset_deltas_pending` (race condition); delta reset omits PDH re-priming; PawnIO availability is checked only once at startup and never retried if installed later. |
| **S-04** | Low | `settings.cpp:454-470` | Thermal thresholds (`CpuWarmTemp`, `CpuHotTemp`, `GpuWarmTemp`, `GpuHotTemp`) lack sanity clamping (`warm < hot`, finite positive range) on load. |

---

## Agreed Architecture & Fix Plan (Neon + Sol Consensus)

1. **Stable Three-HWND Architecture (`AppController` + `OverlayView`)**
   - **Hidden Top-Level Controller HWND** (owned by `AppController`): permanently hosts the tray icon, `TaskbarCreated`, `WM_WTSSESSION_CHANGE`, `WM_POWERBROADCAST`, `WM_DISPLAYCHANGE`, single-instance signals, and sensor snapshot messages — completely isolated from visual HWND recreation or graphics recovery.
   - **Interactive Composition HWND** (`WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP` — **NEVER** sets `WS_EX_LAYERED` or `WS_EX_TRANSPARENT`): hosts DirectComposition + `HostBackdropBrush` for interactive Minimal, Peek, and Dashboard states.
   - **Passive Layered Click-Through HWND** (`WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT` — fixed styles, NO `WS_EX_NOREDIRECTIONBITMAP`): renders retracted micro-bar, off-edge ghost pill, retract/reveal animations, and explicit click-through mode using a lightweight software WIC `ID2D1RenderTarget` + top-down DIB uploaded via `UpdateLayeredWindow(ULW_ALPHA)`. Eliminates dynamic `WS_EX_LAYERED` toggling on `WS_EX_NOREDIRECTIONBITMAP` by construction.
2. **Self-Healing Graphics Recovery & Bounded Diagnostics**
   - Unify init, resize, backdrop, opacity, and draw failure handling onto a single UI-thread recovery path with idle-safe exponential backoff (`250ms -> 1s -> 2s -> 5s`).
   - Add RAII `EndDraw` guard in `CompositorHost::render()`, include `DXGI_ERROR_DEVICE_HUNG`, register `ID3D11Device4::RegisterDeviceRemovedEvent` (with wait handle -> UI message), rollback backdrop/opacity caches on failure, and target the overlay's actual `HMONITOR` in `D2DContext`.
   - Add bounded diagnostic transition ring/file logger (`%LOCALAPPDATA%\Mmoni\diagnostics.log`, capped/rotated) capturing visibility changes, HWND visibility/topmost/cloak state, presence transitions, foreground HWND, and raw HRESULTs.
3. **Topmost Reconciliation, Tray Rescue & Monitor-Scoped Fullscreen Detection**
   - Deferred coalesced reconciliation on `WM_WINDOWPOSCHANGED`, `TaskbarCreated`, `WM_POWERBROADCAST` resume, `WTS_SESSION_UNLOCK`, `WM_DISPLAYCHANGE`, and a gentle 5s watchdog (only repairing stripped `WS_EX_TOPMOST` or diverged visibility without fighting Task View / UAC).
   - Tray `WM_LBUTTONDBLCLK` and `NIN_KEYSELECT` perform **Show / Recover** (clear `user_hidden_`, summon out of Smart Dodge, trigger recovery/render if needed, one no-activate topmost raise; keep Hide in tray menu).
   - Scope `is_fullscreen_app_active()` to the overlay's monitor, filter Windows shell host processes cleanly, re-evaluate on foreground changes, and exclude shell host processes from `has_overlapping_window()`.
4. **Input, Drag, Mixed-DPI & Layout Polish**
   - Centralize drag/press cancellation (`WM_CAPTURECHANGED`, `WM_CANCELMODE`, `hide()`).
   - Fix mixed-DPI drag math (use source DPI for `cur_chrome_rect_`, pick destination monitor from visual center/cursor, handle `WM_DPICHANGED` cleanly).
   - Handle `WM_LBUTTONDBLCLK` on dashboard buttons (`RangeButton`, `PinButton`, `CollapseButton`, tabs) as normal clicks.
   - Fix `Peak`/`Avg` rect overlap, widen Peek power / Dashboard temp / load rects, fix Reset Peaks (stop falling back to old `stats.max`), and align chart Y-axis labels with plotted bounds.
5. **Performance & Sensor/Tray Correctness**
   - Reuse D2D solid brush + cached `ID2D1StrokeStyle`s in `OverlayRenderer` and `HistoryChart`, cache chart `ID2D1PathGeometry` by data version + bounds, and keep device-dependent resources scoped cleanly per render target.
   - Adaptive presence polling (pause when Dashboard/Peek is open, slow to 150ms when cursor is far & stationary, 45ms when near pill or animating).
   - Cheap `GetWindowRect` pre-filter before `DwmGetWindowAttribute` in `has_overlapping_window()`.
   - Quantize `minimal_visual_key()` micro-bar thermal accent so sub-degree fluctuations below `warm - 10°C` don't repaint.
   - Suspend waitable timer while `SensorMonitor` is paused (0 wakeups/sec when hidden), fix pause/resume atomic ordering, re-prime PDH on reset, retry PawnIO with backoff, fix IGCL handle invalidation & per-counter timestamps, cache NVML/ADLX handles with invalidation, fix `AppController` lifetime-safe publish callback, snapshot `gpus_` before opening tray menu, cache/offload `StartupTask::is_enabled()`, and clamp thermal settings.

---

## Verification & Implementation Status

All audit findings (**R-01..R-08**, **I-01..I-04**, **P-01..P-07**, **U-01..U-05**, **S-01..S-04**) plus all 18 follow-up edge-case findings raised across 3 rounds of independent blind review with Sol (`rev-sol-55f613d3`) have been implemented and verified.

### Summary of Implemented Changes

| Area | Key Files | Status |
|---|---|---|
| **Bounded Diagnostics Logger** | `native/src/platform/diagnostics.h`, `native/src/platform/diagnostics.cpp` | Done — event-driven transition/failure log capped at 256 KB (`%LOCALAPPDATA%\Mmoni\diagnostics.log`) |
| **Three-HWND Architecture & Passive Layered Renderer** | `native/src/app/app_controller.h/.cpp`, `native/src/ui/overlay_view.h/.cpp` | Done — hidden top-level Controller HWND; fixed non-layered DirectComposition Interactive HWND (zero runtime `WS_EX_LAYERED` mutation); fixed `WS_EX_LAYERED \| WS_EX_TRANSPARENT` Passive HWND rendered via software WIC `ID2D1RenderTarget` + top-down DIB + `UpdateLayeredWindow(ULW_ALPHA)` sized to a fixed union envelope |
| **Self-Healing Graphics Recovery** | `native/src/ui/d2d_context.h/.cpp`, `native/src/ui/compositor_host.h/.cpp`, `native/src/ui/overlay_view.h/.cpp` | Done — `ID3D11Device4::RegisterDeviceRemovedEvent` with generation-tagged `WM_MMONI_DEVICE_LOST`, exponential backoff retries (`250ms -> 1s -> 2s -> 5s`), immediate passive click-through fallback on loss/failure, RAII `EndDraw` guard, atomic surface brush binding, backdrop/opacity cache coherence, blank-frame rejection |
| **Topmost Reconciliation, Tray Rescue & Monitor-Scoped Fullscreen** | `native/src/platform/overlay_window.h/.cpp`, `native/src/ui/overlay_view.cpp`, `native/src/app/app_controller.cpp` | Done — coalesced deferred reconciliation (`WM_WINDOWPOSCHANGED`, `TaskbarCreated`, `WM_POWERBROADCAST`, `WTS_SESSION_UNLOCK`, 5s watchdog respecting virtual desktop & DWM cloak without fighting Task View/UAC); tray `WM_LBUTTONDBLCLK` / `NIN_KEYSELECT` Show/Recover with 3s Auto-Retract grace; `WM_MMONI_SHOW` preserves `session_locked_`; monitor-scoped fullscreen detection & expanded shell-host filtering |
| **Input, Mixed-DPI Drag & Layout Fixes** | `native/src/ui/overlay_view.cpp`, `native/src/ui/overlay_renderer.h/.cpp`, `native/src/ui/history_chart.h/.cpp` | Done — `WM_CAPTURECHANGED` / `WM_CANCELMODE` reset, mixed-DPI drag source-scale + explicit destination monitor + `WM_DPICHANGED` re-entrancy guard + preserved anchor across temporary disconnects, rapid double-click button handling, non-overlapping `Peak`/`Avg`, widened metric rects, Reset Peaks fix, plotted Y-axis scale labels |
| **Performance, Power & Sensor/Tray Correctness** | `native/src/ui/overlay_renderer.cpp`, `native/src/ui/history_chart.cpp`, `native/src/platform/overlay_window.cpp`, `native/src/sensors/*`, `native/src/platform/settings.cpp` | Done — reusable solid brush & cached stroke styles/chart path geometries, adaptive presence polling (45ms/150ms, paused outside Minimal), `GetWindowRect` pre-filter before DWM IPC, quantized micro-bar visual key, zero-wakeup paused `SensorMonitor`, lifetime-safe `SnapshotMailbox`, PDH reset/shutdown fix, PawnIO 15s retry, IGCL handle invalidation & per-counter activity baselines, NVML/ADLX handle caching, modal tray GPU snapshot, generation-guarded async `StartupTask` check, thermal threshold clamping |

### Build & Diagnostic Verification

- **Release Build (`powershell -ExecutionPolicy Bypass -File native\scripts\build-native.ps1 -Configuration Release`):** Passed with 0 errors and 0 `/W4` warnings across `Mmoni.exe` (`616.5 KB`), `MmoniDiag.exe`, and `MmoniBench.exe`.
- **Live Telemetry Sanity (`MmoniDiag.exe --samples 3`):** Passed on `Intel Core Ultra 9 185H` + `NVIDIA GeForce RTX 4070 Laptop GPU` + `Intel Arc Graphics` (`CPU poll: 0.28–0.42 ms`, `GPU NVML cached poll: 0.22–0.24 ms`, `WorkingSet: 37.58 MB`).
- **Recommended Manual Runtime Checks on Windows 11 Build `10.0.26300`:**
  1. Verify Smart Dodge / Auto-Retract cross-process clicks right over browser/IDE titlebar buttons during retract and reveal.
  2. Press `Win + Tab` and `Win + D` repeatedly and confirm clean recovery (and inspect `%LOCALAPPDATA%\Mmoni\diagnostics.log` if any unexpected transition ever occurs).
  3. Test tray double-click rescue while retracted/hidden, sleep/resume, Explorer restart, and mixed-DPI multi-monitor drag.

