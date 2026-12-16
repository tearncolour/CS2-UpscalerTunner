#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <atomic>

namespace utfg
{
    using Microsoft::WRL::ComPtr;

    // Wraps a real System32 IDXGIFactory* to intercept Unity's D3D11 CreateSwapChain / CreateSwapChainForHwnd
    // and replace the main game window's swapchain with FgProxySwapChain.
    class FgProxyFactory final : public IDXGIFactory7
    {
    public:
        explicit FgProxyFactory(IUnknown* realFactory);
        ~FgProxyFactory() = default;

        // IUnknown
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
        ULONG   STDMETHODCALLTYPE AddRef() override;
        ULONG   STDMETHODCALLTYPE Release() override;

        // IDXGIObject
        HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID Name, UINT DataSize, const void* pData) override;
        HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID Name, const IUnknown* pUnknown) override;
        HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID Name, UINT* pDataSize, void* pData) override;
        HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void** ppParent) override;

        // IDXGIFactory
        HRESULT STDMETHODCALLTYPE EnumAdapters(UINT Adapter, IDXGIAdapter** ppAdapter) override;
        HRESULT STDMETHODCALLTYPE MakeWindowAssociation(HWND WindowHandle, UINT Flags) override;
        HRESULT STDMETHODCALLTYPE GetWindowAssociation(HWND* pWindowHandle) override;
        HRESULT STDMETHODCALLTYPE CreateSwapChain(IUnknown* pDevice, DXGI_SWAP_CHAIN_DESC* pDesc, IDXGISwapChain** ppSwapChain) override;
        HRESULT STDMETHODCALLTYPE CreateSoftwareAdapter(HMODULE Module, IDXGIAdapter** ppAdapter) override;

        // IDXGIFactory1
        HRESULT STDMETHODCALLTYPE EnumAdapters1(UINT Adapter, IDXGIAdapter1** ppAdapter) override;
        BOOL    STDMETHODCALLTYPE IsCurrent() override;

        // IDXGIFactory2
        BOOL    STDMETHODCALLTYPE IsWindowedStereoEnabled() override;
        HRESULT STDMETHODCALLTYPE CreateSwapChainForHwnd(IUnknown* pDevice, HWND hWnd, const DXGI_SWAP_CHAIN_DESC1* pDesc, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc, IDXGIOutput* pRestrictToOutput, IDXGISwapChain1** ppSwapChain) override;
        HRESULT STDMETHODCALLTYPE CreateSwapChainForCoreWindow(IUnknown* pDevice, IUnknown* pWindow, const DXGI_SWAP_CHAIN_DESC1* pDesc, IDXGIOutput* pRestrictToOutput, IDXGISwapChain1** ppSwapChain) override;
        HRESULT STDMETHODCALLTYPE GetSharedResourceAdapterLuid(HANDLE hResource, LUID* pLuid) override;
        HRESULT STDMETHODCALLTYPE RegisterStereoStatusWindow(HWND WindowHandle, UINT wMsg, DWORD* pdwCookie) override;
        HRESULT STDMETHODCALLTYPE RegisterStereoStatusEvent(HANDLE hEvent, DWORD* pdwCookie) override;
        void    STDMETHODCALLTYPE UnregisterStereoStatus(DWORD dwCookie) override;
        HRESULT STDMETHODCALLTYPE RegisterOcclusionStatusWindow(HWND WindowHandle, UINT wMsg, DWORD* pdwCookie) override;
        HRESULT STDMETHODCALLTYPE RegisterOcclusionStatusEvent(HANDLE hEvent, DWORD* pdwCookie) override;
        void    STDMETHODCALLTYPE UnregisterOcclusionStatus(DWORD dwCookie) override;
        HRESULT STDMETHODCALLTYPE CreateSwapChainForComposition(IUnknown* pDevice, const DXGI_SWAP_CHAIN_DESC1* pDesc, IDXGIOutput* pRestrictToOutput, IDXGISwapChain1** ppSwapChain) override;

        // IDXGIFactory3
        UINT    STDMETHODCALLTYPE GetCreationFlags() override;

        // IDXGIFactory4
        HRESULT STDMETHODCALLTYPE EnumAdapterByLuid(LUID AdapterLuid, REFIID riid, void** ppvAdapter) override;
        HRESULT STDMETHODCALLTYPE EnumWarpAdapter(REFIID riid, void** ppvAdapter) override;

        // IDXGIFactory5
        HRESULT STDMETHODCALLTYPE CheckFeatureSupport(DXGI_FEATURE Feature, void* pFeatureSupportData, UINT FeatureSupportDataSize) override;

        // IDXGIFactory6
        HRESULT STDMETHODCALLTYPE EnumAdapterByGpuPreference(UINT Adapter, DXGI_GPU_PREFERENCE GpuPreference, REFIID riid, void** ppvAdapter) override;

        // IDXGIFactory7
        HRESULT STDMETHODCALLTYPE RegisterAdaptersChangedEvent(HANDLE hEvent, DWORD* pdwCookie) override;
        HRESULT STDMETHODCALLTYPE UnregisterAdaptersChangedEvent(DWORD dwCookie) override;

    private:
        bool TryCreateBridgeSwapChain(
            IUnknown* pDevice,
            HWND hWnd,
            const DXGI_SWAP_CHAIN_DESC1& desc1,
            const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fsDesc,
            IDXGISwapChain1** ppSwapChain);

        std::atomic<ULONG>    m_RefCount{ 1 };
        ComPtr<IDXGIFactory>  m_F0;
        ComPtr<IDXGIFactory1> m_F1;
        ComPtr<IDXGIFactory2> m_F2;
        ComPtr<IDXGIFactory3> m_F3;
        ComPtr<IDXGIFactory4> m_F4;
        ComPtr<IDXGIFactory5> m_F5;
        ComPtr<IDXGIFactory6> m_F6;
        ComPtr<IDXGIFactory7> m_F7;
    };
}
