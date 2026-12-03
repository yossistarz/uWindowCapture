#include <dwmapi.h>
#include <winrt/Windows.Foundation.h>
#include "WindowTexture.h"
#include "WindowsGraphicsCapture.h"
#include "Window.h"
#include "WindowManager.h"
#include "UploadManager.h"
#include "Message.h"
#include "Unity.h"
#include "Debug.h"
#include "Util.h"

using namespace Microsoft::WRL;



WindowTexture::WindowTexture(Window* window)
    : window_(window)
{
    if (const auto& wgcManager = WindowManager::GetWindowsGraphicsCaptureManager())
    {
        if (window_->IsDesktop())
        {
            windowsGraphicsCapture_ = wgcManager->Create(window_->GetMonitorHandle());
        }
        else
        {
            windowsGraphicsCapture_ = wgcManager->Create(window_->GetWindowHandle());
        }
        if (const auto wgc = windowsGraphicsCapture_.lock())
        {
            const int id = window_->GetId();
            wgc->SetFrameAvailableCallback([id]
            {
                if (!WindowManager::IsNull())
                    if (const auto& uploader = WindowManager::GetUploadManager())
                        uploader->RequestUploadWindow(id);
            });
            wgc->SetStatusChangedCallback([id]
            {
                if (!MessageManager::IsNull())
                    MessageManager::Get().Add({ MessageType::WindowCaptureStatusChanged, id, nullptr });
            });
        }
    }
}


WindowTexture::~WindowTexture()
{
    std::lock_guard<std::mutex> lock(bufferMutex_);
    DeleteBitmap();

    if (auto wgc = windowsGraphicsCapture_.lock())
    {
        if (const auto& wgcManager = WindowManager::GetWindowsGraphicsCaptureManager())
        {
            wgcManager->Destroy(wgc);
        }
    }
}


void WindowTexture::SetUnityTexturePtr(ID3D11Texture2D* ptr, UINT width, UINT height, bool mipSrgb)
{
    ComPtr<ID3D11Texture2D> retired, binding = ptr;
    std::shared_ptr<Mailbox> retiredMailbox;
    {
        std::lock_guard<std::mutex> lock(renderedTextureMutex_);
        if (!ptr || width == 0 || height == 0 || width != renderedWidth_ || height != renderedHeight_)
        {
            retired = std::move(renderedTexture_);
            renderedCaptureMode_ = CaptureMode::None;
            renderedWidth_ = renderedHeight_ = 0;
            renderedVersion_ = 0;
        }
        if (!ptr || !mailbox_ || !width || !height || width != boundWidth_ || height != boundHeight_)
        {
            retiredMailbox = std::move(mailbox_);
            if (ptr) mailbox_ = std::make_shared<Mailbox>();
        }
        boundWidth_ = width; boundHeight_ = height;
        unityTexture_.Swap(binding);
        mipSrgb_ = mipSrgb;
        mipView_.Reset();
    }
}


ID3D11Texture2D* WindowTexture::GetUnityTexturePtr() const
{
    std::lock_guard<std::mutex> lock(renderedTextureMutex_);
    return unityTexture_.Get();
}


void WindowTexture::SetCaptureMode(CaptureMode mode)
{
    captureMode_ = mode;
}


CaptureMode WindowTexture::GetCaptureMode() const
{
    return captureMode_;
}

CaptureMode WindowTexture::GetRenderedCaptureMode(ID3D11Texture2D* target) const
{
    if (!target) return CaptureMode::None;
    std::lock_guard<std::mutex> lock(renderedTextureMutex_);
    return renderedTexture_.Get() == target ? renderedCaptureMode_ : CaptureMode::None;
}


