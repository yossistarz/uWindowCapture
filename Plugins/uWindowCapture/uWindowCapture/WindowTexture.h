#pragma once

#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <mutex>
#include <atomic>
#include <cstdint>
#include <array>
#include <algorithm>
#include <memory>
#ifdef UWC_NATIVE_TESTS
#include <functional>
#endif
#include <dxgi.h>

#include "Buffer.h"
#include "UnityTextureReference.h"


enum class CaptureMode
{
    None = -1,
    PrintWindow = 0,
    BitBlt = 1,
    WindowsGraphicsCapture = 2,
    Auto = 3,
};


class Window;
class WindowsGraphicsCapture;
struct WgcCaptureStatus;

struct WindowCaptureStatistics
{
    uint64_t requests = 0, captureAttempts = 0, busyCaptures = 0, sourceFrames = 0, uploads = 0, publications = 0;
    int64_t publishedSourceTime = 0;
    int32_t backend = -1, reserved = 0;
};


class WindowTexture
{
#ifdef UWC_NATIVE_TESTS
friend struct CursorRegressionTests;
friend struct CaptureThroughputTests;
    std::function<void()> afterWriteClaimForTest_;
#endif
public:
    explicit WindowTexture(Window* window);
    ~WindowTexture();

    void SetUnityTexturePtr(ID3D11Texture2D* ptr, UINT width = 0, UINT height = 0, bool mipSrgb = false);
    ID3D11Texture2D* GetUnityTexturePtr() const;

    void SetCaptureMode(CaptureMode mode);
    CaptureMode GetCaptureMode() const;
    CaptureMode GetRenderedCaptureMode(ID3D11Texture2D* target) const;

    void SetCursorDraw(bool draw);
    bool GetCursorDraw() const;

    UINT GetWidth() const;
    UINT GetHeight() const;
    UINT GetOffsetX() const;
    UINT GetOffsetY() const;

    bool Capture();
    bool Upload(bool* retry = nullptr);
    void KeepCaptureAlive();
    bool IsWaitingForCaptureFrame() const;
    bool Render(bool* retry = nullptr);
    WindowCaptureStatistics GetStatistics();
    WgcCaptureStatus GetWgcStatus() const;

    BYTE* GetBuffer();

    UINT GetPixel(int x, int y) const;
    bool GetPixels(BYTE* output, int x, int y, int width, int height) const;

    bool IsWindowsGraphicsCaptureAvailable() const;
    std::shared_ptr<WindowsGraphicsCapture> GetWindowsGraphicsCapture() const;

private:
    CaptureMode GetCaptureModeInternal() const;
    bool IsWindowsGraphicsCapture() const;
    bool CaptureByWin32API(CaptureMode mode);
    void CreateBitmapIfNeeded(HDC hDc, UINT width, UINT height);
    void DeleteBitmap();
    void DrawCursorByWin32API(HWND hWnd, HDC hDcMem, CaptureMode mode);
    bool CaptureByWindowsGraphicsCapture();
    struct Slot
    {
        // The CPU gate protects metadata. The keyed pair orders GPU use across
        // the upload and Unity devices. Neither is waited on by the consumer.
        std::mutex gate;
        std::atomic<uint64_t> version{0};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> writer, reader;
        Microsoft::WRL::ComPtr<IDXGIKeyedMutex> writeKey, readKey;
        CaptureMode backend = CaptureMode::None;
        int64_t sourceTime = 0;
        bool broken = false;
        bool Prepare(ID3D11Texture2D* target);
    };
    struct Mailbox
    {
        std::array<Slot, 3> slots;
        auto Ordered()
        {
            std::array<std::pair<Slot*, uint64_t>, 3> order;
            for (size_t i = 0; i < slots.size(); ++i) order[i] = { &slots[i], slots[i].version.load() };
            std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
            return order;
        }
    };
    bool UploadByWin32API(Slot& slot, CaptureMode mode);
    bool UploadByWindowsGraphicsCapture(Slot& slot);

    const Window* const window_;
    std::atomic<CaptureMode> captureMode_ = CaptureMode::Auto;
    std::atomic<CaptureMode> capturedMode_ = CaptureMode::Auto;
    std::weak_ptr<WindowsGraphicsCapture> windowsGraphicsCapture_;
    bool isPrintWindowFailed_ = false;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> unityTexture_;
    std::shared_ptr<Mailbox> mailbox_;
    UINT boundWidth_ = 0, boundHeight_ = 0;
    mutable std::mutex renderedTextureMutex_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> renderedTexture_;
    CaptureMode renderedCaptureMode_ = CaptureMode::None;
    UINT renderedWidth_ = 0, renderedHeight_ = 0;
    uint64_t renderedVersion_ = 0, mipmapGenerationCount_ = 0;
    std::atomic<uint64_t> uploadedCount_ = 0, publicationCount_ = 0;
    std::atomic<int64_t> publishedSourceTime_ = 0;
    std::atomic<int32_t> publishedBackend_ = -1;
    bool mipSrgb_ = false;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> mipView_;

    Buffer<BYTE> buffer_;
    Buffer<BYTE> bufferForGetBuffer_;
    HBITMAP bitmap_ = nullptr;
    std::atomic<UINT> bufferWidth_ = 0;
    std::atomic<UINT> bufferHeight_ = 0;
    std::atomic<UINT> offsetX_ = 0;
    std::atomic<UINT> offsetY_ = 0;
    std::atomic<UINT> textureWidth_ = 0;
    std::atomic<UINT> textureHeight_ = 0;
    std::atomic<bool> drawCursor_ = true;
    mutable std::mutex bufferMutex_;

    float dpiScaleX_ = 1.f;
    float dpiScaleY_ = 1.f;
};