#pragma once

#include <d3d11.h>

#include "IUnityInterface.h"
#include "IUnityGraphicsD3D11.h"
#include "UploadManager.h"
#include "WindowManager.h"
#include "Debug.h"
#include "Util.h"
#include "Window.h"
#include "Unity.h"
#include "Cursor.h"

#pragma comment(lib, "d3d11.lib")

using namespace Microsoft::WRL;
using DevicePtr = Microsoft::WRL::ComPtr<ID3D11Device>;
using TexturePtr = Microsoft::WRL::ComPtr<ID3D11Texture2D>;



namespace
{
    constexpr int kBatchLimit = 32;
}


// ---


UploadManager::UploadManager()
{
    initThread_ = std::thread([this]
    {
        CreateDevice();
        StartUploadThread();
        isReady_ = true;
    });
}


UploadManager::~UploadManager()
{
    if (initThread_.joinable())
    {
        initThread_.join();
    }

    StopUploadThread();
}


void UploadManager::CreateDevice()
{
    ComPtr<IDXGIDevice1> dxgiDevice;
    if (FAILED(GetUnityDevice()->QueryInterface(IID_PPV_ARGS(&dxgiDevice)))) {
        Debug::Error(__FUNCTION__, " => QueryInterface from IUnityGraphicsD3D11 to IDXGIDevice1 failed.");
        return;
    }

    ComPtr<IDXGIAdapter> dxgiAdapter;
    if (FAILED(dxgiDevice->GetAdapter(&dxgiAdapter))) {
        Debug::Error(__FUNCTION__, " => QueryInterface from IDXGIDevice1 to IDXGIAdapter failed.");
        return;
    }

    const auto driverType = D3D_DRIVER_TYPE_UNKNOWN;
    const auto flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    const D3D_FEATURE_LEVEL featureLevelsRequested[] =
    {
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
        D3D_FEATURE_LEVEL_9_3,
        D3D_FEATURE_LEVEL_9_2,
        D3D_FEATURE_LEVEL_9_1
    };
    const UINT numLevelsRequested = sizeof(featureLevelsRequested) / sizeof(D3D_FEATURE_LEVEL);
    D3D_FEATURE_LEVEL featureLevelsSupported;

    D3D11CreateDevice(
        dxgiAdapter.Get(),
        driverType,
        nullptr,
        flags,
        featureLevelsRequested,
        numLevelsRequested,
        D3D11_SDK_VERSION,
        &device_,
        &featureLevelsSupported,
        nullptr);
}


DevicePtr UploadManager::GetDevice()
{ 
    return device_;
}


TexturePtr UploadManager::CreateCompatibleSharedTexture(const TexturePtr& texture, bool keyed)
{
    if (!device_)
    {
        Debug::Error(__FUNCTION__, "device has not been created yet.");
        return nullptr;
    }

    TexturePtr sharedTexture;

    D3D11_TEXTURE2D_DESC srcDesc;
    texture->GetDesc(&srcDesc);

    D3D11_TEXTURE2D_DESC desc = srcDesc;
    desc.MiscFlags = keyed ? D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX : D3D11_RESOURCE_MISC_SHARED;
    desc.MipLevels = desc.ArraySize = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.CPUAccessFlags = 0;
    if (desc.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    if (desc.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS || desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;

    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &sharedTexture)))
    {
        Debug::Error(__FUNCTION__, " => GetDevice()->CreateTexture2D() failed.");
        return nullptr;
    }

    return sharedTexture;
}


void UploadManager::StartUploadThread()
{
    threadLoop_.Start([this] 
    { 
        for (int processed = 0; processed < kBatchLimit; ++processed)
        {
            const int windowId = windowUploadQueue_.Dequeue();
            if (windowId < 0) break;
            if (auto window = WindowManager::Get().GetWindow(windowId))
            {
                window->Upload();
            }
        }

        for (int processed = 0; processed < kBatchLimit; ++processed)
        {
            const int iconId = iconUploadQueue_.Dequeue();
            if (iconId < 0) break;
            if (auto window = WindowManager::Get().GetWindow(iconId))
            {
                window->UploadIcon();
            }
        }

        // Check cursor upload
        if (auto& cursor = WindowManager::Get().GetCursor())
        {
            cursor->Upload();
        }
        if (!deferred_.empty())
        {
            // A GPU-busy mailbox hasn't drained its source frame. Retry even if that
            // source never changes again. No spinning or waiting on Unity's thread.
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            for (const int id : deferred_) windowUploadQueue_.Enqueue(id);
            deferred_.clear();
        }
        if (!windowUploadQueue_.Empty() || !iconUploadQueue_.Empty()) threadLoop_.Wake();
    }, ThreadLoop::microseconds::zero(), ThreadLoop::WaitMode::OnRequest);
}


void UploadManager::StopUploadThread()
{
    threadLoop_.Stop();
}


void UploadManager::RequestUploadWindow(int id)
{
    windowUploadQueue_.Enqueue(id);
    threadLoop_.Wake();
}


void UploadManager::RequestUploadIcon(int id)
{
    iconUploadQueue_.Enqueue(id);
    threadLoop_.Wake();
}

void UploadManager::DeferUploadWindow(int id)
{
    deferred_.push_back(id);
}

void UploadManager::RequestUploadCursor()
{
    threadLoop_.Wake();
}