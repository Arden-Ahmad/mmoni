#include "ui/d2d_context.h"

#include <vector>

using Microsoft::WRL::ComPtr;

namespace mmoni {

namespace {

bool is_integrated_adapter(const DXGI_ADAPTER_DESC1& desc) noexcept {
    if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) return false;
    if (desc.VendorId == 0x10DE) return false;
    if (desc.VendorId == 0x8086) return desc.DedicatedVideoMemory < (2048ULL * 1024ULL * 1024ULL);
    if (desc.VendorId == 0x1002) return desc.DedicatedVideoMemory < (1024ULL * 1024ULL * 1024ULL);
    return false;
}

void inspect_adapter_outputs(IDXGIAdapter1* adapter, HMONITOR target_monitor, bool& has_output, bool& matches_target) noexcept {
    has_output = false;
    matches_target = false;
    if (!adapter) return;
    for (UINT out_idx = 0;; ++out_idx) {
        ComPtr<IDXGIOutput> output;
        if (adapter->EnumOutputs(out_idx, &output) == DXGI_ERROR_NOT_FOUND || !output) {
            break;
        }
        has_output = true;
        if (target_monitor) {
            DXGI_OUTPUT_DESC desc{};
            if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == target_monitor) {
                matches_target = true;
                break;
            }
        } else {
            break;
        }
    }
}

bool same_luid(const LUID& a, const LUID& b) noexcept {
    return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
}

struct AdapterCandidate {
    ComPtr<IDXGIAdapter1> adapter;
    LUID luid{};
    bool integrated = false;
    bool has_output = false;
    bool matches_target = false;
};

// Enumerates hardware adapters prioritizing the exact GPU driving the overlay's monitor first
// (avoiding cross-adapter copy stalls on MUX / hybrid multi-monitor setups), then iGPU+output
// (Optimus zero-dGPU-wake), dGPU+output, headless iGPU, and headless dGPU.
std::vector<AdapterCandidate> enumerate_preferred_adapters(HMONITOR target_monitor) {
    std::vector<AdapterCandidate> raw;
    ComPtr<IDXGIFactory6> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory) {
        return raw;
    }

    for (UINT idx = 0;; ++idx) {
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapterByGpuPreference(idx, DXGI_GPU_PREFERENCE_MINIMUM_POWER, IID_PPV_ARGS(&adapter)))) {
            break;
        }
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
            continue;
        }
        AdapterCandidate cand{};
        cand.adapter = std::move(adapter);
        cand.luid = desc.AdapterLuid;
        cand.integrated = is_integrated_adapter(desc);
        inspect_adapter_outputs(cand.adapter.Get(), target_monitor, cand.has_output, cand.matches_target);
        raw.push_back(std::move(cand));
    }

    std::vector<AdapterCandidate> ordered;
    ordered.reserve(raw.size());
    std::vector<bool> taken(raw.size(), false);

    auto append_if = [&](auto pred) {
        for (size_t i = 0; i < raw.size(); ++i) {
            if (!taken[i] && pred(raw[i])) {
                taken[i] = true;
                ordered.push_back(raw[i]);
            }
        }
    };

    if (target_monitor) {
        append_if([](const AdapterCandidate& c) { return c.matches_target && c.integrated; });
        append_if([](const AdapterCandidate& c) { return c.matches_target && !c.integrated; });
    }
    append_if([](const AdapterCandidate& c) { return c.integrated && c.has_output; });
    append_if([](const AdapterCandidate& c) { return !c.integrated && c.has_output; });
    append_if([](const AdapterCandidate& c) { return c.integrated && !c.has_output; });
    append_if([](const AdapterCandidate& c) { return !c.integrated && !c.has_output; });
    return ordered;
}

} // namespace

D2DContext::~D2DContext() {
    reset();
}