CaptureMode WindowTexture::GetCaptureModeInternal() const
{
    if (captureMode_ == CaptureMode::Auto)
    {
        if (IsWindowsGraphicsCaptureAvailable())
        {
            return CaptureMode::WindowsGraphicsCapture;
        }
        else if (window_->IsDesktop())
        {
            return CaptureMode::BitBlt;
        }
        else if (isPrintWindowFailed_)
        {
            return CaptureMode::BitBlt;
        }
        else
        {
            return CaptureMode::PrintWindow;
        }
    }

    if (captureMode_ == CaptureMode::PrintWindow)
    {
        if (window_->IsDesktop())
        {
            return CaptureMode::BitBlt;
        }
    }

    return captureMode_;
}


void WindowTexture::SetCursorDraw(bool draw)
{
    drawCursor_ = draw;
}


bool WindowTexture::GetCursorDraw() const
{
    return drawCursor_;
}


UINT WindowTexture::GetWidth() const
{
    return textureWidth_;
}


UINT WindowTexture::GetHeight() const
{
    return textureHeight_;
}


UINT WindowTexture::GetOffsetX() const
{
    return offsetX_;
}


UINT WindowTexture::GetOffsetY() const
{
    return offsetY_;
}


void WindowTexture::CreateBitmapIfNeeded(HDC hDc, UINT width, UINT height)
{
    std::lock_guard<std::mutex> lock(bufferMutex_);

    if (bufferWidth_ == width && bufferHeight_ == height) return;
    if (width == 0 || height == 0) return;

    bufferWidth_ = width;
    bufferHeight_ = height;
    buffer_.ExpandIfNeeded(width * height * 4);

    DeleteBitmap();
    bitmap_ = ::CreateCompatibleBitmap(hDc, width, height);

    SetUnityTexturePtr(nullptr);
}


void WindowTexture::DeleteBitmap()
{
    if (bitmap_ != nullptr) 
    {
        if (!::DeleteObject(bitmap_)) OutputApiError(__FUNCTION__, "DeleteObject");
        bitmap_ = nullptr;
    }
}


bool WindowTexture::IsWindowsGraphicsCapture() const
{
    return GetCaptureModeInternal() == CaptureMode::WindowsGraphicsCapture;
}


std::shared_ptr<WindowsGraphicsCapture> WindowTexture::GetWindowsGraphicsCapture() const
{
    return windowsGraphicsCapture_.lock();
}


bool WindowTexture::Capture()
{
    KeepCaptureAlive();
    const auto mode = GetCaptureModeInternal();
    const bool captured = mode == CaptureMode::WindowsGraphicsCapture ?
        CaptureByWindowsGraphicsCapture() : CaptureByWin32API(mode);
    if (captured) capturedMode_ = mode;
    return captured;
}

void WindowTexture::KeepCaptureAlive()
{
    const auto requested = captureMode_.load();
    if (requested == CaptureMode::Auto || requested == CaptureMode::WindowsGraphicsCapture)
        if (const auto wgc = windowsGraphicsCapture_.lock()) wgc->RequestStart();
}

bool WindowTexture::IsWaitingForCaptureFrame() const
{
    if (GetCaptureModeInternal() != CaptureMode::WindowsGraphicsCapture) return false;
    const auto wgc = windowsGraphicsCapture_.lock();
    return wgc && wgc->IsWaitingForFrame();
}
    

