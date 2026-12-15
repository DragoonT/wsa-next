// WSA-Next © 2026 Marek Wesołowski - wesmar
// WsaApkThumb.dll: Explorer's thumbnail handler for Android app files. Windows loads it in its own
// isolated process (a dllhost surrogate), hands it the file as a stream (IInitializeWithStream)
// and keeps the pictures in its thumbnail cache. WSA-Next Setup registers it for .apk, .apks,
// .apkm and .xapk (build_msi.ps1).
#include "thumbnail/ApkIcon.h"
#include <Windows.h>
#include <shlwapi.h>
#include <thumbcache.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <new>

#pragma comment(lib, "shlwapi.lib")

using Microsoft::WRL::ComPtr;

namespace {

// {CA11E3D6-E5D2-4BE0-9016-48CC0FAC7624}: build_msi.ps1 registers this class. Never change it.
constexpr CLSID kClsid = {0xca11e3d6, 0xe5d2, 0x4be0, {0x90, 0x16, 0x48, 0xcc, 0x0f, 0xac, 0x76, 0x24}};
// Explorer asks for 16 to 2560 pixels (its cache's largest size).
constexpr UINT kMinSize = 16, kMaxSize = 2560;

std::atomic<long> g_objects{0}, g_locks{0};

class Provider final : public IInitializeWithStream, public IThumbnailProvider {
public:
    Provider() { ++g_objects; }
    Provider(const Provider&) = delete;
    Provider& operator=(const Provider&) = delete;

    IFACEMETHODIMP QueryInterface(REFIID riid, void** object) override {
#pragma warning(suppress : 4838)  // QITAB's offset is a DWORD (OFFSETOFCLASS gives a size_t)
        static const QITAB table[] = {QITABENT(Provider, IInitializeWithStream), QITABENT(Provider, IThumbnailProvider), {}};
        return QISearch(this, table, riid, object);
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(++m_references); }
    IFACEMETHODIMP_(ULONG) Release() override {
        const long left = --m_references;
        if (left == 0) delete this;
        return static_cast<ULONG>(left);
    }

    IFACEMETHODIMP Initialize(IStream* stream, DWORD) override {
        if (!stream) return E_INVALIDARG;
        if (m_stream) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        m_stream = stream;
        return S_OK;
    }

    IFACEMETHODIMP GetThumbnail(UINT cx, HBITMAP* bitmap, WTS_ALPHATYPE* alpha) override {
        if (!bitmap || !alpha) return E_POINTER;
        *bitmap = nullptr;
        *alpha = WTSAT_UNKNOWN;
        if (!m_stream) return E_UNEXPECTED;
        const UINT size = std::clamp(cx, kMinSize, kMaxSize);
        std::vector<std::uint8_t> pixels;
        try {
            pixels = WN::Thumbnail::RenderIcon(m_stream.Get(), size);
        } catch (...) {  // out of memory on a huge file: no thumbnail, Explorer shows the type's icon
            return E_FAIL;
        }
        if (pixels.empty()) return E_FAIL;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof info.bmiHeader;
        info.bmiHeader.biWidth = static_cast<LONG>(size);
        info.bmiHeader.biHeight = -static_cast<LONG>(size);  // top row first
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        const HBITMAP made = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!made || !bits) return E_OUTOFMEMORY;
        std::memcpy(bits, pixels.data(), pixels.size());
        *bitmap = made;
        *alpha = WTSAT_ARGB;
        return S_OK;
    }

private:
    ~Provider() { --g_objects; }

    std::atomic<long> m_references{1};
    ComPtr<IStream> m_stream;
};

class Factory final : public IClassFactory {
public:
    IFACEMETHODIMP QueryInterface(REFIID riid, void** object) override {
        if (!object) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *object = static_cast<IClassFactory*>(this);
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    // One factory for the life of the DLL.
    IFACEMETHODIMP_(ULONG) AddRef() override { return 2; }
    IFACEMETHODIMP_(ULONG) Release() override { return 1; }

    IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        auto* provider = new (std::nothrow) Provider();
        if (!provider) return E_OUTOFMEMORY;
        const HRESULT result = provider->QueryInterface(riid, object);
        provider->Release();
        return result;
    }
    IFACEMETHODIMP LockServer(BOOL lock) override {
        if (lock) ++g_locks;
        else --g_locks;
        return S_OK;
    }
};

Factory g_factory;

}  // namespace

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(module);
    return TRUE;
}

_Check_return_ STDAPI DllGetClassObject(_In_ REFCLSID clsid, _In_ REFIID riid, _Outptr_ LPVOID FAR* object) {
    if (!object) return E_POINTER;
    *object = nullptr;
    if (clsid != kClsid) return CLASS_E_CLASSNOTAVAILABLE;
    return g_factory.QueryInterface(riid, object);
}

__control_entrypoint(DllExport) STDAPI DllCanUnloadNow() { return g_objects == 0 && g_locks == 0 ? S_OK : S_FALSE; }
