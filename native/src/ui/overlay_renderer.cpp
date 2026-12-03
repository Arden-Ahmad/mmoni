#include "ui/overlay_renderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

using Microsoft::WRL::ComPtr;

namespace mmoni {

namespace {

constexpr D2D1_COLOR_F argb(uint8_t a, uint8_t r, uint8_t g, uint8_t b) noexcept {
    return {r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f};
}

constexpr D2D1_COLOR_F with_alpha(D2D1_COLOR_F c, float mul) noexcept {
    return {c.r, c.g, c.b, c.a * mul};
}

constexpr D2D1_COLOR_F lerp_color(D2D1_COLOR_F a, D2D1_COLOR_F b, float t) noexcept {
    return {
        a.r + (b.r - a.r) * t,
        a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t,
        a.a + (b.a - a.a) * t
    };
}

float smoothstepf(float edge0, float edge1, float x) noexcept {
    const float t = std::clamp((x - edge0) / std::max(1e-5f, edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

constexpr D2D1_COLOR_F kTextColor = argb(255, 244, 246, 251);
constexpr D2D1_COLOR_F kPowerColor = argb(255, 220, 227, 242);
constexpr D2D1_COLOR_F kSubtleColor = argb(255, 195, 204, 224);
constexpr D2D1_COLOR_F kQuietColor = argb(255, 154, 164, 186);
constexpr D2D1_COLOR_F kCpuColor = argb(255, 111, 231, 207);
constexpr D2D1_COLOR_F kGpuColor = argb(255, 178, 184, 255);
constexpr D2D1_COLOR_F kWarmColor = argb(255, 251, 191, 36);
constexpr D2D1_COLOR_F kHotColor = argb(255, 251, 113, 133);
constexpr D2D1_COLOR_F kLiveGreen = argb(255, 74, 222, 128);
constexpr D2D1_COLOR_F kSleepDot = argb(255, 106, 116, 138);

// State-aware dark glass tints (preserves crisp contrast over bright white apps while letting DWM blur shine).
constexpr D2D1_COLOR_F kLiquidPillIdle = argb(200, 17, 21, 33);
constexpr D2D1_COLOR_F kLiquidPillHover = argb(210, 23, 28, 43);
constexpr D2D1_COLOR_F kLiquidPeek = argb(178, 16, 20, 32);
constexpr D2D1_COLOR_F kLiquidDash = argb(198, 14, 18, 29);

constexpr D2D1_COLOR_F kAcrylicPillIdle = argb(206, 22, 25, 34);
constexpr D2D1_COLOR_F kAcrylicPillHover = argb(216, 28, 32, 43);
constexpr D2D1_COLOR_F kAcrylicPeek = argb(186, 21, 24, 33);
constexpr D2D1_COLOR_F kAcrylicDash = argb(206, 18, 21, 30);

constexpr D2D1_COLOR_F kPrismPillIdle = argb(200, 14, 17, 28);
constexpr D2D1_COLOR_F kPrismPillHover = argb(210, 20, 24, 38);
constexpr D2D1_COLOR_F kPrismPeek = argb(176, 14, 17, 28);
constexpr D2D1_COLOR_F kPrismDash = argb(196, 12, 15, 25);

constexpr D2D1_COLOR_F kPrecisionSurface = argb(244, 18, 21, 28);

D2D1_COLOR_F resolve_surface_color(const OverlayRenderState& st, VisualTheme theme) noexcept {
    if (!is_glass_theme(theme)) {
        return kPrecisionSurface;
    }

    D2D1_COLOR_F pill_c = kLiquidPillIdle;
    D2D1_COLOR_F peek_c = kLiquidPeek;
    D2D1_COLOR_F dash_c = kLiquidDash;

    if (theme == VisualTheme::FluentAcrylic) {
        pill_c = (st.hovered_chrome && st.state == IslandState::Minimal) ? kAcrylicPillHover : kAcrylicPillIdle;
        peek_c = kAcrylicPeek;
        dash_c = kAcrylicDash;
    } else if (theme == VisualTheme::ChromaticPrism) {
        pill_c = (st.hovered_chrome && st.state == IslandState::Minimal) ? kPrismPillHover : kPrismPillIdle;
        peek_c = kPrismPeek;
        dash_c = kPrismDash;
    } else {
        pill_c = (st.hovered_chrome && st.state == IslandState::Minimal) ? kLiquidPillHover : kLiquidPillIdle;
    }

    const float w_min = std::max(0.0f, st.minimal_opacity);
    const float w_peek = std::max(0.0f, st.peek_opacity);
    const float w_dash = std::max(0.0f, st.dashboard_opacity);
    const float sum = w_min + w_peek + w_dash;
    D2D1_COLOR_F result = (sum <= 0.001f)
        ? ((st.state == IslandState::Dashboard) ? dash_c : (st.state == IslandState::Peek ? peek_c : pill_c))
        : D2D1_COLOR_F{
            (pill_c.r * w_min + peek_c.r * w_peek + dash_c.r * w_dash) / sum,
            (pill_c.g * w_min + peek_c.g * w_peek + dash_c.g * w_dash) / sum,
            (pill_c.b * w_min + peek_c.b * w_peek + dash_c.b * w_dash) / sum,
            (pill_c.a * w_min + peek_c.a * w_peek + dash_c.a * w_dash) / sum
        };

    // Slightly deepen opacity when rendering on the passive layered fallback without native DWM blur.
    if (!st.has_native_backdrop) {
        result.a = std::min(0.94f, result.a + 0.12f);
    }
    return result;
}

std::wstring fmt_num(const std::optional<float>& v, const wchar_t* fmt, const wchar_t* unit) {
    if (!v.has_value() || !std::isfinite(*v)) return L"\x2014";
    wchar_t buf[32];
    swprintf_s(buf, fmt, *v);
    std::wstring out = buf;
    out += unit;
    return out;
}

std::wstring fmt_clock(const std::optional<float>& mhz) {
    if (!mhz.has_value() || !std::isfinite(*mhz)) return L"\x2014";
    wchar_t buf[32];
    if (*mhz >= 1000.0f) {
        swprintf_s(buf, L"%.2f GHz", *mhz / 1000.0f);
    } else {
        swprintf_s(buf, L"%.0f MHz", *mhz);
    }
    return buf;
}

} // namespace

bool OverlayRenderer::init(D2DContext* ctx) {
    ctx_ = ctx;
    reset_gpu_resources();
    if (!ctx_ || !ctx_->factories_ready()) return false;

    if (!round_cap_stroke_ && ctx_->d2d_factory()) {
        ctx_->d2d_factory()->CreateStrokeStyle(
            D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND),
            nullptr, 0, &round_cap_stroke_);
    }

    if (!fmt_pill_temp_) {
        fmt_caption_ = ctx_->create_text_format(9.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        fmt_pill_temp_ = ctx_->create_text_format(12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_TRAILING);
        fmt_pill_sec_ = ctx_->create_text_format(11.5f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_TRAILING);
        fmt_peek_temp_ = ctx_->create_text_format(19.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        fmt_peek_sub_left_ = ctx_->create_text_format(10.2f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
        fmt_peek_sub_right_ = ctx_->create_text_format(10.2f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING);
        fmt_peek_sub_center_ = ctx_->create_text_format(10.2f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
        fmt_peek_sub_ellipsis_ = ctx_->create_text_format(10.2f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
        fmt_dash_temp_ = ctx_->create_text_format(15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        fmt_dash_power_ = ctx_->create_text_format(12.5f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_FAR);
        fmt_dash_sub_left_ = ctx_->create_text_format(9.8f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
        fmt_dash_sub_center_ = ctx_->create_text_format(9.8f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
        fmt_dash_sub_ellipsis_ = ctx_->create_text_format(9.8f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
        fmt_seg_tab_ = ctx_->create_text_format(11.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER);
        fmt_seg_tab_bold_ = ctx_->create_text_format(11.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
        fmt_range_ = ctx_->create_text_format(11.0f, DWRITE_FONT_WEIGHT_MEDIUM);
        fmt_card_title_ = ctx_->create_text_format(10.5f, DWRITE_FONT_WEIGHT_BOLD);
        fmt_card_model_ = ctx_->create_text_format(10.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
        fmt_stat_label_ = ctx_->create_text_format(10.0f, DWRITE_FONT_WEIGHT_NORMAL);
        fmt_stat_val_ = ctx_->create_text_format(10.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
        fmt_stat_val_right_ = ctx_->create_text_format(10.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
        fmt_scale_right_ = ctx_->create_text_format(9.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING);
        fmt_empty_center_ = ctx_->create_text_format(10.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
        fmt_badge_ = ctx_->create_text_format(8.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
        fmt_tooltip_ = ctx_->create_text_format(9.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
        fmt_banner_ = ctx_->create_text_format(10.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    }

    return fmt_pill_temp_ != nullptr;
}

void OverlayRenderer::reset_gpu_resources() noexcept {
    gpu_noise_bitmap_.Reset();
    gpu_noise_brush_.Reset();
}

void OverlayRenderer::reset_software_resources() noexcept {
    sw_noise_bitmap_.Reset();
    sw_noise_brush_.Reset();
    sw_noise_owner_ = nullptr;
}

std::wstring OverlayRenderer::compute_warning_text(const SensorSnapshot* snapshot, bool elevated) {
    if (!snapshot) return {};
    if (snapshot->error.has_value()) {
        return L"Sensor polling interrupted \x00B7 retrying\x2026";
    }
    const bool cpu_ok = snapshot->cpu.has_value() &&
                        snapshot->cpu->temperature.has_value() &&
                        snapshot->cpu->power.has_value();
    if (!cpu_ok) {
        if (!snapshot->pawnio_installed) {
            return L"Install PawnIO to enable Intel/AMD CPU sensors";
        }
        if (!elevated) {
            return L"CPU sensors need administrator access (Tray \x2192 Restart as admin)";
        }
        return L"Some CPU sensors are unavailable";
    }
    const bool gpu_ok = snapshot->gpu.has_value() &&
                        (snapshot->gpu->is_sleeping ||
                         (snapshot->gpu->temperature.has_value() && snapshot->gpu->power.has_value()));
    if (!gpu_ok) {
        return L"Some GPU sensors are unavailable";
    }
    return {};
}

DashboardLayout OverlayRenderer::compute_dashboard_layout(const D2D1_RECT_F& chrome, bool has_banner) noexcept {
    DashboardLayout lay{};
    lay.chrome = chrome;
    const float l = chrome.left;
    const float t = chrome.top;
    const float w = chrome.right - chrome.left;
    const float h = chrome.bottom - chrome.top;

    // Header row: margin (12, 9, 10, 6), height ~52
    const float btn_y = t + 11.0f;
    lay.collapse_btn = {l + w - 10.0f - 24.0f, btn_y, l + w - 10.0f, btn_y + 24.0f};
    lay.pin_btn = {lay.collapse_btn.left - 3.0f - 24.0f, btn_y, lay.collapse_btn.left - 3.0f, btn_y + 24.0f};
    lay.header = {l + 12.0f, t + 9.0f, lay.pin_btn.left - 6.0f, t + 61.0f};

    // Segmented control + range button row
    const float seg_y = t + 65.0f;
    lay.seg_track = {l + 12.0f, seg_y, l + 12.0f + 238.0f, seg_y + 26.0f};
    const float tab_w = (238.0f - 4.0f) / 4.0f;
    for (int i = 0; i < 4; ++i) {
        const float tx = lay.seg_track.left + 2.0f + i * tab_w;
        lay.tab_rects[i] = {tx, lay.seg_track.top + 2.0f, tx + tab_w, lay.seg_track.bottom - 2.0f};
    }
    lay.range_btn = {l + w - 12.0f - 54.0f, seg_y + 2.0f, l + w - 12.0f, seg_y + 24.0f};

    // Status banner (optional at bottom)
    const float banner_h = has_banner ? 24.0f : 0.0f;
    const float cards_bottom = has_banner ? (t + h - 10.0f - banner_h - 6.0f) : (t + h - 11.0f);
    if (has_banner) {
        lay.status_banner = {l + 12.0f, t + h - 10.0f - banner_h, l + w - 12.0f, t + h - 10.0f};
    }

    // Dual cards
    const float cards_top = seg_y + 35.0f;
    const float total_cards_w = w - 24.0f;
    const float gap = 9.0f;
    const float card_w = (total_cards_w - gap) * 0.5f;
    lay.cpu_card = {l + 12.0f, cards_top, l + 12.0f + card_w, cards_bottom};
    lay.gpu_card = {lay.cpu_card.right + gap, cards_top, l + w - 12.0f, cards_bottom};

    lay.cpu_chart = {lay.cpu_card.left + 10.0f, lay.cpu_card.top + 54.0f, lay.cpu_card.right - 10.0f, lay.cpu_card.bottom - 8.0f};
    lay.gpu_chart = {lay.gpu_card.left + 10.0f, lay.gpu_card.top + 54.0f, lay.gpu_card.right - 10.0f, lay.gpu_card.bottom - 8.0f};
    return lay;
}

D2D1_COLOR_F OverlayRenderer::thermal_color(const std::optional<float>& temp, bool is_gpu, const UserSettings& s) const noexcept {
    if (!temp.has_value()) return kQuietColor;
    const float hot = is_gpu ? s.gpu_hot_temp : s.cpu_hot_temp;
    const float warm = is_gpu ? s.gpu_warm_temp : s.cpu_warm_temp;
    if (*temp >= hot) return kHotColor;
    if (*temp >= warm) return kWarmColor;
    return is_gpu ? kGpuColor : kCpuColor;
}

OverlayRenderer::ThermalAccent OverlayRenderer::thermal_edge_accent(
    const std::optional<float>& temp,
    bool is_gpu,
    bool sleeping,
    const UserSettings& s) const noexcept {

    if (sleeping) {
        return {argb(255, 118, 128, 152), 0.0f};
    }

    const D2D1_COLOR_F base = is_gpu ? kGpuColor : kCpuColor;
    if (!temp.has_value() || !std::isfinite(*temp)) {
        return {base, 0.0f};
    }

    const float warm = is_gpu ? s.gpu_warm_temp : s.cpu_warm_temp;
    const float hot = std::max(warm + 1.0f, is_gpu ? s.gpu_hot_temp : s.cpu_hot_temp);
    const float t = *temp;
    const float ramp_start = warm - 10.0f;

    if (t <= ramp_start) {
        return {base, 0.0f};
    }
    if (t < warm) {
        const float u = std::clamp((t - ramp_start) / 10.0f, 0.0f, 1.0f);
        return {lerp_color(base, kWarmColor, u * u * 0.72f), u * 0.45f};
    }
    if (t < hot) {
        const float u = std::clamp((t - warm) / (hot - warm), 0.0f, 1.0f);
        return {lerp_color(kWarmColor, kHotColor, u), 0.45f + u * 0.55f};
    }
    return {kHotColor, 1.0f};
}

std::wstring OverlayRenderer::format_metric(const std::optional<float>& v, Metric m) const {
    switch (m) {
        case Metric::Temperature: return fmt_num(v, L"%.0f", L"\u00B0C");
        case Metric::Power: return fmt_num(v, L"%.1f", L"W");
        case Metric::Load: return fmt_num(v, L"%.0f", L"%");
        case Metric::Clock: return fmt_clock(v);
    }
    return L"\x2014";
}

std::wstring OverlayRenderer::format_secondary(const std::optional<ProcessorReading>& r, CollapsedDisplayMode mode) const {
    if (!r.has_value()) return mode == CollapsedDisplayMode::TempOnly ? L"" : L"\x2014";
    switch (mode) {
        case CollapsedDisplayMode::TempLoad: return fmt_num(r->load, L"%.0f", L"%");
        case CollapsedDisplayMode::TempOnly: return L"";
        default: return fmt_num(r->power, L"%.1f", L"W");
    }
}

void OverlayRenderer::draw_text(
    ID2D1RenderTarget* rt,
    ID2D1SolidColorBrush* solid,
    const std::wstring& text,
    IDWriteTextFormat* fmt,
    const D2D1_RECT_F& rect,
    const D2D1_COLOR_F& color,
    float opacity,
    bool tabular) const {

    if (text.empty() || !fmt || !solid || opacity <= 0.005f) return;
    solid->SetColor(with_alpha(color, opacity));

    if (tabular) {
        const float w = std::max(1.0f, rect.right - rect.left);
        const float h = std::max(1.0f, rect.bottom - rect.top);
        if (auto layout = ctx_->create_tabular_layout(text.c_str(), fmt, w, h)) {
            rt->DrawTextLayout({rect.left, rect.top}, layout.Get(), solid, D2D1_DRAW_TEXT_OPTIONS_CLIP);
            return;
        }
    }
    rt->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), fmt, rect, solid, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void OverlayRenderer::draw_shadow(
    ID2D1RenderTarget* rt,
    ID2D1SolidColorBrush* solid,
    const D2D1_RECT_F& rect,
    float radius,
    bool is_glass,
    IslandState state) const {

    if (!solid) return;
    const float max_spread = (state == IslandState::Minimal) ? (is_glass ? 9.0f : 6.0f)
                           : (state == IslandState::Peek)    ? (is_glass ? 13.0f : 9.0f)
                                                             : (is_glass ? 16.0f : 11.0f);
    const float y_off = (state == IslandState::Minimal) ? 3.5f : 7.0f;
    const float base_opacity = (state == IslandState::Minimal) ? 0.34f : 0.44f;

    constexpr int kLayers = 6;
    for (int i = kLayers; i >= 1; --i) {
        const float t = static_cast<float>(i) / static_cast<float>(kLayers);
        const float spread = max_spread * t;
        const float alpha = base_opacity * (1.0f - t) * (1.0f - t) * 0.42f;
        if (alpha <= 0.002f) continue;

        D2D1_ROUNDED_RECT rr{};
        rr.rect = {
            rect.left - spread * 0.65f,
            rect.top + y_off * t - spread * 0.35f,
            rect.right + spread * 0.65f,
            rect.bottom + y_off * t + spread * 0.75f
        };
        rr.radiusX = radius + spread * 0.55f;
        rr.radiusY = radius + spread * 0.55f;

        solid->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, alpha));
        rt->FillRoundedRectangle(rr, solid);
    }
}

void OverlayRenderer::draw_throttle_badge(
    ID2D1RenderTarget* rt,
    ID2D1SolidColorBrush* solid,
    float x,
    float y,
    uint32_t flags) const {

    if (flags == ThrottleNone || !solid) return;
    const bool is_thermal = (flags & ThrottleThermal) != 0;
    const std::wstring text = is_thermal ? L"THRM" : L"PWR";
    const float w = is_thermal ? 31.0f : 26.0f;
    const float h = 13.0f;
    const D2D1_RECT_F r{x, y, x + w, y + h};

    solid->SetColor(is_thermal ? argb(48, 251, 113, 133) : argb(44, 251, 191, 36));
    rt->FillRoundedRectangle(D2D1::RoundedRect(r, 4.0f, 4.0f), solid);
    solid->SetColor(is_thermal ? argb(104, 251, 113, 133) : argb(96, 251, 191, 36));
    rt->DrawRoundedRectangle(D2D1::RoundedRect(r, 4.0f, 4.0f), solid, 1.0f);
    draw_text(rt, solid, text, fmt_badge_.Get(), r, is_thermal ? kHotColor : kWarmColor, 1.0f, false);
}

void OverlayRenderer::draw_acrylic_grain(
    ID2D1RenderTarget* rt,
    bool software_target,
    const D2D1_RECT_F& rect,
    float opacity) const {

    if (opacity <= 0.002f) return;

    if (software_target && sw_noise_owner_ != rt) {
        sw_noise_bitmap_.Reset();
        sw_noise_brush_.Reset();
        sw_noise_owner_ = rt;
    }

    auto& bitmap = software_target ? sw_noise_bitmap_ : gpu_noise_bitmap_;
    auto& brush = software_target ? sw_noise_brush_ : gpu_noise_brush_;

    if (!brush) {
        constexpr UINT32 kTile = 128;
        std::array<uint32_t, kTile * kTile> pixels{};
        uint32_t state = 0x5A17C93Du;
        for (UINT32 i = 0; i < kTile * kTile; ++i) {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            const uint8_t n = static_cast<uint8_t>(state & 0xFFu);
            const uint8_t a = (n > 152u) ? static_cast<uint8_t>((n - 152u) * 2u) : 0u;
            pixels[i] = (static_cast<uint32_t>(a) << 24) |
                        (static_cast<uint32_t>(a) << 16) |
                        (static_cast<uint32_t>(a) << 8) |
                        static_cast<uint32_t>(a);
        }

        D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (SUCCEEDED(rt->CreateBitmap(D2D1::SizeU(kTile, kTile), pixels.data(), kTile * 4u, props, &bitmap)) &&
            bitmap) {
            D2D1_BITMAP_BRUSH_PROPERTIES bprops = D2D1::BitmapBrushProperties(
                D2D1_EXTEND_MODE_WRAP, D2D1_EXTEND_MODE_WRAP, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            rt->CreateBitmapBrush(bitmap.Get(), bprops, &brush);
        }
    }

    if (brush) {
        brush->SetOpacity(opacity);
        rt->FillRectangle(rect, brush.Get());
    }
}

void OverlayRenderer::draw_curved_double_rim(
    ID2D1RenderTarget* rt,
    const OverlayRenderState& st,
    VisualTheme theme) const {

    const D2D1_RECT_F cr = st.chrome_rect;
    const float cw = cr.right - cr.left;
    const float ch = cr.bottom - cr.top;
    if (cw <= 8.0f || ch <= 8.0f) return;

    const float peek_weight = std::clamp(st.peek_opacity + st.dashboard_opacity * 0.88f, 0.0f, 1.0f);
    const bool is_acrylic = (theme == VisualTheme::FluentAcrylic);
    const bool is_prism = (theme == VisualTheme::ChromaticPrism);

    const float top_alpha = is_acrylic
        ? (0.20f + 0.16f * peek_weight)
        : (is_prism ? (0.28f + 0.24f * peek_weight) : (0.26f + 0.26f * peek_weight));
    const float corner_alpha = top_alpha * 0.56f;
    const float bot_alpha = is_acrylic
        ? (0.05f + 0.08f * peek_weight)
        : (0.06f + 0.14f * peek_weight);

    {
        const float inset = 1.25f;
        const float rad = std::max(0.5f, st.corner_radius - inset);
        const D2D1_ROUNDED_RECT rim_rr = D2D1::RoundedRect(
            {cr.left + inset, cr.top + inset, cr.right - inset, cr.bottom - inset},
            rad, rad);

        const float top_wrap = std::clamp((rad * 0.95f) / ch, 0.10f, 0.34f);
        const float top_fade = std::min(0.52f, top_wrap + 0.18f);
        const float bot_start = std::max(0.68f, 1.0f - top_wrap - 0.12f);

        D2D1_GRADIENT_STOP stops[6] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, top_alpha)},
            {top_wrap, D2D1::ColorF(1.0f, 1.0f, 1.0f, corner_alpha)},
            {top_fade, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)},
            {bot_start, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)},
            {std::min(0.97f, 1.0f - top_wrap * 0.45f), D2D1::ColorF(1.0f, 1.0f, 1.0f, bot_alpha * 0.55f)},
            {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, bot_alpha)}
        };
        ComPtr<ID2D1GradientStopCollection> scol;
        if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 6, &scol)) && scol) {
            ComPtr<ID2D1LinearGradientBrush> brush;
            if (SUCCEEDED(rt->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties({cr.left, cr.top}, {cr.left, cr.bottom}),
                    scol.Get(), &brush)) && brush) {
                rt->DrawRoundedRectangle(rim_rr, brush.Get(), 1.0f);
            }
        }
    }

    if (peek_weight > 0.02f && ch > 32.0f) {
        const float inset2 = 2.85f;
        const float rad2 = std::max(0.5f, st.corner_radius - inset2);
        const D2D1_ROUNDED_RECT inner_rr = D2D1::RoundedRect(
            {cr.left + inset2, cr.top + inset2, cr.right - inset2, cr.bottom - inset2},
            rad2, rad2);

        const float second_top = (is_acrylic ? 0.09f : 0.17f) * peek_weight;
        const float second_bot = (is_acrylic ? 0.04f : 0.08f) * peek_weight;
        const float top_wrap = std::clamp((rad2 * 0.85f) / ch, 0.08f, 0.28f);

        D2D1_GRADIENT_STOP stops2[5] = {
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, second_top)},
            {top_wrap, D2D1::ColorF(1.0f, 1.0f, 1.0f, second_top * 0.45f)},
            {std::min(0.45f, top_wrap + 0.14f), D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)},
            {0.82f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)},
            {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, second_bot)}
        };
        ComPtr<ID2D1GradientStopCollection> scol2;
        if (SUCCEEDED(rt->CreateGradientStopCollection(stops2, 5, &scol2)) && scol2) {
            ComPtr<ID2D1LinearGradientBrush> brush2;
            if (SUCCEEDED(rt->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties({cr.left, cr.top}, {cr.left, cr.bottom}),
                    scol2.Get(), &brush2)) && brush2) {
                rt->DrawRoundedRectangle(inner_rr, brush2.Get(), 1.35f);
            }
        }
    }
}

void OverlayRenderer::draw_glass_border(
    ID2D1RenderTarget* rt,
    ID2D1SolidColorBrush* solid,
    const OverlayRenderState& st,
    VisualTheme theme,
    const ThermalAccent& cpu_accent,
    const ThermalAccent& gpu_accent) const {

    const D2D1_RECT_F cr = st.chrome_rect;
    const D2D1_ROUNDED_RECT border_rr = D2D1::RoundedRect(
        {cr.left + 0.5f, cr.top + 0.5f, cr.right - 0.5f, cr.bottom - 0.5f},
        st.corner_radius, st.corner_radius);

    if (!is_glass_theme(theme)) {
        if (solid) {
            solid->SetColor(argb(255, 62, 70, 88));
            rt->DrawRoundedRectangle(border_rr, solid, 1.0f);
        }
        return;
    }

    const bool hover_min = (st.state == IslandState::Minimal && st.hovered_chrome);
    const float expand = std::clamp(st.peek_opacity + st.dashboard_opacity, 0.0f, 1.0f);

    {
        const uint8_t top_a = (theme == VisualTheme::FluentAcrylic)
            ? (hover_min ? 116 : 86)
            : (hover_min ? 112 : 76);
        const uint8_t mid_a = hover_min ? 48 : 30;
        const uint8_t bot_a = static_cast<uint8_t>((hover_min ? 34 : 20) + static_cast<int>(10.0f * expand));

        D2D1_GRADIENT_STOP bstops[3] = {
            {0.0f, argb(top_a, 255, 255, 255)},
            {0.46f, argb(mid_a, 255, 255, 255)},
            {1.0f, argb(bot_a, 255, 255, 255)}
        };
        ComPtr<ID2D1GradientStopCollection> bcol;
        if (SUCCEEDED(rt->CreateGradientStopCollection(bstops, 3, &bcol)) && bcol) {
            ComPtr<ID2D1LinearGradientBrush> bbrush;
            if (SUCCEEDED(rt->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties({cr.left, cr.top}, {cr.left, cr.bottom}),
                    bcol.Get(), &bbrush)) && bbrush) {
                rt->DrawRoundedRectangle(border_rr, bbrush.Get(), 1.0f);
            }
        }
    }

    if (theme == VisualTheme::ChromaticPrism) {
        const D2D1_COLOR_F c0 = lerp_color(argb(255, 255, 96, 168), cpu_accent.color, 0.55f + 0.45f * cpu_accent.heat);
        const D2D1_COLOR_F c1 = lerp_color(argb(255, 94, 234, 212), cpu_accent.color, 0.35f + 0.65f * cpu_accent.heat);
        const D2D1_COLOR_F c2 = argb(255, 130, 215, 255);
        const D2D1_COLOR_F c3 = lerp_color(argb(255, 184, 132, 255), gpu_accent.color, 0.40f + 0.60f * gpu_accent.heat);
        const D2D1_COLOR_F c4 = lerp_color(argb(255, 244, 114, 182), gpu_accent.color, 0.55f + 0.45f * gpu_accent.heat);

        const float peak_heat = std::max(cpu_accent.heat, gpu_accent.heat);
        const float prism_alpha = std::clamp(0.56f + 0.14f * expand + 0.22f * peak_heat + (hover_min ? 0.10f : 0.0f), 0.0f, 0.92f);

        D2D1_GRADIENT_STOP pstops[5] = {
            {0.00f, with_alpha(c0, prism_alpha)},
            {0.26f, with_alpha(c1, prism_alpha * 0.92f)},
            {0.50f, with_alpha(c2, prism_alpha * 0.78f)},
            {0.74f, with_alpha(c3, prism_alpha * 0.92f)},
            {1.00f, with_alpha(c4, prism_alpha)}
        };
        ComPtr<ID2D1GradientStopCollection> pcol;
        if (SUCCEEDED(rt->CreateGradientStopCollection(pstops, 5, &pcol)) && pcol) {
            ComPtr<ID2D1LinearGradientBrush> pbrush;
            if (SUCCEEDED(rt->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties({cr.left, cr.top}, {cr.right, cr.bottom}),
                    pcol.Get(), &pbrush)) && pbrush) {
                rt->DrawRoundedRectangle(border_rr, pbrush.Get(), 1.25f);
            }
        }
    } else {
        const float base_scale = (theme == VisualTheme::FluentAcrylic) ? 0.76f : 1.0f;
        const float cpu_a = std::clamp((0.28f + 0.36f * cpu_accent.heat + 0.06f * expand) * base_scale, 0.0f, 0.72f);
        const float gpu_a = std::clamp((0.28f + 0.36f * gpu_accent.heat + 0.06f * expand) * base_scale, 0.0f, 0.72f);

        D2D1_GRADIENT_STOP tstops[5] = {
            {0.00f, with_alpha(cpu_accent.color, cpu_a)},
            {0.34f, with_alpha(cpu_accent.color, cpu_a * 0.45f)},
            {0.50f, argb(14, 255, 255, 255)},
            {0.66f, with_alpha(gpu_accent.color, gpu_a * 0.45f)},
            {1.00f, with_alpha(gpu_accent.color, gpu_a)}
        };
        ComPtr<ID2D1GradientStopCollection> tcol;
        if (SUCCEEDED(rt->CreateGradientStopCollection(tstops, 5, &tcol)) && tcol) {
            ComPtr<ID2D1LinearGradientBrush> tbrush;
            if (SUCCEEDED(rt->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties({cr.left, cr.top}, {cr.right, cr.top}),
                    tcol.Get(), &tbrush)) && tbrush) {
                const float stroke_w = (std::max(cpu_accent.heat, gpu_accent.heat) > 0.55f) ? 1.2f : 1.0f;
                rt->DrawRoundedRectangle(border_rr, tbrush.Get(), stroke_w);
            }
        }
    }
}

