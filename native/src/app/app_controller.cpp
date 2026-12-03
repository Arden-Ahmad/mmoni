#include "app/app_controller.h"
#include "platform/diagnostics.h"
#include "platform/overlay_window.h"
#include "platform/startup_task.h"

#include <objbase.h>
#include <shellapi.h>
#include <wtsapi32.h>
#include <thread>

namespace mmoni {

namespace {
constexpr wchar_t kControllerClassName[] = L"MmoniControllerWindow";
constexpr UINT_PTR kTimerFullscreen = 101;
constexpr UINT_PTR kTimerFullscreenDebounce = 102;
} // namespace

AppController::~AppController() {
    if (snapshot_mailbox_) {
        snapshot_mailbox_->alive.store(false, std::memory_order_release);
    }
    if (startup_mailbox_) {
        startup_mailbox_->alive.store(false, std::memory_order_release);
    }
    destroy_controller_window();
}

bool AppController::create_controller_window() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &AppController::controller_wnd_proc;
    wc.hInstance = instance_;
    wc.lpszClassName = kControllerClassName;
    RegisterClassExW(&wc);

    // Hidden top-level window (NOT HWND_MESSAGE) so it receives top-level broadcasts
    // like TaskbarCreated, WM_DISPLAYCHANGE, WM_POWERBROADCAST, and WM_WTSSESSION_CHANGE.
    controller_hwnd_ = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kControllerClassName,
        L"MmoniController",
        WS_POPUP,
        0, 0, 0, 0,
        nullptr, nullptr, instance_, this);
    return controller_hwnd_ != nullptr;
}

void AppController::destroy_controller_window() {
    if (controller_hwnd_) {
        DestroyWindow(controller_hwnd_);
        controller_hwnd_ = nullptr;
    }
}