bool WindowTexture::CaptureByWin32API(CaptureMode mode)
{
    auto hWnd = window_->GetWindowHandle();

    auto hDc = ::GetDC(hWnd);
    ScopedReleaser hDcReleaser([&] { ::ReleaseDC(hWnd, hDc); });

    BITMAP bmpHeader;
    ZeroMemory(&bmpHeader, sizeof(BITMAP));
    auto hBitmap = ::GetCurrentObject(hDc, OBJ_BITMAP);
    GetObject(hBitmap, sizeof(BITMAP), &bmpHeader);
    auto dcWidth = bmpHeader.bmWidth;
    auto dcHeight = bmpHeader.bmHeight;

    // If failed, use window size (for example, UWP uses this)
    if (dcWidth == 0 || dcHeight == 0 || window_->IsDesktop())
    {
        dcWidth = window_->GetWidth();
        dcHeight = window_->GetHeight();
    }

    if (dcWidth == 0 || dcHeight == 0)
    {
        return false;
    }

    // DPI scale
    dpiScaleX_ = std::fmax(static_cast<float>(window_->GetWidth()) / dcWidth, 0.01f);
    dpiScaleY_ = std::fmax(static_cast<float>(window_->GetHeight()) / dcHeight, 0.01f);

    if (mode == CaptureMode::BitBlt && !window_->IsDesktop())
    {
        // Remove frame areas
        const auto frameWidth = window_->GetWidth() - window_->GetClientWidth();
        const auto frameHeight = window_->GetHeight() - window_->GetClientHeight();
        dcWidth -= static_cast<LONG>(ceil(frameWidth / dpiScaleX_));
        dcHeight -= static_cast<LONG>(ceil(frameHeight / dpiScaleY_));
    }

    CreateBitmapIfNeeded(hDc, dcWidth, dcHeight);

    {
        UWC_SCOPE_TIMER(DwmGetWindowAttribute)

        const UINT preTextureWidth = textureWidth_;
        const UINT preTextureHeight = textureHeight_;

        // Remove dropshadow area
        if (mode == CaptureMode::PrintWindow)
        {
            RECT windowRect;
            ::GetWindowRect(hWnd, &windowRect);

            RECT dwmRect;
            ::DwmGetWindowAttribute(hWnd, DWMWA_EXTENDED_FRAME_BOUNDS, &dwmRect, sizeof(RECT));

            offsetX_ = max(dwmRect.left - windowRect.left, 0);
            offsetY_ = max(dwmRect.top - windowRect.top, 0);
            textureWidth_ = static_cast<UINT>((dwmRect.right - dwmRect.left) / dpiScaleX_);
            textureHeight_ = static_cast<UINT>((dwmRect.bottom - dwmRect.top) / dpiScaleY_);

            if (::IsZoomed(hWnd))
            {
                auto hMonitor = ::MonitorFromWindow(hWnd, MONITOR_DEFAULTTONEAREST);
                MONITORINFO monitor = { sizeof(MONITORINFO) };
                ::GetMonitorInfo(hMonitor, &monitor);
                const auto ml = monitor.rcMonitor.left;
                const auto mr = monitor.rcMonitor.right;
                const auto mt = monitor.rcMonitor.top;
                const auto mb = monitor.rcMonitor.bottom;
                const auto wl = dwmRect.left;
                const auto wr = dwmRect.right;
                const auto wt = dwmRect.top;
                const auto wb = dwmRect.bottom;
                if (wl < ml || wt < mt || wr > mr || wb > mb)
                {
                    // Remove taskbar area and get pixels out of the monitor range
                    const auto calcSize = [&](LONG size) -> LONG
                    {
                        constexpr LONG taskBarSizeThresh = 30;
                        if (size > taskBarSizeThresh) return 0;
                        return max(size, 0);
                    };
                    const auto offsetExLeft = max(calcSize(ml - wl), 0);
                    const auto offsetExRight = max(calcSize(wr - mr), 0);
                    const auto offsetExTop = max(calcSize(mt - wt), 0);
                    const auto offsetExBottom = max(calcSize(wb - mb), 0);
                    const auto offsetExX = max(offsetExLeft, offsetExRight);
                    const auto offsetExY = max(offsetExTop, offsetExBottom);
                    textureWidth_ -= offsetExX * 2;
                    textureHeight_ -= offsetExY * 2;
                    offsetX_ += offsetExX;
                    offsetY_ += offsetExY;
                }
            }
        }
        else // BitBlt
        {
            offsetX_ = 0;
            offsetY_ = 0;
            textureWidth_ = bufferWidth_.load();
            textureHeight_ = bufferHeight_.load();
        }

        if (textureWidth_ != preTextureWidth || textureHeight_ != preTextureHeight)
        {
            MessageManager::Get().Add({ MessageType::WindowSizeChanged, window_->GetId(), window_->GetWindowHandle() });
        }
    }

    auto hDcMem = ::CreateCompatibleDC(hDc);
    ScopedReleaser hDcMemRelaser([&] { ::DeleteDC(hDcMem); });

    HGDIOBJ preObject = ::SelectObject(hDcMem, bitmap_);
    ScopedReleaser selectObject([&] { ::SelectObject(hDcMem, preObject); });

    int offsetLeft = 0, offsetRight = 0, offsetTop = 0, offsetBottom = 0;

    switch (mode)
    {
        case CaptureMode::PrintWindow:
        {
            UWC_SCOPE_TIMER(PrintWindow)
            if (!::PrintWindow(hWnd, hDcMem, PW_RENDERFULLCONTENT)) 
            {
                OutputApiError(__FUNCTION__, "PrintWindow");
                isPrintWindowFailed_ = true;
                return false;
            }
            break;
        }
        case CaptureMode::BitBlt:
        {
            UWC_SCOPE_TIMER(BitBlt)
            const bool isDesktop = window_->IsDesktop();
            const auto x = isDesktop ? window_->GetX() : 0;
            const auto y = isDesktop ? window_->GetY() : 0;
            if (!::BitBlt(hDcMem, 0, 0, bufferWidth_, bufferHeight_, hDc, x, y, SRCCOPY | CAPTUREBLT))
            {
                OutputApiError(__FUNCTION__, "BitBlt");
                return false;
            }
            break;
        }
        default:
        {
            return false;
        }
    }

    // Draw cursor
    if (drawCursor_)
    {
        DrawCursorByWin32API(hWnd, hDcMem, mode);
    }

    BITMAPINFOHEADER bmi {};
    bmi.biWidth       = static_cast<LONG>(bufferWidth_);
    bmi.biHeight      = -static_cast<LONG>(bufferHeight_);
    bmi.biPlanes      = 1;
    bmi.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.biBitCount    = 32;
    bmi.biCompression = BI_RGB;
    bmi.biSizeImage   = 0;

    {
        std::lock_guard<std::mutex> lock(bufferMutex_);

        if (!::GetDIBits(hDcMem, bitmap_, 0, bufferHeight_, buffer_.Get(), reinterpret_cast<BITMAPINFO*>(&bmi), DIB_RGB_COLORS))
        {
            OutputApiError(__FUNCTION__, "GetDIBits");
            return false;
        }
    }

    return true;
}