void OverlayRenderer::draw_retracted_bar(
    ID2D1RenderTarget* rt,
    const OverlayRenderState& st,
    const ThermalAccent& cpu_accent,
    const ThermalAccent& gpu_accent,
    float opacity) const {

    if (opacity <= 0.01f) return;
    const D2D1_RECT_F cr = st.chrome_rect;
    const float cw = cr.right - cr.left;
    const float ch = cr.bottom - cr.top;
    if (cw <= 4.0f || ch <= 1.0f) return;

    const bool gpu_sleep = st.snapshot && st.snapshot->gpu && st.snapshot->gpu->is_sleeping;
    constexpr float kCoreInset = 0.35f;
    constexpr float kCoreHeight = 1.85f;
    constexpr float kHaloRadiusY = 5.5f;
    const float core_top = cr.top + kCoreInset;
    const float core_bottom = std::min(cr.bottom, core_top + kCoreHeight);
    const float core_center_y = (core_top + core_bottom) * 0.5f;
    const float halo_radius_x = cw * 0.40f;
    const D2D1_RECT_F halo_bounds{
        cr.left - cw * 0.10f, cr.top, cr.right + cw * 0.10f, core_center_y + kHaloRadiusY
    };

    const auto draw_halo = [&](float center_x, D2D1_COLOR_F color, float strength) {
        const float alpha = strength * opacity;
        const D2D1_GRADIENT_STOP stops[] = {
            {0.00f, with_alpha(color, alpha)},
            {0.40f, with_alpha(color, alpha * 0.50f)},
            {0.72f, with_alpha(color, alpha * 0.12f)},
            {1.00f, with_alpha(color, 0.0f)}
        };
        ComPtr<ID2D1GradientStopCollection> gradient;
        if (FAILED(rt->CreateGradientStopCollection(stops, _countof(stops), &gradient))) return;

        ComPtr<ID2D1RadialGradientBrush> brush;
        const auto props = D2D1::RadialGradientBrushProperties(
            {center_x, core_center_y}, {0.0f, 0.0f}, halo_radius_x, kHaloRadiusY);
        if (SUCCEEDED(rt->CreateRadialGradientBrush(props, gradient.Get(), &brush))) {
            rt->FillRectangle(halo_bounds, brush.Get());
        }
    };
    draw_halo(cr.left + cw * 0.30f, cpu_accent.color, 0.23f + 0.12f * cpu_accent.heat);
    draw_halo(cr.left + cw * 0.70f, gpu_accent.color, gpu_sleep ? 0.08f : 0.23f + 0.12f * gpu_accent.heat);

    const auto draw_strip = [&](const D2D1_RECT_F& rect, const auto& stops) {
        ComPtr<ID2D1GradientStopCollection> gradient;
        if (FAILED(rt->CreateGradientStopCollection(stops, _countof(stops), &gradient))) return;

        ComPtr<ID2D1LinearGradientBrush> brush;
        const auto props = D2D1::LinearGradientBrushProperties(
            {rect.left, rect.top}, {rect.right, rect.top});
        if (SUCCEEDED(rt->CreateLinearGradientBrush(props, gradient.Get(), &brush))) {
            const float radius = (rect.bottom - rect.top) * 0.5f;
            rt->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), brush.Get());
        }
    };

    constexpr auto kContrast = argb(255, 18, 23, 37);
    const D2D1_GRADIENT_STOP contrast_stops[] = {
        {0.00f, with_alpha(kContrast, 0.0f)},
        {0.15f, with_alpha(kContrast, opacity * 0.44f)},
        {0.85f, with_alpha(kContrast, opacity * 0.44f)},
        {1.00f, with_alpha(kContrast, 0.0f)}
    };
    draw_strip({cr.left, cr.top, cr.right, std::min(cr.bottom, core_bottom + 0.8f)}, contrast_stops);

    const float cpu_core = (0.96f + 0.04f * cpu_accent.heat) * opacity;
    const float gpu_core = (gpu_sleep ? 0.60f : 0.96f + 0.04f * gpu_accent.heat) * opacity;
    const D2D1_GRADIENT_STOP core_stops[] = {
        {0.00f, with_alpha(cpu_accent.color, 0.0f)},
        {0.10f, with_alpha(cpu_accent.color, cpu_core * 0.55f)},
        {0.23f, with_alpha(cpu_accent.color, cpu_core)},
        {0.42f, with_alpha(cpu_accent.color, cpu_core)},
        {0.58f, with_alpha(gpu_accent.color, gpu_core)},
        {0.77f, with_alpha(gpu_accent.color, gpu_core)},
        {0.90f, with_alpha(gpu_accent.color, gpu_core * 0.55f)},
        {1.00f, with_alpha(gpu_accent.color, 0.0f)}
    };
    draw_strip({cr.left, core_top, cr.right, core_bottom}, core_stops);
}