LRESULT CALLBACK AppController::controller_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    AppController* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<AppController*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->controller_hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<AppController*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->handle_controller_message(msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void AppController::query_startup_state_async() {
    if (!controller_hwnd_) return;
    if (startup_mailbox_) {
        startup_mailbox_->alive.store(false, std::memory_order_release);
    }
    const uint64_t gen = ++startup_generation_;
    startup_mailbox_ = std::make_shared<StartupMailbox>();
    startup_mailbox_->controller_hwnd = controller_hwnd_;
    startup_mailbox_->generation = gen;
    auto box = startup_mailbox_;

    try {
        std::thread([box]() {
            const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            const bool enabled = StartupTask::is_enabled();
            if (SUCCEEDED(hr)) {
                CoUninitialize();
            }
            if (box->alive.load(std::memory_order_acquire) && box->controller_hwnd) {
                PostMessageW(box->controller_hwnd, WM_MMONI_STARTUP_CHECKED,
                             enabled ? 1u : 0u, static_cast<LPARAM>(box->generation));
            }
        }).detach();
    } catch (...) {
    }
}

int AppController::run(HINSTANCE instance, bool wait_for_instance) {
    instance_ = instance;
    elevated_ = is_process_elevated();

    if (!single_instance_.acquire(wait_for_instance ? 15000u : 0u)) {
        SingleInstance::try_signal_show();
        return 0;
    }

    Diagnostics::logf("app", "Starting Mmoni elevated=%d", elevated_ ? 1 : 0);

    if (elevated_) {
        StartupTask::migrate_legacy_if_needed();
    }

    settings_ = UserSettings::load();

    if (!create_controller_window()) {
        single_instance_.shutdown();
        return 1;
    }

    single_instance_.register_signals(controller_hwnd_);
    WTSRegisterSessionNotification(controller_hwnd_, NOTIFY_FOR_THIS_SESSION);
    tray_.create(controller_hwnd_, instance_, elevated_);
    query_startup_state_async();

    OverlayView::Callbacks cbs{};
    cbs.on_moved = [this](POINT pt) {
        UserSettings next = settings_;
        next.left = pt.x;
        next.top = pt.y;
        save_settings(next);
    };
    cbs.on_range_changed = [this](TimeRange range) {
        UserSettings next = settings_;
        next.history_range = range;
        save_settings(next);
    };
    cbs.on_foreground_changed = [this]() {
        if (controller_hwnd_ && settings_.auto_hide_in_fullscreen && !user_hidden_ && !session_locked_) {
            SetTimer(controller_hwnd_, kTimerFullscreenDebounce, 120, nullptr);
        }
    };

    overlay_ = std::make_unique<OverlayView>(settings_, elevated_, std::move(cbs));
    if (!overlay_->create(instance_)) {
        Diagnostics::logf("app", "OverlayView::create failed; continuing with tray icon active");
        overlay_.reset();
    } else {
        overlay_->show();
    }

    sync_fullscreen_timer();

    snapshot_mailbox_ = std::make_shared<SnapshotMailbox>();
    snapshot_mailbox_->controller_hwnd = controller_hwnd_;
    auto box = snapshot_mailbox_;

    monitor_ = std::make_unique<SensorMonitor>(settings_.gpu_id, [box](SensorSnapshot snap) {
        if (!box->alive.load(std::memory_order_acquire)) return;
        {
            std::lock_guard lock(box->mutex);
            box->pending = std::move(snap);
        }
        if (box->alive.load(std::memory_order_acquire) && box->controller_hwnd) {
            PostMessageW(box->controller_hwnd, WM_MMONI_SNAPSHOT, 0, 0);
        }
    });
    monitor_->start();

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    exiting_.store(true, std::memory_order_release);
    if (snapshot_mailbox_) {
        snapshot_mailbox_->alive.store(false, std::memory_order_release);
    }
    if (startup_mailbox_) {
        startup_mailbox_->alive.store(false, std::memory_order_release);
    }
    if (controller_hwnd_) {
        if (fullscreen_timer_active_) {
            KillTimer(controller_hwnd_, kTimerFullscreen);
            fullscreen_timer_active_ = false;
        }
        KillTimer(controller_hwnd_, kTimerFullscreenDebounce);
        WTSUnRegisterSessionNotification(controller_hwnd_);
    }
    if (monitor_) {
        monitor_->stop();
        monitor_.reset();
    }
    tray_.destroy();
    if (overlay_) {
        overlay_->destroy();
        overlay_.reset();
    }
    single_instance_.shutdown();
    destroy_controller_window();
    Diagnostics::logf("app", "Clean shutdown complete");
    return 0;
}

void AppController::rescue_or_show_overlay(bool from_tray) {
    if (exiting_.load(std::memory_order_acquire)) return;
    user_hidden_ = false;
    if (from_tray) {
        // Tray activation proves the user is interacting with an unlocked desktop session.
        session_locked_ = false;
    }

    if (settings_.auto_hide_in_fullscreen && overlay_ && !session_locked_) {
        fullscreen_hidden_ = OverlayWindowHelper::is_fullscreen_app_active(
            overlay_->interactive_hwnd(), overlay_->passive_hwnd(), overlay_->current_monitor());
    } else if (!settings_.auto_hide_in_fullscreen) {
        fullscreen_hidden_ = false;
    }

    sync_visibility_and_polling();

    if (overlay_ && !session_locked_ && !fullscreen_hidden_) {
        overlay_->rescue_and_summon();
    }
}

LRESULT AppController::handle_controller_message(UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_MMONI_SHOW) {
        rescue_or_show_overlay(false);
        return 0;
    }

    if (msg == WM_MMONI_EXIT) {
        request_exit();
        return 0;
    }

    if (msg == WM_MMONI_STARTUP_CHECKED) {
        if (static_cast<uint64_t>(lp) == startup_generation_) {
            startup_enabled_ = (wp != 0);
        }
        return 0;
    }

    if (msg == WM_MMONI_SNAPSHOT) {
        if (exiting_.load(std::memory_order_acquire) || !snapshot_mailbox_) return 0;
        std::optional<SensorSnapshot> snap;
        {
            std::lock_guard lock(snapshot_mailbox_->mutex);
            snap = std::move(snapshot_mailbox_->pending);
            snapshot_mailbox_->pending.reset();
        }
        if (snap.has_value()) {
            if (!snap->error.has_value()) {
                gpus_ = snap->gpus;
            }
            if (overlay_) {
                overlay_->display_snapshot(*snap);
            }
            if (!trimmed_working_set_) {
                trimmed_working_set_ = true;
                SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
            }
        }
        return 0;
    }

    if (msg == WM_MMONI_TRAY) {
        const UINT ev = LOWORD(lp);
        if (ev == WM_LBUTTONDBLCLK || ev == NIN_KEYSELECT) {
            // Show / Recover: restores hidden, retracted, blanked, or demoted overlay on one gesture.
            rescue_or_show_overlay(true);
        } else if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
            // Never block menu opening on Task Scheduler COM RPC; use the cached async state.
            const std::vector<GpuDevice> menu_gpus = gpus_;
            tray_.show_context_menu(settings_, !user_hidden_, startup_enabled_, menu_gpus, [this, &menu_gpus](UINT cmd) {
                on_tray_command(cmd, menu_gpus);
            });
        }
        return 0;
    }

    if (tray_.taskbar_created_msg() != 0 && msg == tray_.taskbar_created_msg()) {
        tray_.recreate();
        if (overlay_) {
            overlay_->handle_taskbar_recreated();
        }
        return 0;
    }

    if (msg == WM_WTSSESSION_CHANGE) {
        if (wp == WTS_SESSION_LOCK || wp == WTS_CONSOLE_DISCONNECT) {
            Diagnostics::logf("session", "Lock/disconnect wp=%llu", static_cast<unsigned long long>(wp));
            session_locked_ = true;
            sync_visibility_and_polling();
        } else if (wp == WTS_SESSION_UNLOCK || wp == WTS_CONSOLE_CONNECT) {
            Diagnostics::logf("session", "Unlock/connect wp=%llu", static_cast<unsigned long long>(wp));
            session_locked_ = false;
            if (monitor_) monitor_->request_topology_refresh();
            sync_visibility_and_polling();
            if (overlay_ && !user_hidden_ && !fullscreen_hidden_) {
                overlay_->handle_power_resume();
            }
        }
        return 0;
    }

    if (msg == WM_POWERBROADCAST) {
        if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) {
            Diagnostics::logf("power", "Power resume wp=%llu", static_cast<unsigned long long>(wp));
            if (monitor_) monitor_->request_topology_refresh();
            if (overlay_) {
                overlay_->handle_power_resume();
            }
            sync_visibility_and_polling();
        }
        return TRUE;
    }

    if (msg == WM_DISPLAYCHANGE) {
        if (monitor_) monitor_->request_topology_refresh();
        if (overlay_) {
            overlay_->handle_display_change();
        }
        return 0;
    }

    if (msg == WM_TIMER) {
        if (wp == kTimerFullscreen) {
            check_fullscreen_auto_hide();
            return 0;
        }
        if (wp == kTimerFullscreenDebounce) {
            KillTimer(controller_hwnd_, kTimerFullscreenDebounce);
            check_fullscreen_auto_hide();
            return 0;
        }
    }

    if (msg == WM_CLOSE) {
        return 0;
    }

    return DefWindowProcW(controller_hwnd_, msg, wp, lp);
}