bool D2DContext::ensure_factories() {
    if (!d2d_factory_) {
        D2D1_FACTORY_OPTIONS opts{};
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &opts, &d2d_factory_))) {
            return false;
        }
    }

    if (!dwrite_factory_) {
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(dwrite_factory_.GetAddressOf())))) {
            return false;
        }
        if (SUCCEEDED(dwrite_factory_->CreateTypography(&tabular_typography_)) && tabular_typography_) {
            DWRITE_FONT_FEATURE feat{};
            feat.nameTag = DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES;
            feat.parameter = 1;
            tabular_typography_->AddFontFeature(feat);
        }
    }

    if (!wic_factory_) {
        CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic_factory_));
        if (!wic_factory_) {
            CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic_factory_));
        }
    }

    return d2d_factory_ != nullptr && dwrite_factory_ != nullptr;
}

bool D2DContext::create_d3d_device(HMONITOR target_monitor) {
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_SINGLETHREADED;
    const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0
    };

    auto try_create_on_adapter = [&](IDXGIAdapter1* adapter) -> bool {
        HRESULT hr = D3D11CreateDevice(
            adapter,
            D3D_DRIVER_TYPE_UNKNOWN,
            nullptr,
            flags,
            levels,
            static_cast<UINT>(_countof(levels)),
            D3D11_SDK_VERSION,
            &d3d_device_,
            nullptr,
            nullptr);
        return SUCCEEDED(hr) && d3d_device_ != nullptr;
    };

    const auto candidates = enumerate_preferred_adapters(target_monitor);
    for (const auto& cand : candidates) {
        if (try_create_on_adapter(cand.adapter.Get())) {
            adapter_luid_ = cand.luid;
            using_warp_ = false;
            return true;
        }
    }

    // Fallback to WARP software rasterizer (never wakes a sleeping dGPU).
    HRESULT hr = D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_WARP,
        nullptr,
        flags,
        levels,
        static_cast<UINT>(_countof(levels)),
        D3D11_SDK_VERSION,
        &d3d_device_,
        nullptr,
        nullptr);
    if (SUCCEEDED(hr) && d3d_device_ != nullptr) {
        adapter_luid_ = {};
        using_warp_ = true;
        return true;
    }
    return false;
}

bool D2DContext::preferred_adapter_changed(HMONITOR target_monitor) const noexcept {
    if (!d3d_device_) return false;
    const auto candidates = enumerate_preferred_adapters(target_monitor);
    if (candidates.empty()) {
        return !using_warp_;
    }
    return using_warp_ || !same_luid(adapter_luid_, candidates.front().luid);
}

HRESULT D2DContext::device_removed_reason() const noexcept {
    if (!d3d_device_) return S_OK;
    return d3d_device_->GetDeviceRemovedReason();
}

void CALLBACK D2DContext::on_device_removed(PVOID param, BOOLEAN timed_out) {
    if (timed_out) return;
    auto* self = static_cast<D2DContext*>(param);
    if (self && self->notify_hwnd_ && self->notify_msg_ != 0) {
        PostMessageW(self->notify_hwnd_, self->notify_msg_, static_cast<WPARAM>(self->device_generation_), 0);
    }
}

void D2DContext::register_device_removed_event(HWND notify_hwnd, UINT notify_msg) {
    unregister_device_removed_event();
    if (!d3d_device_ || !notify_hwnd || notify_msg == 0) return;

    ComPtr<ID3D11Device4> dev4;
    if (FAILED(d3d_device_.As(&dev4)) || !dev4) return;

    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ev) return;

    DWORD cookie = 0;
    if (FAILED(dev4->RegisterDeviceRemovedEvent(ev, &cookie))) {
        CloseHandle(ev);
        return;
    }

    notify_hwnd_ = notify_hwnd;
    notify_msg_ = notify_msg;
    device_removed_event_ = ev;
    device_removed_cookie_ = cookie;

    if (!RegisterWaitForSingleObject(
            &device_removed_wait_,
            device_removed_event_,
            &D2DContext::on_device_removed,
            this,
            INFINITE,
            WT_EXECUTEDEFAULT | WT_EXECUTEONLYONCE)) {
        dev4->UnregisterDeviceRemoved(cookie);
        CloseHandle(device_removed_event_);
        device_removed_event_ = nullptr;
        device_removed_cookie_ = 0;
        notify_hwnd_ = nullptr;
        notify_msg_ = 0;
    }
}