void WindowTexture::DrawCursorByWin32API(HWND hWnd, HDC hDcMem, CaptureMode mode)
{
    const auto cursorWindow = WindowManager::Get().GetCursorWindow();
    const bool isCursorWindow = cursorWindow && cursorWindow->GetWindowHandle() == window_->GetWindowHandle();
    if (!isCursorWindow && !window_->IsDesktop()) return;

    CURSORINFO cursorInfo { 0 };
    cursorInfo.cbSize = sizeof(CURSORINFO);
    if (!::GetCursorInfo(&cursorInfo))
    {
        OutputApiError(__FUNCTION__, "GetCursorInfo");
        return;
    }
    POINT pos = cursorInfo.ptScreenPos;

    if (cursorInfo.flags != CURSOR_SHOWING) return;

    int localX = pos.x;
    int localY = pos.y;

    switch (mode)
    {
        case CaptureMode::PrintWindow:
        {
            localX = static_cast<int>((pos.x - window_->GetX()) / dpiScaleX_);
            localY = static_cast<int>((pos.y - window_->GetY()) / dpiScaleY_);
            break;
        }
        case CaptureMode::BitBlt:
        {
            if (window_->IsDesktop())
            {
                localX -= window_->GetX();
                localY -= window_->GetY();
            }
            else
            {
                if (::ScreenToClient(hWnd, &pos))
                {
                    localX = static_cast<int>(pos.x / dpiScaleX_);
                    localY = static_cast<int>(pos.y / dpiScaleY_);
                }
            }
            break;
        }
        default:
        {
            break;
        }
    }

    ::DrawIcon(hDcMem, localX, localY, cursorInfo.hCursor);
}


