#pragma once

#include <atomic>
#include <vector>
#include <d3d11.h>
#include <wrl/client.h>

#include "WindowQueue.h"
#include "Thread.h"


class Window;


class UploadManager
{
#ifdef UWC_NATIVE_TESTS
friend struct CursorRegressionTests;
friend struct CaptureThroughputTests;
#endif
public:
    using DevicePtr = Microsoft::WRL::ComPtr<ID3D11Device>;
    using TexturePtr = Microsoft::WRL::ComPtr<ID3D11Texture2D>;

    UploadManager();
    ~UploadManager();

    bool IsReady() const { return isReady_; }
    DevicePtr GetDevice();
    TexturePtr CreateCompatibleSharedTexture(const TexturePtr& texture, bool keyed = false);
    void RequestUploadWindow(int id);
    void DeferUploadWindow(int id); // Upload thread only.
    void RequestUploadIcon(int id);
    void RequestUploadCursor();
    void StartUploadThread();
    void StopUploadThread();

private:
    void CreateDevice();

    std::atomic<bool> isReady_ = false;
    DevicePtr device_;
    std::thread initThread_;
    ThreadLoop threadLoop_ = { L"uWindowCapture - Upload Thread" };
    WindowQueue windowUploadQueue_;
    std::vector<int> deferred_;
    WindowQueue iconUploadQueue_;
};