bool OverlayRenderer::render(ID2D1RenderTarget* rt, const OverlayRenderState& st, DashboardLayout& out_layout) const {
    if (!rt || !ctx_ || !st.settings) return false;

    const UserSettings& s = *st.settings;
    const VisualTheme theme = s.theme;
    const bool is_glass = is_glass_theme(theme);
    const D2D1_RECT_F cr = st.chrome_rect;
    const float cw = cr.right - cr.left;
    const float ch = cr.bottom - cr.top;
    if (cw <= 1.0f || ch <= 1.0f) return false;

    ComPtr<ID2D1SolidColorBrush> solid;
    if (FAILED(rt->CreateSolidColorBrush(kTextColor, &solid)) || !solid) return false;

    out_layout = compute_dashboard_layout(cr, st.has_status_banner);

    const auto cpu_temp = (st.snapshot && st.snapshot->cpu) ? st.snapshot->cpu->temperature : std::nullopt;
    const bool gpu_sleep = (st.snapshot && st.snapshot->gpu && st.snapshot->gpu->is_sleeping);
    const auto gpu_temp = (st.snapshot && st.snapshot->gpu && !gpu_sleep) ? st.snapshot->gpu->temperature : std::nullopt;
    const ThermalAccent cpu_accent = thermal_edge_accent(cpu_temp, false, false, s);
    const ThermalAccent gpu_accent = thermal_edge_accent(gpu_temp, true, gpu_sleep, s);

    const float pill_vis = st.retract_is_top_bar
        ? (1.0f - smoothstepf(0.42f, 0.92f, st.retract_progress))
        : 1.0f;
    const float bar_vis = st.retract_is_top_bar
        ? smoothstepf(0.28f, 0.90f, st.retract_progress)
        : 0.0f;

    if (pill_vis > 0.01f && ch > 4.0f) {
        const bool use_fade_layer = pill_vis < 0.99f;
        ComPtr<ID2D1Layer> fade_layer;
        bool pushed_fade = false;
        if (use_fade_layer) {
            if (!st.software_target || SUCCEEDED(rt->CreateLayer(nullptr, &fade_layer))) {
                rt->PushLayer(
                    D2D1::LayerParameters(
                        D2D1::InfiniteRect(),
                        nullptr,
                        D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                        D2D1::IdentityMatrix(),
                        pill_vis),
                    fade_layer.Get());
                pushed_fade = true;
            }
        }

        if (ch >= 12.0f) {
            draw_shadow(rt, solid.Get(), cr, st.corner_radius, is_glass, st.state);
        }

        const D2D1_COLOR_F surface_color = resolve_surface_color(st, theme);
        const D2D1_ROUNDED_RECT outer_rr = D2D1::RoundedRect(cr, st.corner_radius, st.corner_radius);
        solid->SetColor(surface_color);
        rt->FillRoundedRectangle(outer_rr, solid.Get());

        ComPtr<ID2D1RoundedRectangleGeometry> clip_geom;
        const D2D1_RECT_F inner_r{cr.left + 1.0f, cr.top + 1.0f, cr.right - 1.0f, cr.bottom - 1.0f};
        const float inner_rad = std::max(0.5f, st.corner_radius - 1.0f);
        ctx_->d2d_factory()->CreateRoundedRectangleGeometry(D2D1::RoundedRect(inner_r, inner_rad, inner_rad), &clip_geom);

        ComPtr<ID2D1Layer> clip_layer;
        bool pushed_clip = false;
        if (clip_geom) {
            if (!st.software_target || SUCCEEDED(rt->CreateLayer(nullptr, &clip_layer))) {
                rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip_geom.Get()), clip_layer.Get());
                pushed_clip = true;
            }
        }

        if (is_glass) {
            auto draw_corner_glow = [&](float cx_frac, D2D1_COLOR_F base, float alpha) {
                D2D1_GRADIENT_STOP stops[2] = {
                    {0.0f, {base.r, base.g, base.b, alpha}},
                    {1.0f, {base.r, base.g, base.b, 0.0f}}
                };
                ComPtr<ID2D1GradientStopCollection> scol;
                if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, &scol)) && scol) {
                    const D2D1_POINT_2F center{cr.left + cw * cx_frac, cr.top + ch * 0.16f};
                    ComPtr<ID2D1RadialGradientBrush> rbrush;
                    if (SUCCEEDED(rt->CreateRadialGradientBrush(
                            D2D1::RadialGradientBrushProperties(center, {0, 0}, cw * 0.56f, ch * 0.72f),
                            scol.Get(), &rbrush)) && rbrush) {
                        rt->FillRectangle(cr, rbrush.Get());
                    }
                }
            };

            const float theme_glow = (theme == VisualTheme::FluentAcrylic) ? 0.65f
                                   : (theme == VisualTheme::ChromaticPrism ? 1.15f : 1.0f);
            const float glow_mul = theme_glow * (1.0f - 0.26f * st.minimal_opacity);
            const float cpu_glow_a = ((44.0f + 24.0f * cpu_accent.heat) / 255.0f) * glow_mul;
            const float gpu_glow_a = gpu_sleep
                ? ((20.0f / 255.0f) * glow_mul)
                : (((46.0f + 24.0f * gpu_accent.heat) / 255.0f) * glow_mul);

            draw_corner_glow(0.14f, cpu_accent.color, cpu_glow_a);
            draw_corner_glow(0.86f, gpu_accent.color, gpu_glow_a);

            if (theme == VisualTheme::FluentAcrylic) {
                draw_acrylic_grain(rt, st.software_target, cr, 0.085f);
            }

            draw_curved_double_rim(rt, st, theme);
        }

        if (st.minimal_opacity > 0.01f) {
            draw_minimal(rt, solid.Get(), st);
        }
        if (st.peek_opacity > 0.01f) {
            draw_peek(rt, solid.Get(), st);
        }
        if (st.dashboard_opacity > 0.01f) {
            draw_dashboard(rt, solid.Get(), st, out_layout);
        }

        if (pushed_clip) {
            rt->PopLayer();
        }

        draw_glass_border(rt, solid.Get(), st, theme, cpu_accent, gpu_accent);

        if (pushed_fade) {
            rt->PopLayer();
        }
    }

    if (bar_vis > 0.01f) {
        draw_retracted_bar(rt, st, cpu_accent, gpu_accent, bar_vis);
    }
    return true;
}

