#pragma once

#include "sensors/sensor_types.h"

#include <d2d1_1.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace mmoni {

struct ChartStats {
    bool has_data = false;
    std::optional<float> min;
    std::optional<float> max;
    std::optional<float> avg;
    std::optional<float> latest;
    std::optional<float> scale_min;
    std::optional<float> scale_max;
};

struct ChartScrubInfo {
    int seconds_ago = 0;
    float value = 0.0f;
    float relative_x = 0.0f;
};

class HistoryChart {
public:
    static constexpr int kMaxRenderPoints = 90;

    explicit HistoryChart(bool is_gpu) noexcept : is_gpu_(is_gpu) {}

    ChartStats update(
        const RingBuffer& history,
        uint64_t now_ms,
        Metric metric,
        TimeRange range,
        VisualTheme theme,
        float warm_threshold,
        float hot_threshold);

    bool set_scrub_x(float local_x, float chart_width);
    bool clear_scrub();
    std::optional<ChartScrubInfo> current_scrub() const noexcept;

    void draw(ID2D1RenderTarget* rt, ID2D1Factory1* factory, const D2D1_RECT_F& bounds) const;

private:
    D2D1_COLOR_F select_accent_color() const noexcept;
    void compute_scale(float& y_min, float& y_max) const noexcept;
    void ensure_geometry_cache(ID2D1Factory1* factory, const D2D1_RECT_F& bounds) const;

    bool is_gpu_ = false;
    std::array<TimedSample, RingBuffer::kMaxCapacity> raw_buffer_{};
    std::array<std::optional<float>, kMaxRenderPoints> plot_values_{};

    int plot_count_ = 0;
    int window_seconds_ = 60;
    int bucket_seconds_ = 1;
    Metric metric_ = Metric::Temperature;
    VisualTheme theme_ = VisualTheme::LiquidGlass;
    float warm_threshold_ = 80.0f;
    float hot_threshold_ = 90.0f;
    std::optional<float> latest_value_;
    float data_min_ = 0.0f;
    float data_max_ = 0.0f;
    std::optional<int> scrub_slot_;
    uint64_t data_version_ = 0;

    // Device-independent cached geometry & stroke styles (avoid rebuild on hover/scrub/animation).
    mutable ID2D1Factory1* cached_factory_ = nullptr;
    mutable Microsoft::WRL::ComPtr<ID2D1StrokeStyle> round_stroke_;
    mutable Microsoft::WRL::ComPtr<ID2D1StrokeStyle> dash_stroke_;
    mutable uint64_t cached_version_ = 0;
    mutable VisualTheme cached_theme_ = VisualTheme::LiquidGlass;
    mutable D2D1_RECT_F cached_bounds_{};
    mutable bool cache_valid_ = false;
    mutable std::vector<Microsoft::WRL::ComPtr<ID2D1PathGeometry>> cached_area_geoms_;
    mutable std::vector<Microsoft::WRL::ComPtr<ID2D1PathGeometry>> cached_line_geoms_;
    mutable std::array<D2D1_POINT_2F, kMaxRenderPoints> cached_pts_{};
    mutable std::array<bool, kMaxRenderPoints> cached_valid_{};
    mutable int cached_latest_slot_ = -1;
};

} // namespace mmoni