bool WindowTexture::CaptureByWindowsGraphicsCapture()
{
    auto wgc = windowsGraphicsCapture_.lock();

    if (!wgc) return false;

    if (!wgc->IsStarted())
    {
        wgc->RequestStart();
    }

    wgc->EnableCursorCapture(GetCursorDraw());

    if (window_->IsDesktop() && bufferWidth_ > 0)
    {
        std::lock_guard<std::mutex> lock(bufferMutex_);
        DeleteBitmap();
        buffer_.Reset();
        bufferForGetBuffer_.Reset();
        bufferWidth_ = bufferHeight_ = 0;
    }

    textureWidth_ = wgc->GetWidth();
    textureHeight_ = wgc->GetHeight();
    if (window_->IsDesktop())
    {
        offsetX_ = 0;
        offsetY_ = 0;
    }
    else
    {
        RECT visible{};
        const auto result = ::DwmGetWindowAttribute(window_->GetWindowHandle(),
            DWMWA_EXTENDED_FRAME_BOUNDS, &visible, sizeof(visible));
        if (FAILED(result))
        {
            Debug::Error(__FUNCTION__, " => DwmGetWindowAttribute failed: ", result);
            return false;
        }
        // WGC excludes invisible resize borders. Keep origin and texture size in the same space.
        offsetX_ = static_cast<UINT>(visible.left) - window_->GetX();
        offsetY_ = static_cast<UINT>(visible.top) - window_->GetY();
    }

    return true;
}


bool WindowTexture::Upload(bool* retry)
{
    if (retry) *retry = false;
    ComPtr<ID3D11Texture2D> unityTexture;
    std::shared_ptr<Mailbox> box;
    {
        std::lock_guard<std::mutex> binding(renderedTextureMutex_);
        unityTexture = unityTexture_;
        box = mailbox_;
    }
    if (!unityTexture)
    {
        MessageManager::Get().Add({ MessageType::TextureNullError, window_->GetId(), nullptr });
        return false;
    }

    if (GetWidth() == 0 || GetHeight() == 0)
    {
        return false;
    }

    {
        D3D11_TEXTURE2D_DESC desc;
        unityTexture->GetDesc(&desc);
        if (desc.Width != GetWidth() || desc.Height != GetHeight())
        {
            MessageManager::Get().Add({ MessageType::TextureSizeError, window_->GetId(), nullptr });
            return false;
        }
    }

    const auto mode = capturedMode_ == CaptureMode::Auto ? GetCaptureModeInternal() : capturedMode_.load();
    // One writer. Preserve the newest offered slot while preparing the next frame.
    // Claim a slot BEFORE draining WGC so a busy pool cannot lose a static final image.
    auto order = box->Ordered();
    const auto newest = order.front().second;
    for (auto it = order.rbegin(); it != order.rend(); ++it)
    {
        auto& slot = *it->first;
        if (newest && it->second == newest) continue;
        std::unique_lock<std::mutex> lease(slot.gate, std::try_to_lock);
        if (!lease) continue;
        if (!slot.Prepare(unityTexture.Get())) return false;
        const HRESULT hr = slot.writeKey->AcquireSync(0, 0);
        if (hr == WAIT_TIMEOUT) continue;
        if (hr != S_OK)
        {
            slot.broken = true; slot.version = 0;
            Debug::Error(__FUNCTION__, " => Cannot acquire shared upload slot: ", hr);
            return false;
        }
        bool copied = false;
        try
        {
#ifdef UWC_NATIVE_TESTS
            if (afterWriteClaimForTest_) afterWriteClaimForTest_();
#endif
            copied = mode == CaptureMode::WindowsGraphicsCapture ?
                UploadByWindowsGraphicsCapture(slot) : UploadByWin32API(slot, mode);
        }
        catch (const winrt::hresult_error& error)
        {
            // A WGC frame/pool may disappear during acquisition or resize.
            slot.version = 0;
            Debug::Error(__FUNCTION__, " => Capture frame unavailable: ", static_cast<HRESULT>(error.code()));
        }
        catch (...)
        {
            slot.version = 0;
            if (slot.writeKey->ReleaseSync(0) != S_OK) slot.broken = true;
            throw;
        }
        if (slot.writeKey->ReleaseSync(0) != S_OK)
        {
            slot.broken = true; slot.version = 0;
            Debug::Error(__FUNCTION__, " => Cannot release shared upload slot.");
            return false;
        }
        if (copied) slot.version.store(++uploadedCount_, std::memory_order_release);
        return copied;
    }
    if (retry) *retry = true;
    return false;
}