void AppController::on_tray_command(UINT cmd, const std::vector<GpuDevice>& menu_gpus) {
    if (cmd == static_cast<UINT>(TrayCommand::GpuAuto)) {
        UserSettings next = settings_;
        next.gpu_id.reset();
        if (monitor_) monitor_->select_gpu(std::nullopt);
        save_settings(next);
        return;
    }
    if (cmd >= static_cast<UINT>(TrayCommand::GpuFirst)) {
        const size_t idx = static_cast<size_t>(cmd - static_cast<UINT>(TrayCommand::GpuFirst));
        if (idx < menu_gpus.size()) {
            UserSettings next = settings_;
            next.gpu_id = menu_gpus[idx].id;
            if (monitor_) monitor_->select_gpu(next.gpu_id);
            save_settings(next);
        }
        return;
    }

    switch (static_cast<TrayCommand>(cmd)) {
        case TrayCommand::ToggleOverlay:
            user_hidden_ = !user_hidden_;
            sync_visibility_and_polling();
            break;
        case TrayCommand::ThemeLiquidGlass: {
            UserSettings next = settings_;
            next.theme = VisualTheme::LiquidGlass;
            update_settings(next);
            break;
        }
        case TrayCommand::ThemeFluentAcrylic: {
            UserSettings next = settings_;
            next.theme = VisualTheme::FluentAcrylic;
            update_settings(next);
            break;
        }
        case TrayCommand::ThemeChromaticPrism: {
            UserSettings next = settings_;
            next.theme = VisualTheme::ChromaticPrism;
            update_settings(next);
            break;
        }
        case TrayCommand::ThemePrecisionDark: {
            UserSettings next = settings_;
            next.theme = VisualTheme::PrecisionDark;
            update_settings(next);
            break;
        }
        case TrayCommand::PresenceAlwaysVisible: {
            UserSettings next = settings_;
            next.presence_mode = PresenceMode::AlwaysVisible;
            update_settings(next);
            break;
        }
        case TrayCommand::PresenceSmartDodge: {
            UserSettings next = settings_;
            next.presence_mode = PresenceMode::SmartDodge;
            update_settings(next);
            break;
        }
        case TrayCommand::PresenceAutoRetract: {
            UserSettings next = settings_;
            next.presence_mode = PresenceMode::AutoRetract;
            update_settings(next);
            break;
        }
        case TrayCommand::PillTempPower: {
            UserSettings next = settings_;
            next.collapsed_mode = CollapsedDisplayMode::TempPower;
            update_settings(next);
            break;
        }
        case TrayCommand::PillTempLoad: {
            UserSettings next = settings_;
            next.collapsed_mode = CollapsedDisplayMode::TempLoad;
            update_settings(next);
            break;
        }
        case TrayCommand::PillTempOnly: {
            UserSettings next = settings_;
            next.collapsed_mode = CollapsedDisplayMode::TempOnly;
            update_settings(next);
            break;
        }
        case TrayCommand::Range60s: {
            UserSettings next = settings_;
            next.history_range = TimeRange::Seconds60;
            update_settings(next);
            break;
        }
        case TrayCommand::Range5m: {
            UserSettings next = settings_;
            next.history_range = TimeRange::Minutes5;
            update_settings(next);
            break;
        }
        case TrayCommand::Range15m: {
            UserSettings next = settings_;
            next.history_range = TimeRange::Minutes15;
            update_settings(next);
            break;
        }
        case TrayCommand::ToggleAutoExpand: {
            UserSettings next = settings_;
            next.auto_expand_on_hover = !settings_.auto_expand_on_hover;
            update_settings(next);
            break;
        }
        case TrayCommand::ToggleAutoHideFs: {
            UserSettings next = settings_;
            next.auto_hide_in_fullscreen = !settings_.auto_hide_in_fullscreen;
            update_settings(next);
            check_fullscreen_auto_hide();
            sync_fullscreen_timer();
            break;
        }
        case TrayCommand::ToggleClickThrough: {
            UserSettings next = settings_;
            next.click_through = !settings_.click_through;
            update_settings(next);
            break;
        }
        case TrayCommand::ResetPosition: {
            if (overlay_) overlay_->reset_position();
            UserSettings next = settings_;
            next.left.reset();
            next.top.reset();
            save_settings(next);
            break;
        }
        case TrayCommand::ResetPeaks:
            if (overlay_) overlay_->reset_peaks();
            break;
        case TrayCommand::ToggleStartup: {
            // Bump generation so any in-flight startup query cannot overwrite this toggle.
            ++startup_generation_;
            const bool current = StartupTask::is_enabled();
            const bool target = !current;
            std::wstring err;
            if (!StartupTask::set_enabled(target, &err)) {
                tray_.show_warning(L"Could not change Windows startup. " + err);
                startup_enabled_ = current;
            } else {
                startup_enabled_ = target;
            }
            break;
        }
        case TrayCommand::RestartElevated:
            restart_elevated();
            break;
        case TrayCommand::ExitApp:
            request_exit();
            break;
        default:
            break;
    }
}

