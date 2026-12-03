#include "platform/overlay_window.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cwchar>

using Microsoft::WRL::ComPtr;

namespace mmoni {

namespace {

bool is_shell_ui_process(HWND hwnd) noexcept {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) return false;

    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return false;

    wchar_t path[MAX_PATH]{};
    DWORD len = static_cast<DWORD>(_countof(path));
    const BOOL ok = QueryFullProcessImageNameW(proc, 0, path, &len);
    CloseHandle(proc);
    if (!ok || len == 0) return false;

    const wchar_t* base = wcsrchr(path, L'\\');
    base = base ? (base + 1) : path;

    return _wcsicmp(base, L"ShellHost.exe") == 0 ||
           _wcsicmp(base, L"ShellExperienceHost.exe") == 0 ||
           _wcsicmp(base, L"StartMenuExperienceHost.exe") == 0 ||
           _wcsicmp(base, L"SearchHost.exe") == 0 ||
           _wcsicmp(base, L"SearchApp.exe") == 0 ||
           _wcsicmp(base, L"LockApp.exe") == 0 ||
           _wcsicmp(base, L"TextInputHost.exe") == 0 ||
           _wcsicmp(base, L"SystemSettingsBroker.exe") == 0;
}

bool is_shell_class_name(const wchar_t* cls) noexcept {
    if (!cls || cls[0] == L'\0') return false;
    return _wcsicmp(cls, L"Progman") == 0 ||
           _wcsicmp(cls, L"WorkerW") == 0 ||
           _wcsicmp(cls, L"Shell_TrayWnd") == 0 ||
           _wcsicmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
           _wcsicmp(cls, L"MultitaskingViewFrame") == 0 ||
           _wcsicmp(cls, L"TaskListThumbnailWnd") == 0 ||
           _wcsicmp(cls, L"TaskSwitcherWnd") == 0 ||
           _wcsicmp(cls, L"ForegroundStaging") == 0 ||
           _wcsicmp(cls, L"Shell_LightDismissOverlay") == 0 ||
           _wcsicmp(cls, L"Shell_InputSwitchTopLevelWindow") == 0 ||
           _wcsicmp(cls, L"TopLevelWindowForOverflowXamlIsland") == 0 ||
           _wcsicmp(cls, L"XamlExplorerHostIslandWindow") == 0 ||
           _wcsicmp(cls, L"Xaml_WindowedPopupClass") == 0 ||
           _wcsicmp(cls, L"NotifyIconOverflowWindow") == 0 ||
           _wcsicmp(cls, L"EdgeUiInputTopWndClass") == 0 ||
           _wcsicmp(cls, L"DummyDWMListenerWindow") == 0 ||
           _wcsicmp(cls, L"tooltips_class32") == 0 ||
           _wcsicmp(cls, L"IME") == 0 ||
           _wcsicmp(cls, L"MSCTFIME UI") == 0 ||
           _wcsicmp(cls, L"Windows.UI.Core.CoreWindow") == 0;
}

bool rects_overlap(const RECT& a, const RECT& b) noexcept {
    return a.left < b.right && a.right > b.left && a.top < b.bottom && a.bottom > b.top;
}

} // namespace

POINT OverlayWindowHelper::get_position(HWND hwnd) noexcept {
    RECT r{};
    if (hwnd && GetWindowRect(hwnd, &r)) {
        return {r.left, r.top};
    }
    return {0, 0};
}

bool OverlayWindowHelper::is_topmost(HWND hwnd) noexcept {
    if (!hwnd) return false;
    return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
}

DWORD OverlayWindowHelper::get_cloaked_state(HWND hwnd) noexcept {
    if (!hwnd) return 0;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)))) {
        return cloaked;
    }
    return 0;
}

bool OverlayWindowHelper::is_on_current_virtual_desktop(HWND hwnd) noexcept {
    if (!hwnd) return false;
    ComPtr<IVirtualDesktopManager> vdm;
    if (FAILED(CoCreateInstance(CLSID_VirtualDesktopManager, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&vdm))) || !vdm) {
        return true;
    }
    BOOL on_current = TRUE;
    if (SUCCEEDED(vdm->IsWindowOnCurrentVirtualDesktop(hwnd, &on_current))) {
        return on_current != FALSE;
    }
    return true;
}

