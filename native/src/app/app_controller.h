#pragma once

#include "app/tray_icon.h"
#include "platform/settings.h"
#include "platform/single_instance.h"
#include "sensors/sensor_monitor.h"
#include "ui/overlay_view.h"

#include <windows.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace mmoni {

class AppController {
public:
    AppController() = default;
    ~AppController();

    int run(HINSTANCE instance, bool wait_for_instance);

private:
    struct SnapshotMailbox {
        std::atomic<bool> alive{true};
        HWND controller_hwnd = nullptr;
        std::mutex mutex;
        std::optional<SensorSnapshot> pending;
    };

    struct StartupMailbox {
        std::atomic<bool> alive{true};
        HWND controller_hwnd = nullptr;
        uint64_t generation = 0;
    };

    bool create_controller_window();
    void destroy_controller_window();
    static LRESULT CALLBACK controller_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_controller_message(UINT msg, WPARAM wp, LPARAM lp);

    void on_tray_command(UINT cmd, const std::vector<GpuDevice>& menu_gpus);
    void update_settings(const UserSettings& updated);
    void save_settings(const UserSettings& updated);
    void sync_visibility_and_polling();
    void sync_fullscreen_timer();
    void check_fullscreen_auto_hide();
    void rescue_or_show_overlay(bool from_tray);
    void query_startup_state_async();
    void restart_elevated();
    void request_exit();

    HINSTANCE instance_ = nullptr;
    HWND controller_hwnd_ = nullptr;
    bool elevated_ = false;
    std::atomic<bool> exiting_{false};
    bool user_hidden_ = false;
    bool fullscreen_hidden_ = false;
    bool session_locked_ = false;
    bool fullscreen_timer_active_ = false;
    bool startup_enabled_ = false;
    uint64_t startup_generation_ = 0;

    UserSettings settings_;
    SingleInstance single_instance_;
    TrayIcon tray_;
    std::unique_ptr<OverlayView> overlay_;
    std::unique_ptr<SensorMonitor> monitor_;

    std::shared_ptr<SnapshotMailbox> snapshot_mailbox_;
    std::shared_ptr<StartupMailbox> startup_mailbox_;
    std::vector<GpuDevice> gpus_;
    bool trimmed_working_set_ = false;
};

} // namespace mmoni