void AppController::update_settings(const UserSettings& updated) {
    save_settings(updated);
    if (overlay_) overlay_->apply_settings(updated);
}

void AppController::save_settings(const UserSettings& updated) {
    settings_ = updated;
    std::wstring err;
    if (!settings_.save(&err)) {
        tray_.show_warning(L"Could not save overlay settings. " + err);
    }
}

void AppController::sync_visibility_and_polling() {
    if (exiting_.load(std::memory_order_acquire)) return;

    if (!user_hidden_ && !session_locked_ && !fullscreen_timer_active_) {
        fullscreen_hidden_ = settings_.auto_hide_in_fullscreen && overlay_ &&
                             OverlayWindowHelper::is_fullscreen_app_active(
                                 overlay_->interactive_hwnd(), overlay_->passive_hwnd(), overlay_->current_monitor());
    }

    const bool should_be_visible = !user_hidden_ && !fullscreen_hidden_ && !session_locked_;
    if (monitor_) {
        monitor_->set_paused(!should_be_visible);
    }

    if (overlay_) {
        if (should_be_visible) {
            if (!overlay_->is_visible()) {
                overlay_->show();
            } else {
                overlay_->schedule_reconcile();
            }
        } else if (overlay_->is_visible()) {
            overlay_->hide();
        }
    }

    sync_fullscreen_timer();
}