void OverlayRenderer::draw_minimal(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* solid, const OverlayRenderState& st) const {
    const UserSettings& s = *st.settings;
    const bool is_glass = is_glass_theme(s.theme);
    const float op = st.minimal_opacity;
    const D2D1_RECT_F cr = st.chrome_rect;

    if (!is_glass && st.hovered_chrome && st.state == IslandState::Minimal) {
        solid->SetColor(argb(static_cast<uint8_t>(14 * op), 255, 255, 255));
        rt->FillRectangle(cr, solid);
    }

    const auto cpu = st.snapshot ? st.snapshot->cpu : std::nullopt;
    const auto gpu = st.snapshot ? st.snapshot->gpu : std::nullopt;
    const bool gpu_sleep = gpu.has_value() && gpu->is_sleeping;
    const auto pill_text = [is_glass](D2D1_COLOR_F color) {
        return is_glass ? lerp_color(color, kTextColor, 0.38f) : color;
    };
    const auto temperature_text_color = [&](const std::optional<float>& value, bool is_gpu) {
        return value && std::isfinite(*value)
            ? pill_text(thermal_color(value, is_gpu, s))
            : kPowerColor;
    };

    const auto cpu_value = cpu ? cpu->temperature : std::nullopt;
    const auto gpu_value = gpu ? gpu->temperature : std::nullopt;
    const std::wstring cpu_temp = fmt_num(cpu_value, L"%.0f", L"\u00B0C");
    const std::wstring cpu_sec = format_secondary(cpu, s.collapsed_mode);
    const D2D1_COLOR_F cpu_c = temperature_text_color(cpu_value, false);

    const std::wstring gpu_temp = gpu_sleep ? L"Idle" : fmt_num(gpu_value, L"%.0f", L"\u00B0C");
    const std::wstring gpu_sec = gpu_sleep ? L"D3" : format_secondary(gpu, s.collapsed_mode);
    const D2D1_COLOR_F gpu_c = gpu_sleep ? pill_text(kQuietColor) : temperature_text_color(gpu_value, true);

    const float cy = (cr.top + cr.bottom) * 0.5f;
    const float cx = (cr.left + cr.right) * 0.5f;

    solid->SetColor(with_alpha(argb(36, 255, 255, 255), op));
    rt->DrawLine({cx, cy - 5.5f}, {cx, cy + 5.5f}, solid, 1.0f);

    const bool show_sec = (s.collapsed_mode != CollapsedDisplayMode::TempOnly);
    const float temp_w = 36.0f;
    const float sec_w = (s.collapsed_mode == CollapsedDisplayMode::TempLoad) ? 35.0f : (show_sec ? 47.0f : 0.0f);
    const float block_w = 5.5f + 4.0f + temp_w + (show_sec ? (4.0f + sec_w) : 0.0f);

    auto draw_side = [&](float side_left, float side_right, D2D1_COLOR_F dot_c,
                         const std::wstring& temp, D2D1_COLOR_F temp_c,
                         const std::wstring& sec, D2D1_COLOR_F sec_c) {
        const float start_x = side_left + ((side_right - side_left) - block_w) * 0.5f;
        solid->SetColor(with_alpha(dot_c, op));
        rt->FillEllipse(D2D1::Ellipse({start_x + 2.75f, cy}, 2.75f, 2.75f), solid);
        const float temp_x = start_x + 9.5f;
        draw_text(rt, solid, temp, fmt_pill_temp_.Get(), {temp_x, cr.top, temp_x + temp_w, cr.bottom}, temp_c, op);
        if (show_sec) {
            const float sec_x = temp_x + temp_w + 4.0f;
            draw_text(rt, solid, sec, fmt_pill_sec_.Get(), {sec_x, cr.top, sec_x + sec_w, cr.bottom}, sec_c, op);
        }
    };

    draw_side(cr.left + 10.0f, cx - 5.0f, kCpuColor, cpu_temp, cpu_c, cpu_sec, kPowerColor);
    draw_side(cx + 5.0f, cr.right - 10.0f, gpu_sleep ? kSleepDot : kGpuColor,
              gpu_temp, gpu_c, gpu_sec, gpu_sleep ? pill_text(kQuietColor) : kPowerColor);
}