bool OverlayWindowHelper::is_shell_host_window(HWND hwnd) noexcept {
    if (!hwnd) return false;
    wchar_t cls[128]{};
    if (GetClassNameW(hwnd, cls, static_cast<int>(_countof(cls))) > 0 && is_shell_class_name(cls)) {
        return true;
    }
    return is_shell_ui_process(hwnd);
}

std::pair<double, double> OverlayWindowHelper::get_monitor_dpi_scale(std::optional<POINT> anchor, HWND fallback_hwnd) noexcept {
    HMONITOR mon = anchor.has_value()
        ? MonitorFromPoint(*anchor, MONITOR_DEFAULTTONEAREST)
        : (fallback_hwnd ? MonitorFromWindow(fallback_hwnd, MONITOR_DEFAULTTONEAREST)
                         : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY));
    if (mon) {
        UINT dpi_x = 96;
        UINT dpi_y = 96;
        if (SUCCEEDED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpi_x, &dpi_y)) && dpi_x > 0 && dpi_y > 0) {
            return {static_cast<double>(dpi_x) / 96.0, static_cast<double>(dpi_y) / 96.0};
        }
    }
    return {1.0, 1.0};
}

OverlayPlacement OverlayWindowHelper::compute_placement(
    HWND hwnd,
    std::optional<POINT> compact_anchor,
    double compact_width_dip,
    double compact_height_dip,
    double target_width_dip,
    double target_height_dip,
    HMONITOR preferred_monitor) noexcept {

    HMONITOR mon = preferred_monitor
        ? preferred_monitor
        : (compact_anchor.has_value()
               ? MonitorFromPoint(*compact_anchor, MONITOR_DEFAULTTONEAREST)
               : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY));

    double dpi_x = 1.0;
    double dpi_y = 1.0;
    if (mon) {
        UINT dx = 96;
        UINT dy = 96;
        if (SUCCEEDED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dx, &dy)) && dx > 0 && dy > 0) {
            dpi_x = static_cast<double>(dx) / 96.0;
            dpi_y = static_cast<double>(dy) / 96.0;
        }
    } else {
        auto [fx, fy] = get_monitor_dpi_scale(compact_anchor, hwnd);
        dpi_x = fx;
        dpi_y = fy;
    }

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    RECT area{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (mon && GetMonitorInfoW(mon, &mi)) {
        area = mi.rcWork;
    }

    const int compact_w = std::max(1, static_cast<int>(std::llround(compact_width_dip * dpi_x)));
    const int compact_h = std::max(1, static_cast<int>(std::llround(compact_height_dip * dpi_y)));
    const int target_w = std::max(compact_w, static_cast<int>(std::llround(target_width_dip * dpi_x)));
    const int target_h = std::max(compact_h, static_cast<int>(std::llround(target_height_dip * dpi_y)));

    const int top_margin = static_cast<int>(std::llround(5.0 * dpi_y));
    const int area_w = area.right - area.left;
    POINT desired_compact = compact_anchor.value_or(
        POINT{area.left + (area_w - compact_w) / 2, area.top + top_margin});

    const int compact_left = std::clamp(static_cast<int>(desired_compact.x), static_cast<int>(area.left),
                                        std::max(static_cast<int>(area.left), static_cast<int>(area.right) - compact_w));
    const int compact_top = std::clamp(static_cast<int>(desired_compact.y), static_cast<int>(area.top),
                                       std::max(static_cast<int>(area.top), static_cast<int>(area.bottom) - compact_h));

    const int desired_target_left = compact_left - (target_w - compact_w) / 2;
    const int desired_target_top = compact_top;

    const int target_left = std::clamp(desired_target_left, static_cast<int>(area.left),
                                       std::max(static_cast<int>(area.left), static_cast<int>(area.right) - target_w));
    const int target_top = std::clamp(desired_target_top, static_cast<int>(area.top),
                                      std::max(static_cast<int>(area.top), static_cast<int>(area.bottom) - target_h));

    const int pad_l = static_cast<int>(std::llround(kShadowPadLeft * dpi_x));
    const int pad_t = static_cast<int>(std::llround(kShadowPadTop * dpi_y));
    const int pad_r = static_cast<int>(std::llround(kShadowPadRight * dpi_x));
    const int pad_b = static_cast<int>(std::llround(kShadowPadBottom * dpi_y));

    const int stage_left = target_left - pad_l;
    int stage_top = target_top - pad_t;
    const int stage_w = target_w + pad_l + pad_r;
    int stage_h = target_h + pad_t + pad_b;

    const bool near_top_edge = (static_cast<double>(compact_top - area.top) / dpi_y) <= kTopEdgeZoneDip;
    double extra_top_dip = 0.0;
    if (near_top_edge && stage_top > area.top) {
        const int extra_top_px = stage_top - static_cast<int>(area.top);
        stage_top = static_cast<int>(area.top);
        stage_h += extra_top_px;
        extra_top_dip = static_cast<double>(extra_top_px) / dpi_y;
    }

    const double compact_off_x = kShadowPadLeft +
        std::clamp(static_cast<double>(compact_left - target_left) / dpi_x, 0.0,
                   std::max(0.0, target_width_dip - compact_width_dip));
    const double compact_off_y = kShadowPadTop + extra_top_dip +
        std::clamp(static_cast<double>(compact_top - target_top) / dpi_y, 0.0,
                   std::max(0.0, target_height_dip - compact_height_dip));
    const double top_edge_off_y = std::max(0.0, static_cast<double>(area.top - stage_top) / dpi_y);

    OverlayPlacement p{};
    p.compact_visual = {compact_left, compact_top, compact_left + compact_w, compact_top + compact_h};
    p.target_visual = {target_left, target_top, target_left + target_w, target_top + target_h};
    p.stage_window = {stage_left, stage_top, stage_left + stage_w, stage_top + stage_h};
    p.monitor_work = area;
    p.monitor = mon;
    p.compact_offset_x = compact_off_x;
    p.compact_offset_y = compact_off_y;
    p.target_offset_x = kShadowPadLeft;
    p.target_offset_y = kShadowPadTop + extra_top_dip;
    p.top_edge_offset_y = top_edge_off_y;
    p.near_top_edge = near_top_edge;
    p.dpi_scale_x = dpi_x;
    p.dpi_scale_y = dpi_y;
    return p;
}