bool WindowTexture::Slot::Prepare(ID3D11Texture2D* target)
{
    if (writer && !broken) return true;
    const auto& uploader = WindowManager::GetUploadManager();
    if (!uploader) return false;
    auto w = uploader->CreateCompatibleSharedTexture(target, true);
    ComPtr<ID3D11Texture2D> r;
    ComPtr<IDXGIResource> resource;
    ComPtr<IDXGIKeyedMutex> wk, rk;
    HANDLE handle = nullptr;
    if (!w || FAILED(w.As(&resource)) || FAILED(resource->GetSharedHandle(&handle)) ||
        FAILED(GetUnityDevice()->OpenSharedResource(handle, IID_PPV_ARGS(&r))) ||
        FAILED(w.As(&wk)) || FAILED(r.As(&rk)))
    {
        Debug::Error(__FUNCTION__, " => Cannot create/open keyed shared capture slot.");
        return false;
    }
    writer = std::move(w); reader = std::move(r);
    writeKey = std::move(wk); readKey = std::move(rk);
    broken = false;
    return true;
}

bool WindowTexture::UploadByWin32API(Slot& slot, CaptureMode mode)
{
    UWC_SCOPE_TIMER(UploadByWin32API)

    std::lock_guard<std::mutex> lock(bufferMutex_);
    if (offsetX_ + textureWidth_ > bufferWidth_ || offsetY_ + textureHeight_ > bufferHeight_ || buffer_.Empty())
    {
        Debug::Error(__FUNCTION__, " => Invalid capture buffer bounds.");
        return false;
    }

    const auto& uploader = WindowManager::GetUploadManager();
    if (!uploader) return false;

    const UINT rawPitch = bufferWidth_ * 4;
    const int startIndex = offsetX_ * 4 + offsetY_ * rawPitch;
    const auto* start = buffer_.Get(startIndex);

    {
        ComPtr<ID3D11DeviceContext> context;
        uploader->GetDevice()->GetImmediateContext(&context);
        context->UpdateSubresource(slot.writer.Get(), 0, nullptr, start, rawPitch, 0);
        context->Flush();
        slot.backend = mode;
        slot.sourceTime = 0;
    }

    return true;
}


bool WindowTexture::UploadByWindowsGraphicsCapture(Slot& slot)
{
    UWC_SCOPE_TIMER(UploadByWindowsGraphicsCapture)

    auto wgc = windowsGraphicsCapture_.lock();
    if (!wgc) return false;

    auto result = wgc->TryGetLatestResult();
    if (!result.pTexture) return false;
    ScopedReleaser resultReleaser([&] { result.Close(); });

    const auto& uploader = WindowManager::GetUploadManager();
    if (!uploader) return false;

    try
    {
        D3D11_TEXTURE2D_DESC src{}, dst{};
        result.pTexture->GetDesc(&src); slot.writer->GetDesc(&dst);
        if (src.Width != dst.Width || src.Height != dst.Height)
        {
            result.Close();
            if (result.hasSizeChanged) wgc->ChangePoolSize(result.width, result.height);
            return false;
        }
        ComPtr<ID3D11DeviceContext> context;
        uploader->GetDevice()->GetImmediateContext(&context);
        context->CopyResource(slot.writer.Get(), result.pTexture);
        context->Flush();
        slot.backend = CaptureMode::WindowsGraphicsCapture;
        slot.sourceTime = result.sourceTime;
    }
    catch (...)
    {
        Debug::Error(__FUNCTION__, " => CopyResource() threw an exception.");
        return false;
    }

    if (result.hasSizeChanged)
    {
        result.Close();
        const auto w = result.width;
        const auto h = result.height;
        wgc->ChangePoolSize(w, h);
    }

    return true;
}