void AppController::sync_fullscreen_timer() {
    if (!controller_hwnd_) return;
    const bool should_monitor = !exiting_.load(std::memory_order_acquire) &&
                                settings_.auto_hide_in_fullscreen &&
                                !user_hidden_ && !session_locked_;
    if (should_monitor && !fullscreen_timer_active_) {
        SetTimer(controller_hwnd_, kTimerFullscreen, 1500, nullptr);
        fullscreen_timer_active_ = true;
    } else if (!should_monitor && fullscreen_timer_active_) {
        KillTimer(controller_hwnd_, kTimerFullscreen);
        KillTimer(controller_hwnd_, kTimerFullscreenDebounce);
        fullscreen_timer_active_ = false;
    }
}

void AppController::check_fullscreen_auto_hide() {
    if (exiting_.load(std::memory_order_acquire) || !overlay_) return;
    const bool should_hide = settings_.auto_hide_in_fullscreen &&
                             OverlayWindowHelper::is_fullscreen_app_active(
                                 overlay_->interactive_hwnd(), overlay_->passive_hwnd(), overlay_->current_monitor());
    if (should_hide == fullscreen_hidden_) return;
    Diagnostics::logf("fullscreen", "Fullscreen auto-hide changed: %d -> %d",
                      fullscreen_hidden_ ? 1 : 0, should_hide ? 1 : 0);
    fullscreen_hidden_ = should_hide;
    sync_visibility_and_polling();
}

void AppController::restart_elevated() {
    const std::wstring exe = get_executable_path();
    if (exe.empty()) return;
    HINSTANCE res = ShellExecuteW(nullptr, L"runas", exe.c_str(), L"--wait-for-instance", nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(res) > 32) {
        request_exit();
    }
}

void AppController::request_exit() {
    if (exiting_.exchange(true, std::memory_order_acq_rel)) return;
    PostQuitMessage(0);
}

} // namespace mmoni