void OverlayRenderer::draw_peek(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* solid, const OverlayRenderState& st) const {
    const UserSettings& s = *st.settings;
    const float op = st.peek_opacity;
    const D2D1_RECT_F cr = st.chrome_rect;

    const auto cpu = st.snapshot ? st.snapshot->cpu : std::nullopt;
    const auto gpu = st.snapshot ? st.snapshot->gpu : std::nullopt;
    const bool gpu_sleep = gpu.has_value() && gpu->is_sleeping;

    const float pad_x = 13.0f;
    const float pad_y = 10.0f;
    const float cx = (cr.left + cr.right) * 0.5f;

    solid->SetColor(with_alpha(argb(30, 255, 255, 255), op));
    rt->DrawLine({cx, cr.top + 16.0f}, {cx, cr.bottom - 16.0f}, solid, 1.0f);

    auto draw_half = [&](float left, float right, bool is_gpu, const std::optional<ProcessorReading>& r, bool sleeping) {
        const float y0 = cr.top + pad_y;
        solid->SetColor(with_alpha(sleeping ? kSleepDot : (is_gpu ? kGpuColor : kCpuColor), op));
        rt->FillEllipse(D2D1::Ellipse({left + 2.75f, y0 + 6.0f}, 2.75f, 2.75f), solid);
        draw_text(rt, solid, is_gpu ? L"GPU" : L"CPU", fmt_caption_.Get(), {left + 10.5f, y0, left + 40.0f, y0 + 12.0f}, kQuietColor, op, false);
        if (!sleeping && r.has_value() && r->throttle != ThrottleNone && op > 0.7f) {
            draw_throttle_badge(rt, solid, left + 36.0f, y0 - 0.5f, r->throttle);
        }

        const std::wstring temp_str = sleeping ? L"Idle" : fmt_num(r ? r->temperature : std::nullopt, L"%.0f", L"\u00B0C");
        const D2D1_COLOR_F temp_c = sleeping ? kQuietColor : thermal_color(r ? r->temperature : std::nullopt, is_gpu, s);
        draw_text(rt, solid, temp_str, fmt_peek_temp_.Get(), {left, y0 + 13.0f, right, y0 + 38.0f}, temp_c, op);

        const float sub_y = y0 + 39.0f;
        if (sleeping) {
            draw_text(rt, solid, L"dGPU sleeping (D3)", fmt_peek_sub_left_.Get(), {left, sub_y, right, sub_y + 15.0f}, kQuietColor, op, false);
        } else {
            draw_text(rt, solid, fmt_num(r ? r->power : std::nullopt, L"%.1f", L"W"), fmt_peek_sub_left_.Get(), {left, sub_y, left + 44.0f, sub_y + 15.0f}, kSubtleColor, op);
            draw_text(rt, solid, L"\x00B7", fmt_peek_sub_center_.Get(), {left + 44.0f, sub_y, left + 51.0f, sub_y + 15.0f}, kQuietColor, op, false);
            draw_text(rt, solid, fmt_num(r ? r->load : std::nullopt, L"%.0f", L"%"), fmt_peek_sub_right_.Get(), {left + 51.0f, sub_y, left + 79.0f, sub_y + 15.0f}, kSubtleColor, op);
            draw_text(rt, solid, L"\x00B7", fmt_peek_sub_center_.Get(), {left + 79.0f, sub_y, left + 86.0f, sub_y + 15.0f}, kQuietColor, op, false);
            draw_text(rt, solid, fmt_clock(r ? r->clock : std::nullopt), fmt_peek_sub_ellipsis_.Get(), {left + 86.0f, sub_y, right, sub_y + 15.0f}, kSubtleColor, op);
        }
    };

    draw_half(cr.left + pad_x, cx - 10.0f, false, cpu, false);
    draw_half(cx + 10.0f, cr.right - pad_x, true, gpu, gpu_sleep);
}

