#pragma once
#include <cstdint>
#include <fstream>
#include <vector>
#include <d3d11.h>
#include <wincodec.h>
#include <wrl/client.h>
#include "asset_files.h"
#include "core.h"

namespace Launcher {
using AssetDevice = ID3D11Device;
struct AssetImage {
    uintptr_t Texture() const { return reinterpret_cast<uintptr_t>(view.Get()); }
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
    UINT width{}, height{};
};

// One of the launcher's pictures (asset_files.h), read from assets\ beside the exe. A missing or
// unreadable file gives an empty image: the launcher draws without it.
inline AssetImage LoadAssetImage(ID3D11Device* device, int id) {
    using Microsoft::WRL::ComPtr;
    AssetImage out;
    std::vector<BYTE> file;
    try {
        const auto path = AssetFilePath(ExecutableDirectory() / L"assets", id);
        if (path.empty()) return out;
        std::ifstream in(path, std::ios::binary);
        if (!in) return out;
        in.seekg(0, std::ios::end);
        const auto size = std::streamoff(in.tellg());
        if (size <= 0 || size > 8 * 1024 * 1024) return out;
        file.resize(size_t(size));
        in.seekg(0);
        if (!in.read(reinterpret_cast<char*>(file.data()), size)) return out;
    } catch (...) {
        return out;
    }
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                               IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(file.data(), DWORD(file.size()))) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) ||
        FAILED(frame->GetSize(&out.width, &out.height)) ||
        out.width == 0 || out.height == 0 || out.width > 1024 || out.height > 1024 ||
        FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                                     WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return {};
    std::vector<BYTE> pixels(size_t(out.width) * out.height * 4);
    if (FAILED(converter->CopyPixels(nullptr, out.width * 4, UINT(pixels.size()), pixels.data())))
        return {};
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = out.width;
    desc.Height = out.height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA initial{pixels.data(), out.width * 4, 0};
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(device->CreateTexture2D(&desc, &initial, &texture)) ||
        FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, &out.view)))
        return {};
    return out;
}

} // namespace Launcher
