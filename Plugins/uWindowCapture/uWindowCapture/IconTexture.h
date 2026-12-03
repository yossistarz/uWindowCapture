#pragma once

#include <Windows.h>
#include <d3d11.h>
#include <gdiplus.h>
#include <wrl/client.h>
#include <string>
#include <mutex>
#include <atomic>

#include "Buffer.h"
#include "UnityTextureReference.h"


class Window;


class IconTexture
{
#ifdef UWC_NATIVE_TESTS
friend struct CursorRegressionTests;
#endif
public:
    explicit IconTexture(Window* window);
    ~IconTexture();
    void InitIcon();

    bool IsValid() const { return hIcon_; }
    UINT GetWidth() const;
    UINT GetHeight() const;

    void SetUnityTexturePtr(ID3D11Texture2D* ptr);
    ID3D11Texture2D* GetUnityTexturePtr() const;

    bool Capture();
    bool CaptureOnce();
    bool Upload();
    bool UploadOnce();
    bool Render(bool* retry = nullptr);
    bool RenderOnce(bool* retry = nullptr);

private:
    void InitIconHandleForWin32App();
    void InitIconHandleForStoreApp();
    void CreateIconFromAppLogoPath();

    Window* const window_ = nullptr;
    HICON hIcon_ = nullptr;

    UnityTextureReference unityTexture_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> sharedTexture_;
    HANDLE sharedHandle_ = nullptr;
    std::mutex sharedTextureMutex_;

    Buffer<BYTE> buffer_;
    std::mutex bufferMutex_;

    std::atomic<bool> hasCaptured_ = false;
    std::atomic<bool> hasUploaded_ = false;
    std::atomic<bool> hasRendered_ = false;

    UINT width_ = 0;
    UINT height_ = 0;
    std::wstring appLogoPath_;

};