void OverlayRenderer::draw_dashboard(
    ID2D1RenderTarget* rt,
    ID2D1SolidColorBrush* solid,
    const OverlayRenderState& st,
    const DashboardLayout& lay) const {

    const UserSettings& s = *st.settings;
    const bool is_glass = is_glass_theme(s.theme);
    const float op = st.dashboard_opacity;

    D2D1_MATRIX_3X2_F saved_xf{};
    rt->GetTransform(&saved_xf);
    if (std::fabs(st.dashboard_slide_y) > 0.05f) {
        rt->SetTransform(D2D1::Matrix3x2F::Translation(0.0f, st.dashboard_slide_y) * saved_xf);
    }

    const auto cpu = st.snapshot ? st.snapshot->cpu : std::nullopt;
    const auto gpu = st.snapshot ? st.snapshot->gpu : std::nullopt;
    const bool gpu_sleep = gpu.has_value() && gpu->is_sleeping;

    if (st.hovered_region == HitRegion::DashboardHeader) {
        solid->SetColor(with_alpha(argb(10, 255, 255, 255), op));
        rt->FillRoundedRectangle(D2D1::RoundedRect(lay.header, 10.0f, 10.0f), solid);
    }

    const float hcx = (lay.header.left + lay.header.right) * 0.5f;
    solid->SetColor(with_alpha(argb(28, 255, 255, 255), op));
    rt->DrawLine({hcx, lay.header.top + 10.0f}, {hcx, lay.header.bottom - 10.0f}, solid, 1.0f);

    auto draw_header_half = [&](float left, float right, bool is_gpu, const std::optional<ProcessorReading>& r, bool sleeping) {
        const float y0 = lay.header.top + 2.0f;
        solid->SetColor(with_alpha(sleeping ? kSleepDot : (is_gpu ? kGpuColor : kCpuColor), op));
        rt->FillEllipse(D2D1::Ellipse({left + 2.75f, y0 + 5.5f}, 2.75f, 2.75f), solid);
        draw_text(rt, solid, is_gpu ? L"GPU" : L"CPU", fmt_caption_.Get(), {left + 10.0f, y0, left + 40.0f, y0 + 11.0f}, kQuietColor, op, false);
        if (!sleeping && r.has_value() && r->throttle != ThrottleNone && op > 0.7f) {
            draw_throttle_badge(rt, solid, left + 35.0f, y0 - 1.0f, r->throttle);
        }

        const std::wstring temp_s = sleeping ? L"Idle" : fmt_num(r ? r->temperature : std::nullopt, L"%.0f", L"\u00B0C");
        const D2D1_COLOR_F temp_c = sleeping ? kQuietColor : thermal_color(r ? r->temperature : std::nullopt, is_gpu, s);
        const std::wstring pwr_s = sleeping ? L"0.0W" : fmt_num(r ? r->power : std::nullopt, L"%.1f", L"W");

        draw_text(rt, solid, temp_s, fmt_dash_temp_.Get(), {left, y0 + 12.5f, left + 46.0f, y0 + 32.0f}, temp_c, op);
        draw_text(rt, solid, pwr_s, fmt_dash_power_.Get(), {left + 48.0f, y0 + 12.5f, right, y0 + 31.0f}, kPowerColor, op);

        const float y2 = y0 + 33.5f;
        if (sleeping) {
            draw_text(rt, solid, L"dGPU sleeping (D3)", fmt_dash_sub_left_.Get(), {left, y2, right, y2 + 13.0f}, kQuietColor, op, false);
        } else {
            draw_text(rt, solid, fmt_num(r ? r->load : std::nullopt, L"%.0f", L"%"), fmt_dash_sub_left_.Get(), {left, y2, left + 31.0f, y2 + 13.0f}, kQuietColor, op);
            draw_text(rt, solid, L"\x00B7", fmt_dash_sub_center_.Get(), {left + 31.0f, y2, left + 39.0f, y2 + 13.0f}, kQuietColor, op, false);
            draw_text(rt, solid, fmt_clock(r ? r->clock : std::nullopt), fmt_dash_sub_ellipsis_.Get(), {left + 39.0f, y2, right, y2 + 13.0f}, kQuietColor, op);
        }
    };

    draw_header_half(lay.header.left + 2.0f, hcx - 8.0f, false, cpu, false);
    draw_header_half(hcx + 8.0f, lay.header.right - 2.0f, true, gpu, gpu_sleep);

    auto draw_icon_btn = [&](const D2D1_RECT_F& r, HitRegion reg, bool active_pin) {
        const bool hov = (st.hovered_region == reg);
        const bool prs = (st.pressed_region == reg);
        D2D1_COLOR_F bg = argb(0, 255, 255, 255);
        D2D1_COLOR_F brd = argb(0, 255, 255, 255);
        if (active_pin) {
            bg = argb(34, 111, 231, 207);
            brd = argb(70, 111, 231, 207);
        } else if (prs) {
            bg = argb(48, 255, 255, 255);
        } else if (hov) {
            bg = argb(30, 255, 255, 255);
        }
        if (bg.a > 0.0f) {
            solid->SetColor(with_alpha(bg, op));
            rt->FillRoundedRectangle(D2D1::RoundedRect(r, 12.0f, 12.0f), solid);
        }
        if (brd.a > 0.0f) {
            solid->SetColor(with_alpha(brd, op));
            rt->DrawRoundedRectangle(D2D1::RoundedRect(r, 12.0f, 12.0f), solid, 1.0f);
        }
    };

    draw_icon_btn(lay.pin_btn, HitRegion::PinButton, st.pinned);
    {
        const float px = lay.pin_btn.left + 6.75f;
        const float py = lay.pin_btn.top + 6.25f;
        const D2D1_POINT_2F pts[] = {
            {px + 2.6f, py + 0.0f}, {px + 7.9f, py + 0.0f}, {px + 7.2f, py + 4.7f},
            {px + 10.5f, py + 6.8f}, {px + 5.9f, py + 6.8f}, {px + 5.25f, py + 11.5f},
            {px + 4.6f, py + 6.8f}, {px + 0.0f, py + 6.8f}, {px + 3.3f, py + 4.7f}
        };
        ComPtr<ID2D1PathGeometry> geom;
        if (SUCCEEDED(ctx_->d2d_factory()->CreatePathGeometry(&geom)) && geom) {
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(geom->Open(&sink)) && sink) {
                sink->BeginFigure(pts[0], D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLines(pts + 1, static_cast<UINT32>(_countof(pts) - 1));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                solid->SetColor(with_alpha(st.pinned ? kCpuColor : kQuietColor, op));
                rt->FillGeometry(geom.Get(), solid);
            }
        }
    }

    draw_icon_btn(lay.collapse_btn, HitRegion::CollapseButton, false);
    {
        const float cx0 = lay.collapse_btn.left + 7.5f;
        const float cy0 = lay.collapse_btn.top + 9.75f;
        solid->SetColor(with_alpha(argb(255, 168, 178, 200), op));
        rt->DrawLine({cx0, cy0 + 4.5f}, {cx0 + 4.5f, cy0}, solid, 1.6f, round_cap_stroke_.Get());
        rt->DrawLine({cx0 + 4.5f, cy0}, {cx0 + 9.0f, cy0 + 4.5f}, solid, 1.6f, round_cap_stroke_.Get());
    }

    {
        const D2D1_ROUNDED_RECT trr = D2D1::RoundedRect(lay.seg_track, 13.0f, 13.0f);
        solid->SetColor(with_alpha(is_glass ? argb(150, 8, 10, 18) : argb(224, 11, 13, 18), op));
        rt->FillRoundedRectangle(trr, solid);
        solid->SetColor(with_alpha(argb(30, 255, 255, 255), op));
        rt->DrawRoundedRectangle(trr, solid, 1.0f);

        const float tab_w = (lay.seg_track.right - lay.seg_track.left - 4.0f) / 4.0f;
        const float thumb_l = lay.seg_track.left + 2.0f + st.seg_thumb_pos * tab_w;
        const D2D1_RECT_F thumb_r{thumb_l, lay.seg_track.top + 2.0f, thumb_l + tab_w, lay.seg_track.bottom - 2.0f};
        const D2D1_ROUNDED_RECT thumb_rr = D2D1::RoundedRect(thumb_r, 11.0f, 11.0f);

        if (is_glass) {
            D2D1_GRADIENT_STOP ts[2] = {
                {0.0f, with_alpha(argb(59, 255, 255, 255), op)},
                {1.0f, with_alpha(argb(30, 255, 255, 255), op)}
            };
            ComPtr<ID2D1GradientStopCollection> tc;
            if (SUCCEEDED(rt->CreateGradientStopCollection(ts, 2, &tc)) && tc) {
                ComPtr<ID2D1LinearGradientBrush> tb;
                if (SUCCEEDED(rt->CreateLinearGradientBrush(
                        D2D1::LinearGradientBrushProperties({thumb_r.left, thumb_r.top}, {thumb_r.left, thumb_r.bottom}),
                        tc.Get(), &tb)) && tb) {
                    rt->FillRoundedRectangle(thumb_rr, tb.Get());
                }
            }
        } else {
            solid->SetColor(with_alpha(argb(34, 255, 255, 255), op));
            rt->FillRoundedRectangle(thumb_rr, solid);
        }

        solid->SetColor(with_alpha(is_glass ? argb(54, 255, 255, 255) : argb(28, 255, 255, 255), op));
        rt->DrawRoundedRectangle(thumb_rr, solid, 1.0f);

        const wchar_t* labels[4] = {L"Temp", L"Power", L"Load", L"Clock"};
        const HitRegion tab_regs[4] = {HitRegion::TabTemp, HitRegion::TabPower, HitRegion::TabLoad, HitRegion::TabClock};
        for (int i = 0; i < 4; ++i) {
            const bool active = (static_cast<int>(st.metric) == i);
            const bool hov = (st.hovered_region == tab_regs[i]);
            draw_text(rt, solid, labels[i], active ? fmt_seg_tab_bold_.Get() : fmt_seg_tab_.Get(),
                      lay.tab_rects[i], (active || hov) ? kTextColor : kQuietColor, op, false);
        }
    }

    {
        if (st.hovered_region == HitRegion::RangeButton) {
            const D2D1_ROUNDED_RECT rrr = D2D1::RoundedRect(lay.range_btn, 10.0f, 10.0f);
            solid->SetColor(with_alpha(argb(20, 255, 255, 255), op));
            rt->FillRoundedRectangle(rrr, solid);
            solid->SetColor(with_alpha(argb(32, 255, 255, 255), op));
            rt->DrawRoundedRectangle(rrr, solid, 1.0f);
        }

        const bool has_err = (st.snapshot && st.snapshot->error.has_value());
        const D2D1_COLOR_F dot_c = has_err ? kWarmColor : kLiveGreen;
        const float dot_op = op * (st.live_heartbeat_bright ? 1.0f : 0.55f);
        const D2D1_POINT_2F dot_pt{lay.range_btn.left + 12.0f, (lay.range_btn.top + lay.range_btn.bottom) * 0.5f};

        D2D1_GRADIENT_STOP ds[2] = {
            {0.0f, with_alpha(dot_c, 0.6f * dot_op)},
            {1.0f, with_alpha(dot_c, 0.0f)}
        };
        ComPtr<ID2D1GradientStopCollection> dc_col;
        if (SUCCEEDED(rt->CreateGradientStopCollection(ds, 2, &dc_col)) && dc_col) {
            ComPtr<ID2D1RadialGradientBrush> gb;
            if (SUCCEEDED(rt->CreateRadialGradientBrush(
                    D2D1::RadialGradientBrushProperties(dot_pt, {0, 0}, 6.0f, 6.0f),
                    dc_col.Get(), &gb)) && gb) {
                rt->FillEllipse(D2D1::Ellipse(dot_pt, 6.0f, 6.0f), gb.Get());
            }
        }
        solid->SetColor(with_alpha(dot_c, dot_op));
        rt->FillEllipse(D2D1::Ellipse(dot_pt, 3.0f, 3.0f), solid);

        const wchar_t* range_str = (s.history_range == TimeRange::Minutes5) ? L"5m"
                                 : (s.history_range == TimeRange::Minutes15) ? L"15m" : L"60s";
        draw_text(rt, solid, range_str, fmt_range_.Get(),
                  {lay.range_btn.left + 21.0f, lay.range_btn.top, lay.range_btn.right - 4.0f, lay.range_btn.bottom},
                  kQuietColor, op, false);
    }

    draw_card(rt, solid, st, lay.cpu_card, lay.cpu_chart, false);
    draw_card(rt, solid, st, lay.gpu_card, lay.gpu_chart, true);

    if (st.has_status_banner && !st.warning_text.empty()) {
        const D2D1_ROUNDED_RECT brr = D2D1::RoundedRect(lay.status_banner, 8.0f, 8.0f);
        solid->SetColor(with_alpha(argb(38, 251, 191, 36), op));
        rt->FillRoundedRectangle(brr, solid);
        solid->SetColor(with_alpha(argb(72, 251, 191, 36), op));
        rt->DrawRoundedRectangle(brr, solid, 1.0f);

        const bool err = (st.snapshot && st.snapshot->error.has_value());
        const float bcy = (lay.status_banner.top + lay.status_banner.bottom) * 0.5f;
        solid->SetColor(with_alpha(err ? kHotColor : kWarmColor, op));
        rt->FillEllipse(D2D1::Ellipse({lay.status_banner.left + 11.0f, bcy}, 2.75f, 2.75f), solid);

        draw_text(rt, solid, st.warning_text, fmt_banner_.Get(),
                  {lay.status_banner.left + 20.0f, lay.status_banner.top, lay.status_banner.right - 8.0f, lay.status_banner.bottom},
                  kTextColor, op, false);
    }

    rt->SetTransform(saved_xf);
}