bool OverlayWindowHelper::set_bounds(HWND hwnd, int left, int top, int width, int height) noexcept {
    if (!hwnd) return false;
    return SetWindowPos(hwnd, nullptr, left, top, width, height, SWP_NOZORDER | SWP_NOACTIVATE) != FALSE;
}

bool OverlayWindowHelper::set_bounds_topmost(HWND hwnd, int left, int top, int width, int height) noexcept {
    if (!hwnd) return false;
    return SetWindowPos(hwnd, HWND_TOPMOST, left, top, width, height, SWP_NOACTIVATE) != FALSE;
}

bool OverlayWindowHelper::move_topmost(HWND hwnd, int left, int top) noexcept {
    if (!hwnd) return false;
    return SetWindowPos(hwnd, HWND_TOPMOST, left, top, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE) != FALSE;
}

bool OverlayWindowHelper::assert_topmost(HWND hwnd) noexcept {
    if (!hwnd) return false;
    return SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE) != FALSE;
}

bool OverlayWindowHelper::is_fullscreen_app_active(HWND self_hwnd, HWND passive_hwnd, HMONITOR overlay_monitor) noexcept {
    QUERY_USER_NOTIFICATION_STATE state = QUNS_ACCEPTS_NOTIFICATIONS;
    const bool has_quns = SUCCEEDED(SHQueryUserNotificationState(&state));

    // Explicit Windows presentation mode is a global hide signal.
    if (has_quns && state == QUNS_PRESENTATION_MODE) {
        return true;
    }

    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    HWND root = GetAncestor(fg, GA_ROOT);
    if (root) fg = root;

    if (fg == self_hwnd || fg == passive_hwnd) return false;
    if (!IsWindowVisible(fg) || IsIconic(fg)) return false;
    if (get_cloaked_state(fg) != 0) return false;
    if (is_shell_host_window(fg)) return false;

    HMONITOR target_mon = overlay_monitor;
    if (!target_mon && self_hwnd) {
        target_mon = MonitorFromWindow(self_hwnd, MONITOR_DEFAULTTONEAREST);
    }
    if (!target_mon) {
        target_mon = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    }

    HMONITOR fg_mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    if (!fg_mon || fg_mon != target_mon) {
        return false;
    }

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(fg_mon, &mi)) {
        return false;
    }

    RECT wr{};
    if (FAILED(DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) {
        if (!GetWindowRect(fg, &wr)) {
            return false;
        }
    }

    const bool covers_monitor =
        wr.left <= mi.rcMonitor.left + 2 &&
        wr.top <= mi.rcMonitor.top + 2 &&
        wr.right >= mi.rcMonitor.right - 2 &&
        wr.bottom >= mi.rcMonitor.bottom - 2;
    if (!covers_monitor) {
        return false;
    }

    // Exclusive D3D fullscreen on the overlay's monitor.
    if (has_quns && state == QUNS_RUNNING_D3D_FULL_SCREEN) {
        return true;
    }

    // Do not treat normal maximized desktop windows (with an auto-hidden taskbar) as fullscreen.
    const LONG_PTR style = GetWindowLongPtrW(fg, GWL_STYLE);
    const bool has_caption = (style & WS_CAPTION) == WS_CAPTION;
    if (IsZoomed(fg) && has_caption) {
        // Also verify whether client area itself covers the full monitor (borderless maximized apps).
        RECT cr{};
        POINT tl{0, 0};
        POINT br{0, 0};
        if (GetClientRect(fg, &cr)) {
            tl = {cr.left, cr.top};
            br = {cr.right, cr.bottom};
            ClientToScreen(fg, &tl);
            ClientToScreen(fg, &br);
            const bool client_covers_monitor =
                tl.x <= mi.rcMonitor.left + 2 &&
                tl.y <= mi.rcMonitor.top + 2 &&
                br.x >= mi.rcMonitor.right - 2 &&
                br.y >= mi.rcMonitor.bottom - 2;
            if (!client_covers_monitor) {
                return false;
            }
        } else {
            return false;
        }
    }

    // Borderless fullscreen app or video player covering the overlay's monitor.
    return !has_quns || state == QUNS_BUSY || state == QUNS_RUNNING_D3D_FULL_SCREEN || !has_caption;
}

