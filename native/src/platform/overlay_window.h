#pragma once

#include <windows.h>
#include <optional>
#include <utility>

namespace mmoni {

struct OverlayPlacement {
    RECT compact_visual{};
    RECT target_visual{};
    RECT stage_window{};
    RECT monitor_work{};
    HMONITOR monitor = nullptr;
    double compact_offset_x = 0.0;
    double compact_offset_y = 0.0;
    double target_offset_x = 0.0;
    double target_offset_y = 0.0;
    double top_edge_offset_y = 0.0;
    bool near_top_edge = true;
    double dpi_scale_x = 1.0;
    double dpi_scale_y = 1.0;
};

class OverlayWindowHelper {
public:
    static constexpr double kShadowPadLeft = 18.0;
    static constexpr double kShadowPadTop = 6.0;
    static constexpr double kShadowPadRight = 18.0;
    static constexpr double kShadowPadBottom = 26.0;
    static constexpr double kTopEdgeZoneDip = 48.0;

    static POINT get_position(HWND hwnd) noexcept;
    static bool is_topmost(HWND hwnd) noexcept;
    static DWORD get_cloaked_state(HWND hwnd) noexcept;
    static bool is_on_current_virtual_desktop(HWND hwnd) noexcept;
    static bool is_shell_host_window(HWND hwnd) noexcept;

    static std::pair<double, double> get_monitor_dpi_scale(std::optional<POINT> anchor, HWND fallback_hwnd) noexcept;
    static OverlayPlacement compute_placement(
        HWND hwnd,
        std::optional<POINT> compact_anchor,
        double compact_width_dip,
        double compact_height_dip,
        double target_width_dip,
        double target_height_dip,
        HMONITOR preferred_monitor = nullptr) noexcept;
    static bool set_bounds(HWND hwnd, int left, int top, int width, int height) noexcept;
    static bool set_bounds_topmost(HWND hwnd, int left, int top, int width, int height) noexcept;
    static bool move_topmost(HWND hwnd, int left, int top) noexcept;
    static bool assert_topmost(HWND hwnd) noexcept;

    static bool is_fullscreen_app_active(HWND self_hwnd, HWND passive_hwnd, HMONITOR overlay_monitor) noexcept;
    static bool has_overlapping_window(HWND self_hwnd, HWND passive_hwnd, const RECT& screen_rect) noexcept;
};

} // namespace mmoni