void OverlayRenderer::draw_card(
    ID2D1RenderTarget* rt,
    ID2D1SolidColorBrush* solid,
    const OverlayRenderState& st,
    const D2D1_RECT_F& card,
    const D2D1_RECT_F& chart_rect,
    bool is_gpu) const {

    const UserSettings& s = *st.settings;
    const VisualTheme theme = s.theme;
    const bool is_glass = is_glass_theme(theme);
    const float op = st.dashboard_opacity;

    const float rad = (theme == VisualTheme::PrecisionDark) ? 8.0f
                    : (theme == VisualTheme::FluentAcrylic ? 11.0f : 14.0f);

    D2D1_COLOR_F card_fill = argb(255, 26, 30, 40);
    D2D1_COLOR_F card_border = argb(255, 49, 56, 71);
    if (is_glass) {
        if (theme == VisualTheme::FluentAcrylic) {
            card_fill = argb(132, 10, 12, 20);
            card_border = argb(40, 255, 255, 255);
        } else if (theme == VisualTheme::ChromaticPrism) {
            card_fill = argb(128, 7, 10, 18);
            card_border = argb(38, 255, 255, 255);
        } else {
            card_fill = argb(122, 8, 11, 20);
            card_border = argb(36, 255, 255, 255);
        }
    }

    const D2D1_ROUNDED_RECT crr = D2D1::RoundedRect(card, rad, rad);
    solid->SetColor(with_alpha(card_fill, op));
    rt->FillRoundedRectangle(crr, solid);

    if (is_glass && theme == VisualTheme::ChromaticPrism) {
        const auto reading = st.snapshot ? (is_gpu ? st.snapshot->gpu : st.snapshot->cpu) : std::nullopt;
        const bool sleeping = is_gpu && reading.has_value() && reading->is_sleeping;
        const auto accent = thermal_edge_accent(
            (reading && !sleeping) ? reading->temperature : std::nullopt, is_gpu, sleeping, s);
        D2D1_GRADIENT_STOP cstops[2] = {
            {0.0f, with_alpha(accent.color, (0.32f + 0.20f * accent.heat) * op)},
            {1.0f, with_alpha(argb(30, 255, 255, 255), op)}
        };
        ComPtr<ID2D1GradientStopCollection> ccol;
        if (SUCCEEDED(rt->CreateGradientStopCollection(cstops, 2, &ccol)) && ccol) {
            ComPtr<ID2D1LinearGradientBrush> cbrd;
            if (SUCCEEDED(rt->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties({card.left, card.top}, {card.right, card.bottom}),
                    ccol.Get(), &cbrd)) && cbrd) {
                rt->DrawRoundedRectangle(crr, cbrd.Get(), 1.0f);
            }
        }
    } else {
        solid->SetColor(with_alpha(card_border, op));
        rt->DrawRoundedRectangle(crr, solid, 1.0f);
    }

    if (is_glass) {
        const D2D1_ROUNDED_RECT inner_crr = D2D1::RoundedRect(
            {card.left + 1.0f, card.top + 1.0f, card.right - 1.0f, card.bottom - 1.0f},
            std::max(1.0f, rad - 1.0f), std::max(1.0f, rad - 1.0f));
        D2D1_GRADIENT_STOP lip_stops[3] = {
            {0.0f, with_alpha(argb(34, 255, 255, 255), op)},
            {0.18f, with_alpha(argb(8, 255, 255, 255), op)},
            {0.35f, with_alpha(argb(0, 255, 255, 255), op)}
        };
        ComPtr<ID2D1GradientStopCollection> lcol;
        if (SUCCEEDED(rt->CreateGradientStopCollection(lip_stops, 3, &lcol)) && lcol) {
            ComPtr<ID2D1LinearGradientBrush> lbrush;
            if (SUCCEEDED(rt->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties({card.left, card.top}, {card.left, card.bottom}),
                    lcol.Get(), &lbrush)) && lbrush) {
                rt->DrawRoundedRectangle(inner_crr, lbrush.Get(), 1.0f);
            }
        }
    }

    const float l = card.left + 10.0f;
    const float r = card.right - 10.0f;
    const float t = card.top + 8.0f;

    draw_text(rt, solid, is_gpu ? L"GPU" : L"CPU", fmt_card_title_.Get(), {l, t, r, t + 13.0f},
              is_gpu ? kGpuColor : kCpuColor, op, false);

    std::wstring model;
    if (!st.snapshot) {
        model = L"Detecting\x2026";
    } else if (!is_gpu) {
        model = st.snapshot->cpu_name ? utf8_to_wide(*st.snapshot->cpu_name) : L"CPU unavailable";
    } else {
        model = st.snapshot->selected_gpu ? utf8_to_wide(st.snapshot->selected_gpu->name) : L"GPU unavailable";
    }
    draw_text(rt, solid, model, fmt_card_model_.Get(), {l, t + 14.0f, r, t + 27.0f}, kQuietColor, op, false);

    const ChartStats& stats = is_gpu ? st.gpu_stats : st.cpu_stats;
    const RingBuffer* hist = is_gpu ? st.gpu_history : st.cpu_history;
    // Do not fall back to old window stats.max after explicit Reset Session Peaks.
    const std::optional<float> peak = hist ? hist->session_peak(st.metric) : std::nullopt;

    const float stat_y = t + 31.0f;
    const float mid_x = l + (r - l) * 0.51f;
    draw_text(rt, solid, L"Peak", fmt_stat_label_.Get(), {l, stat_y, l + 24.0f, stat_y + 13.0f}, kQuietColor, op, false);
    draw_text(rt, solid, format_metric(peak, st.metric), fmt_stat_val_.Get(), {l + 24.0f, stat_y, mid_x - 1.0f, stat_y + 13.0f}, kPowerColor, op);

    const std::wstring avg_s = L"Avg " + format_metric(stats.avg, st.metric);
    draw_text(rt, solid, avg_s, fmt_stat_val_right_.Get(), {mid_x + 1.0f, stat_y, r, stat_y + 13.0f}, kPowerColor, op);

    const HistoryChart* chart = is_gpu ? st.gpu_chart : st.cpu_chart;
    if (chart && op > 0.25f) {
        chart->draw(rt, ctx_->d2d_factory(), chart_rect);
    }

    const bool gpu_sleep = is_gpu && st.snapshot && st.snapshot->gpu && st.snapshot->gpu->is_sleeping;
    if (stats.has_data) {
        const auto& label_top = stats.scale_max.has_value() ? stats.scale_max : stats.max;
        const auto& label_bot = stats.scale_min.has_value() ? stats.scale_min : stats.min;
        draw_text(rt, solid, format_metric(label_top, st.metric), fmt_scale_right_.Get(),
                  {chart_rect.left, chart_rect.top + 1.0f, chart_rect.right - 2.0f, chart_rect.top + 13.0f},
                  argb(184, 154, 164, 186), op);
        draw_text(rt, solid, format_metric(label_bot, st.metric), fmt_scale_right_.Get(),
                  {chart_rect.left, chart_rect.bottom - 13.0f, chart_rect.right - 2.0f, chart_rect.bottom - 1.0f},
                  argb(184, 154, 164, 186), op);
    } else {
        draw_text(rt, solid, gpu_sleep ? L"dGPU sleeping" : L"No readings", fmt_empty_center_.Get(),
                  chart_rect, kQuietColor, op, false);
    }

    if (chart) {
        if (auto scrub = chart->current_scrub()) {
            wchar_t tbuf[32];
            if (scrub->seconds_ago == 0) {
                wcscpy_s(tbuf, L"Now");
            } else if (scrub->seconds_ago >= 60) {
                swprintf_s(tbuf, L"-%dm%02ds", scrub->seconds_ago / 60, scrub->seconds_ago % 60);
            } else {
                swprintf_s(tbuf, L"-%ds", scrub->seconds_ago);
            }
            const std::wstring tip = std::wstring(tbuf) + L": " + format_metric(scrub->value, st.metric);
            const float tip_w = std::clamp(static_cast<float>(tip.size()) * 5.7f + 14.0f, 52.0f, chart_rect.right - chart_rect.left);
            const float tip_h = 17.0f;
            const float cw = std::max(1.0f, chart_rect.right - chart_rect.left);
            const float tx = chart_rect.left + std::clamp(scrub->relative_x * cw - tip_w * 0.5f, 0.0f, std::max(0.0f, cw - tip_w));
            const float ty = chart_rect.top - 16.0f;
            const D2D1_RECT_F tr{tx, ty, tx + tip_w, ty + tip_h};

            solid->SetColor(with_alpha(argb(238, 12, 15, 22), op));
            rt->FillRoundedRectangle(D2D1::RoundedRect(tr, 6.0f, 6.0f), solid);
            solid->SetColor(with_alpha(argb(42, 255, 255, 255), op));
            rt->DrawRoundedRectangle(D2D1::RoundedRect(tr, 6.0f, 6.0f), solid, 1.0f);
            draw_text(rt, solid, tip, fmt_tooltip_.Get(), tr, kTextColor, op);
        }
    }
}

} // namespace mmoni