bool WindowTexture::Render(bool* retry)
{
    if (retry) *retry = false;
    auto defer = [&] { if (retry) *retry = true; };
    ComPtr<ID3D11Texture2D> unityTexture;
    std::shared_ptr<Mailbox> box;
    {
        std::unique_lock<std::mutex> binding(renderedTextureMutex_, std::try_to_lock);
        if (!binding) { defer(); return false; }
        unityTexture = unityTexture_; box = mailbox_;
    }
    if (!unityTexture) return false;
    ComPtr<ID3D11Texture2D> retired;

    UWC_SCOPE_TIMER(Render)

    D3D11_TEXTURE2D_DESC targetDesc;
    unityTexture->GetDesc(&targetDesc);
    for (const auto& entry : box->Ordered())
    {
        if (!entry.second) break;
        auto& slot = *entry.first;
        std::unique_lock<std::mutex> lease(slot.gate, std::try_to_lock);
        if (!lease || slot.version.load() != entry.second) { defer(); continue; }
        std::unique_lock<std::mutex> ready(renderedTextureMutex_, std::try_to_lock);
        if (!ready) { defer(); return false; }
        if (unityTexture_ != unityTexture || box != mailbox_) { defer(); return false; }
        const bool mipmapped = targetDesc.MipLevels > 1;
        if (renderedTexture_ == unityTexture && renderedVersion_ >= entry.second) break;
        D3D11_TEXTURE2D_DESC src;
        slot.reader->GetDesc(&src);
        if (src.Width != targetDesc.Width || src.Height != targetDesc.Height) continue;
        ComPtr<ID3D11DeviceContext> context;
        GetUnityDevice()->GetImmediateContext(&context);
        if (mipmapped)
        {
            const UINT required = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if ((targetDesc.BindFlags & required) != required ||
                (targetDesc.MiscFlags & D3D11_RESOURCE_MISC_GENERATE_MIPS) == 0 ||
                targetDesc.SampleDesc.Count != 1 || targetDesc.ArraySize != 1)
            {
                Debug::Error(__FUNCTION__, " => Mip target does not support GPU generation.");
                return false;
            }
            if (!mipView_)
            {
                D3D11_SHADER_RESOURCE_VIEW_DESC view{};
                view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                view.Texture2D.MipLevels = targetDesc.MipLevels;
                if (targetDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || targetDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
                    targetDesc.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS)
                    view.Format = mipSrgb_ ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
                else if (targetDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM || targetDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                    targetDesc.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS)
                    view.Format = mipSrgb_ ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
                else
                {
                    Debug::Error(__FUNCTION__, " => Unsupported mip capture format.");
                    return false;
                }
                if (FAILED(GetUnityDevice()->CreateShaderResourceView(unityTexture.Get(), &view, &mipView_)))
                {
                    Debug::Error(__FUNCTION__, " => Mip shader-resource view could not be created.");
                    return false;
                }
            }
        }
        // ReleaseSync orders cross-device GPU use. AcquireSync(0,0) never
        // waits for a busy texture; WAIT_TIMEOUT is *not* an HRESULT failure.
        const HRESULT hr = slot.readKey->AcquireSync(0, 0);
        if (hr == WAIT_TIMEOUT) { defer(); continue; }
        if (hr != S_OK)
        {
            slot.broken = true; slot.version = 0;
            Debug::Error(__FUNCTION__, " => Cannot acquire shared render slot: ", hr);
            continue;
        }
        if (mipmapped)
            context->CopySubresourceRegion(unityTexture.Get(), 0, 0, 0, 0, slot.reader.Get(), 0, nullptr);
        else context->CopyResource(unityTexture.Get(), slot.reader.Get());
        if (slot.readKey->ReleaseSync(0) != S_OK)
        {
            slot.broken = true; slot.version = 0;
            Debug::Error(__FUNCTION__, " => Cannot release shared render slot.");
            return false;
        }
        if (mipmapped)
        {
            context->GenerateMips(mipView_.Get());
            ++mipmapGenerationCount_;
        }
        retired = std::move(renderedTexture_);
        renderedTexture_ = unityTexture;
        renderedCaptureMode_ = slot.backend;
        renderedWidth_ = targetDesc.Width; renderedHeight_ = targetDesc.Height;
        renderedVersion_ = entry.second;
        publishedSourceTime_ = slot.sourceTime;
        publishedBackend_ = static_cast<int32_t>(renderedCaptureMode_);
        ++publicationCount_;
        ready.unlock(); lease.unlock();
        MessageManager::Get().Add({ MessageType::WindowCaptured, window_->GetId(), window_->GetWindowHandle() });
        return true;
    }
    return false;
}