void D2DContext::unregister_device_removed_event() {
    if (device_removed_wait_) {
        UnregisterWaitEx(device_removed_wait_, INVALID_HANDLE_VALUE);
        device_removed_wait_ = nullptr;
    }
    if (device_removed_cookie_ != 0 && d3d_device_) {
        ComPtr<ID3D11Device4> dev4;
        if (SUCCEEDED(d3d_device_.As(&dev4)) && dev4) {
            dev4->UnregisterDeviceRemoved(device_removed_cookie_);
        }
        device_removed_cookie_ = 0;
    }
    if (device_removed_event_) {
        CloseHandle(device_removed_event_);
        device_removed_event_ = nullptr;
    }
    notify_hwnd_ = nullptr;
    notify_msg_ = 0;
}

bool D2DContext::init(HMONITOR target_monitor) {
    reset();

    if (!ensure_factories()) {
        return false;
    }

    if (!create_d3d_device(target_monitor)) {
        return false;
    }

    if (FAILED(d3d_device_.As(&dxgi_device_)) || !dxgi_device_) {
        reset();
        return false;
    }

    if (FAILED(d2d_factory_->CreateDevice(dxgi_device_.Get(), &d2d_device_)) || !d2d_device_) {
        reset();
        return false;
    }

    ++device_generation_;
    return true;
}

void D2DContext::reset() {
    unregister_device_removed_event();
    d2d_device_.Reset();
    dxgi_device_.Reset();
    d3d_device_.Reset();
    adapter_luid_ = {};
    using_warp_ = false;
}

ComPtr<IDWriteTextFormat> D2DContext::create_text_format(
    float size_dip,
    DWRITE_FONT_WEIGHT weight,
    DWRITE_TEXT_ALIGNMENT halign,
    DWRITE_PARAGRAPH_ALIGNMENT valign,
    bool ellipsis) const {

    if (!dwrite_factory_) return nullptr;

    ComPtr<IDWriteTextFormat> fmt;
    HRESULT hr = dwrite_factory_->CreateTextFormat(
        L"Segoe UI Variable Text",
        nullptr,
        weight,
        DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL,
        size_dip,
        L"",
        &fmt);
    if (FAILED(hr) || !fmt) {
        dwrite_factory_->CreateTextFormat(
            L"Segoe UI",
            nullptr,
            weight,
            DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL,
            size_dip,
            L"",
            &fmt);
    }
    if (!fmt) return nullptr;

    fmt->SetTextAlignment(halign);
    fmt->SetParagraphAlignment(valign);
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    if (ellipsis) {
        ComPtr<IDWriteInlineObject> sign;
        if (SUCCEEDED(dwrite_factory_->CreateEllipsisTrimmingSign(fmt.Get(), &sign)) && sign) {
            DWRITE_TRIMMING trimming{};
            trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
            fmt->SetTrimming(&trimming, sign.Get());
        }
    }

    return fmt;
}

ComPtr<IDWriteTextLayout> D2DContext::create_tabular_layout(
    const wchar_t* text,
    IDWriteTextFormat* format,
    float max_width,
    float max_height) const {

    if (!dwrite_factory_ || !format || !text) return nullptr;
    const UINT32 len = static_cast<UINT32>(wcslen(text));
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_factory_->CreateTextLayout(text, len, format, max_width, max_height, &layout)) || !layout) {
        return nullptr;
    }
    if (tabular_typography_ && len > 0) {
        DWRITE_TEXT_RANGE range{0, len};
        layout->SetTypography(tabular_typography_.Get(), range);
    }
    return layout;
}

} // namespace mmoni
