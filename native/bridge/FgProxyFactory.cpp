#include "FgProxyFactory.h"
#include "FgProxySwapChain.h"
#include "FgConfig.h"
#include "FgLog.h"

#include <d3d11.h>

namespace utfg
{
    bool               IsProxyBridgeEnabled();
    FgRuntimeConfig    GetLiveRuntimeConfig();
    bool               HasActiveSwapChain();

    FgProxyFactory::FgProxyFactory(IUnknown* realFactory)
    {
        if (!realFactory) return;
        realFactory->QueryInterface(IID_PPV_ARGS(&m_F0));
        realFactory->QueryInterface(IID_PPV_ARGS(&m_F1));
        realFactory->QueryInterface(IID_PPV_ARGS(&m_F2));
        realFactory->QueryInterface(IID_PPV_ARGS(&m_F3));
        realFactory->QueryInterface(IID_PPV_ARGS(&m_F4));
        realFactory->QueryInterface(IID_PPV_ARGS(&m_F5));
        realFactory->QueryInterface(IID_PPV_ARGS(&m_F6));
        realFactory->QueryInterface(IID_PPV_ARGS(&m_F7));
    }

    HRESULT STDMETHODCALLTYPE FgProxyFactory::QueryInterface(REFIID riid, void** ppvObject)
    {
        if (!ppvObject) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDXGIObject) || riid == __uuidof(IDXGIFactory))
        {
            *ppvObject = static_cast<IDXGIFactory*>(this); AddRef(); return S_OK;
        }
        if (riid == __uuidof(IDXGIFactory1) && m_F1) { *ppvObject = static_cast<IDXGIFactory1*>(this); AddRef(); return S_OK; }
        if (riid == __uuidof(IDXGIFactory2) && m_F2) { *ppvObject = static_cast<IDXGIFactory2*>(this); AddRef(); return S_OK; }
        if (riid == __uuidof(IDXGIFactory3) && m_F3) { *ppvObject = static_cast<IDXGIFactory3*>(this); AddRef(); return S_OK; }
        if (riid == __uuidof(IDXGIFactory4) && m_F4) { *ppvObject = static_cast<IDXGIFactory4*>(this); AddRef(); return S_OK; }
        if (riid == __uuidof(IDXGIFactory5) && m_F5) { *ppvObject = static_cast<IDXGIFactory5*>(this); AddRef(); return S_OK; }
        if (riid == __uuidof(IDXGIFactory6) && m_F6) { *ppvObject = static_cast<IDXGIFactory6*>(this); AddRef(); return S_OK; }
        if (riid == __uuidof(IDXGIFactory7) && m_F7) { *ppvObject = static_cast<IDXGIFactory7*>(this); AddRef(); return S_OK; }
        return m_F0 ? m_F0->QueryInterface(riid, ppvObject) : E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE FgProxyFactory::AddRef()  { return m_RefCount.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE FgProxyFactory::Release()
    {
        ULONG c = m_RefCount.fetch_sub(1) - 1;
        if (c == 0) delete this;
        return c;
    }

    bool FgProxyFactory::TryCreateBridgeSwapChain(
        IUnknown* pDevice,
        HWND hWnd,
        const DXGI_SWAP_CHAIN_DESC1& desc1,
        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fsDesc,
        IDXGISwapChain1** ppSwapChain)
    {
        if (!IsProxyBridgeEnabled() || HasActiveSwapChain() || !pDevice || !hWnd || !m_F4)
            return false;

        // Only wrap Unity's D3D11 game window swapchain (do NOT wrap D3D12 queues or tiny probe windows)
        ComPtr<ID3D11Device> d3d11Dev;
        if (FAILED(pDevice->QueryInterface(IID_PPV_ARGS(&d3d11Dev))))
            return false;

        RECT rc{};
        GetClientRect(hWnd, &rc);
        UINT w = desc1.Width  != 0 ? desc1.Width  : static_cast<UINT>(rc.right - rc.left);
        UINT h = desc1.Height != 0 ? desc1.Height : static_cast<UINT>(rc.bottom - rc.top);
        if (w < 320 || h < 240)
            return false;

        const FgRuntimeConfig cfg = GetLiveRuntimeConfig();
        if (cfg.preferredBackend == FG_BACKEND_NONE)
            return false;

        auto* proxySc = new FgProxySwapChain();
        if (!proxySc->Initialize(
            d3d11Dev.Get(),
            m_F4.Get(),
            hWnd,
            desc1,
            fsDesc,
            static_cast<FgBackendType>(cfg.preferredBackend),
            cfg.allowAsyncCompute != 0,
            GetFgDirectory()))
        {
            proxySc->Release();
            LogWarn("FgProxyFactory: bridge init failed, falling back to vanilla D3D11 SwapChain");
            return false;
        }

        *ppSwapChain = proxySc;
        return true;
    }

    HRESULT STDMETHODCALLTYPE FgProxyFactory::CreateSwapChain(IUnknown* pDevice, DXGI_SWAP_CHAIN_DESC* pDesc, IDXGISwapChain** ppSwapChain)
    {
        if (!pDesc || !ppSwapChain) return E_INVALIDARG;

        DXGI_SWAP_CHAIN_DESC1 d1{};
        d1.Width       = pDesc->BufferDesc.Width;
        d1.Height      = pDesc->BufferDesc.Height;
        d1.Format      = pDesc->BufferDesc.Format;
        d1.Stereo      = FALSE;
        d1.SampleDesc  = pDesc->SampleDesc;
        d1.BufferUsage = pDesc->BufferUsage;
        d1.BufferCount = pDesc->BufferCount;
        d1.Scaling     = DXGI_SCALING_STRETCH;
        d1.SwapEffect  = pDesc->SwapEffect;
        d1.AlphaMode   = DXGI_ALPHA_MODE_UNSPECIFIED;
        d1.Flags       = pDesc->Flags;

        DXGI_SWAP_CHAIN_FULLSCREEN_DESC fs{};
        fs.RefreshRate      = pDesc->BufferDesc.RefreshRate;
        fs.ScanlineOrdering = pDesc->BufferDesc.ScanlineOrdering;
        fs.Scaling          = pDesc->BufferDesc.Scaling;
        fs.Windowed         = pDesc->Windowed;

        IDXGISwapChain1* sc1 = nullptr;
        if (TryCreateBridgeSwapChain(pDevice, pDesc->OutputWindow, d1, &fs, &sc1))
        {
            *ppSwapChain = sc1;
            return S_OK;
        }
        return m_F0->CreateSwapChain(pDevice, pDesc, ppSwapChain);
    }

    HRESULT STDMETHODCALLTYPE FgProxyFactory::CreateSwapChainForHwnd(
        IUnknown* pDevice,
        HWND hWnd,
        const DXGI_SWAP_CHAIN_DESC1* pDesc,
        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc,
        IDXGIOutput* pRestrictToOutput,
        IDXGISwapChain1** ppSwapChain)
    {
        if (!pDesc || !ppSwapChain) return E_INVALIDARG;
        if (TryCreateBridgeSwapChain(pDevice, hWnd, *pDesc, pFullscreenDesc, ppSwapChain))
            return S_OK;
        return m_F2->CreateSwapChainForHwnd(pDevice, hWnd, pDesc, pFullscreenDesc, pRestrictToOutput, ppSwapChain);
    }

    // Pure forwarding methods
    HRESULT STDMETHODCALLTYPE FgProxyFactory::SetPrivateData(REFGUID Name, UINT DataSize, const void* pData) { return m_F0->SetPrivateData(Name, DataSize, pData); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::SetPrivateDataInterface(REFGUID Name, const IUnknown* pUnknown) { return m_F0->SetPrivateDataInterface(Name, pUnknown); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::GetPrivateData(REFGUID Name, UINT* pDataSize, void* pData) { return m_F0->GetPrivateData(Name, pDataSize, pData); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::GetParent(REFIID riid, void** ppParent) { return m_F0->GetParent(riid, ppParent); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::EnumAdapters(UINT Adapter, IDXGIAdapter** ppAdapter) { return m_F0->EnumAdapters(Adapter, ppAdapter); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::MakeWindowAssociation(HWND WindowHandle, UINT Flags) { return m_F0->MakeWindowAssociation(WindowHandle, Flags); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::GetWindowAssociation(HWND* pWindowHandle) { return m_F0->GetWindowAssociation(pWindowHandle); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::CreateSoftwareAdapter(HMODULE Module, IDXGIAdapter** ppAdapter) { return m_F0->CreateSoftwareAdapter(Module, ppAdapter); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::EnumAdapters1(UINT Adapter, IDXGIAdapter1** ppAdapter) { return m_F1->EnumAdapters1(Adapter, ppAdapter); }
    BOOL    STDMETHODCALLTYPE FgProxyFactory::IsCurrent() { return m_F1->IsCurrent(); }
    BOOL    STDMETHODCALLTYPE FgProxyFactory::IsWindowedStereoEnabled() { return m_F2->IsWindowedStereoEnabled(); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::CreateSwapChainForCoreWindow(IUnknown* pDevice, IUnknown* pWindow, const DXGI_SWAP_CHAIN_DESC1* pDesc, IDXGIOutput* pRestrictToOutput, IDXGISwapChain1** ppSwapChain) { return m_F2->CreateSwapChainForCoreWindow(pDevice, pWindow, pDesc, pRestrictToOutput, ppSwapChain); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::GetSharedResourceAdapterLuid(HANDLE hResource, LUID* pLuid) { return m_F2->GetSharedResourceAdapterLuid(hResource, pLuid); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::RegisterStereoStatusWindow(HWND WindowHandle, UINT wMsg, DWORD* pdwCookie) { return m_F2->RegisterStereoStatusWindow(WindowHandle, wMsg, pdwCookie); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::RegisterStereoStatusEvent(HANDLE hEvent, DWORD* pdwCookie) { return m_F2->RegisterStereoStatusEvent(hEvent, pdwCookie); }
    void    STDMETHODCALLTYPE FgProxyFactory::UnregisterStereoStatus(DWORD dwCookie) { m_F2->UnregisterStereoStatus(dwCookie); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::RegisterOcclusionStatusWindow(HWND WindowHandle, UINT wMsg, DWORD* pdwCookie) { return m_F2->RegisterOcclusionStatusWindow(WindowHandle, wMsg, pdwCookie); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::RegisterOcclusionStatusEvent(HANDLE hEvent, DWORD* pdwCookie) { return m_F2->RegisterOcclusionStatusEvent(hEvent, pdwCookie); }
    void    STDMETHODCALLTYPE FgProxyFactory::UnregisterOcclusionStatus(DWORD dwCookie) { m_F2->UnregisterOcclusionStatus(dwCookie); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::CreateSwapChainForComposition(IUnknown* pDevice, const DXGI_SWAP_CHAIN_DESC1* pDesc, IDXGIOutput* pRestrictToOutput, IDXGISwapChain1** ppSwapChain) { return m_F2->CreateSwapChainForComposition(pDevice, pDesc, pRestrictToOutput, ppSwapChain); }
    UINT    STDMETHODCALLTYPE FgProxyFactory::GetCreationFlags() { return m_F3->GetCreationFlags(); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::EnumAdapterByLuid(LUID AdapterLuid, REFIID riid, void** ppvAdapter) { return m_F4->EnumAdapterByLuid(AdapterLuid, riid, ppvAdapter); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::EnumWarpAdapter(REFIID riid, void** ppvAdapter) { return m_F4->EnumWarpAdapter(riid, ppvAdapter); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::CheckFeatureSupport(DXGI_FEATURE Feature, void* pFeatureSupportData, UINT FeatureSupportDataSize) { return m_F5->CheckFeatureSupport(Feature, pFeatureSupportData, FeatureSupportDataSize); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::EnumAdapterByGpuPreference(UINT Adapter, DXGI_GPU_PREFERENCE GpuPreference, REFIID riid, void** ppvAdapter) { return m_F6->EnumAdapterByGpuPreference(Adapter, GpuPreference, riid, ppvAdapter); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::RegisterAdaptersChangedEvent(HANDLE hEvent, DWORD* pdwCookie) { return m_F7->RegisterAdaptersChangedEvent(hEvent, pdwCookie); }
    HRESULT STDMETHODCALLTYPE FgProxyFactory::UnregisterAdaptersChangedEvent(DWORD dwCookie) { return m_F7->UnregisterAdaptersChangedEvent(dwCookie); }
}
