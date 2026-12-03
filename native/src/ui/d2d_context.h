#pragma once

#include <windows.h>
#include <cstdint>
#include <d2d1_1.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dwrite_1.h>
#include <dxgi1_6.h>
#include <wincodec.h>
#include <wrl/client.h>

namespace mmoni {

class D2DContext {
public:
    D2DContext() = default;
    ~D2DContext();

    D2DContext(const D2DContext&) = delete;
    D2DContext& operator=(const D2DContext&) = delete;

    // Initializes device-independent D2D, DirectWrite, and WIC factories (safe even without D3D).
    bool ensure_factories();
    bool init(HMONITOR target_monitor = nullptr);
    void reset();

    bool is_ready() const noexcept { return d2d_device_ != nullptr && dwrite_factory_ != nullptr; }
    bool factories_ready() const noexcept { return d2d_factory_ != nullptr && dwrite_factory_ != nullptr; }
    bool preferred_adapter_changed(HMONITOR target_monitor = nullptr) const noexcept;
    HRESULT device_removed_reason() const noexcept;
    uint64_t device_generation() const noexcept { return device_generation_; }

    void register_device_removed_event(HWND notify_hwnd, UINT notify_msg);
    void unregister_device_removed_event();

    ID3D11Device* d3d_device() const noexcept { return d3d_device_.Get(); }
    IDXGIDevice* dxgi_device() const noexcept { return dxgi_device_.Get(); }
    ID2D1Factory1* d2d_factory() const noexcept { return d2d_factory_.Get(); }
    ID2D1Device* d2d_device() const noexcept { return d2d_device_.Get(); }
    IDWriteFactory* dwrite_factory() const noexcept { return dwrite_factory_.Get(); }
    IWICImagingFactory* wic_factory() const noexcept { return wic_factory_.Get(); }

    Microsoft::WRL::ComPtr<IDWriteTextFormat> create_text_format(
        float size_dip,
        DWRITE_FONT_WEIGHT weight,
        DWRITE_TEXT_ALIGNMENT halign = DWRITE_TEXT_ALIGNMENT_LEADING,
        DWRITE_PARAGRAPH_ALIGNMENT valign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
        bool ellipsis = false) const;

    Microsoft::WRL::ComPtr<IDWriteTextLayout> create_tabular_layout(
        const wchar_t* text,
        IDWriteTextFormat* format,
        float max_width,
        float max_height) const;

private:
    static void CALLBACK on_device_removed(PVOID param, BOOLEAN timed_out);
    bool create_d3d_device(HMONITOR target_monitor);

    Microsoft::WRL::ComPtr<ID3D11Device> d3d_device_;
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device_;
    Microsoft::WRL::ComPtr<ID2D1Factory1> d2d_factory_;
    Microsoft::WRL::ComPtr<ID2D1Device> d2d_device_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_factory_;
    Microsoft::WRL::ComPtr<IDWriteTypography> tabular_typography_;
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic_factory_;
    LUID adapter_luid_{};
    bool using_warp_ = false;

    HANDLE device_removed_event_ = nullptr;
    HANDLE device_removed_wait_ = nullptr;
    DWORD device_removed_cookie_ = 0;
    HWND notify_hwnd_ = nullptr;
    UINT notify_msg_ = 0;
    uint64_t device_generation_ = 0;
};

} // namespace mmoni