WindowCaptureStatistics WindowTexture::GetStatistics()
{
    WindowCaptureStatistics result{};
    if (auto capture = windowsGraphicsCapture_.lock()) result.sourceFrames = capture->GetArrivedFrameCount();
    result.uploads = uploadedCount_;
    result.publications = publicationCount_;
    result.publishedSourceTime = publishedSourceTime_;
    result.backend = publishedBackend_;
    return result;
}

WgcCaptureStatus WindowTexture::GetWgcStatus() const
{
    const auto capture = windowsGraphicsCapture_.lock();
    return capture ? capture->GetStatus() : WgcCaptureStatus{};
}

BYTE* WindowTexture::GetBuffer()
{
    std::lock_guard<std::mutex> lock(bufferMutex_);
    if (buffer_.Empty()) return nullptr;

    bufferForGetBuffer_.ExpandIfNeeded(buffer_.Size());
    memcpy(bufferForGetBuffer_.Get(), buffer_.Get(), buffer_.Size());

    return bufferForGetBuffer_.Get();
}


UINT WindowTexture::GetPixel(int x, int y) const
{
    BYTE output[4];
    if (GetPixels(output, x, y, 1, 1))
    {
        return *reinterpret_cast<UINT*>(output);
    }
    return 0;
}


bool WindowTexture::GetPixels(BYTE* output, int x, int y, int width, int height) const
{
    std::lock_guard<std::mutex> lock(bufferMutex_);
    if (!buffer_)
    {
        Debug::Error("WindowTexture::GetPixels() => buffer has not been set yet.");
        return false;
    }

    int bufferWidth = bufferWidth_.load();
    int bufferHeight = bufferHeight_.load();
    if (x < 0 || x + width >= bufferWidth || y < 0 || y + height >= bufferHeight)
    {
        Debug::Error("The given range is out of the buffer area: x=", x, ", y=", y, ", width=", width, ", height=", height);
        Debug::Error("The buffer width=", bufferWidth_, ", height=", bufferHeight_);
        return false;
    }

    constexpr int rgba = 4;
    for (int j = 0; j < height; ++j)
    {
        for (int i = 0; i < width; ++i)
        {
            for (int c = 0; c < rgba; ++c)
            {
                const int indexOut = i + j * width;
                const int indexIn = (x + i) + (y + (height - 1 - j)) * bufferWidth_;
                output[indexOut * rgba + 0] = buffer_[indexIn * rgba + 2];
                output[indexOut * rgba + 1] = buffer_[indexIn * rgba + 1];
                output[indexOut * rgba + 2] = buffer_[indexIn * rgba + 0];
                output[indexOut * rgba + 3] = buffer_[indexIn * rgba + 3];
            }
        }
    }

    return true;
}


bool WindowTexture::IsWindowsGraphicsCaptureAvailable() const
{
    auto wgc = windowsGraphicsCapture_.lock();
    return wgc && wgc->IsAvailable();
}