bool OverlayWindowHelper::has_overlapping_window(HWND self_hwnd, HWND passive_hwnd, const RECT& screen_rect) noexcept {
    if (screen_rect.right <= screen_rect.left || screen_rect.bottom <= screen_rect.top) {
        return false;
    }

    // Pre-filter margin accounts for invisible DWM border delta around GetWindowRect.
    const RECT loose_rect{
        screen_rect.left - 16,
        screen_rect.top - 16,
        screen_rect.right + 16,
        screen_rect.bottom + 16
    };

    struct OverlapQuery {
        HWND self;
        HWND passive;
        RECT rect;
        RECT loose;
        bool found;
    } query{self_hwnd, passive_hwnd, screen_rect, loose_rect, false};

    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto* q = reinterpret_cast<OverlapQuery*>(lp);
        if (!hwnd || hwnd == q->self || hwnd == q->passive) return TRUE;
        if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;

        const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if ((ex & WS_EX_TRANSPARENT) != 0) return TRUE;
        if ((ex & WS_EX_TOOLWINDOW) != 0 && (ex & WS_EX_APPWINDOW) == 0) return TRUE;

        // Cheap user32 bounding-box rejection before any DWM LPC or process queries.
        RECT raw_wr{};
        if (!GetWindowRect(hwnd, &raw_wr) || raw_wr.right <= raw_wr.left || raw_wr.bottom <= raw_wr.top) {
            return TRUE;
        }
        if (!rects_overlap(raw_wr, q->loose)) {
            return TRUE;
        }

        if ((ex & WS_EX_LAYERED) != 0) {
            BYTE alpha = 255;
            DWORD flags = 0;
            if (GetLayeredWindowAttributes(hwnd, nullptr, &alpha, &flags) &&
                (flags & LWA_ALPHA) != 0 && alpha == 0) {
                return TRUE;
            }
        }

        if (get_cloaked_state(hwnd) != 0) {
            return TRUE;
        }

        if (is_shell_host_window(hwnd)) {
            return TRUE;
        }

        RECT wr{};
        if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) {
            wr = raw_wr;
        }
        if (wr.right <= wr.left || wr.bottom <= wr.top) return TRUE;

        if (rects_overlap(wr, q->rect)) {
            q->found = true;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&query));

    return query.found;
}

} // namespace mmoni
