#pragma once
// Optional host-side bridge. The core never links D3D or retains GPU resources.
#include <native_agent/perception.h>
#include <d3d11.h>
#include <cstring>
#include <vector>
namespace native_agent_adapter {
struct D3D11Image {
    std::vector<std::uint8_t> pixels;
    std::uint32_t width=0,height=0;
    std::uint64_t sampled_ns=0,readback_ns=0,row_copy_ns=0;
};
inline na_status readback_rgba8(ID3D11Device* device,ID3D11DeviceContext* context,ID3D11Texture2D* texture,D3D11Image& out) {
    out={};
    if(!device||!context||!texture) return NA_INVALID_ARGUMENT;
    D3D11_TEXTURE2D_DESC desc{}; texture->GetDesc(&desc);
    if(desc.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||desc.SampleDesc.Count!=1||desc.ArraySize!=1||desc.MipLevels!=1||!desc.Width||!desc.Height||desc.Width>2048||desc.Height>2048||static_cast<std::uint64_t>(desc.Width)*desc.Height*4>NA_PERCEPTION_IMAGE_MAX) return NA_UNSUPPORTED;
    ID3D11Device* texture_device=nullptr; texture->GetDevice(&texture_device);
    const bool same=texture_device==device; if(texture_device) texture_device->Release(); if(!same) return NA_INVALID_ARGUMENT;
    ID3D11Device* context_device=nullptr; context->GetDevice(&context_device);
    const bool context_same=context_device==device; if(context_device) context_device->Release(); if(!context_same||context->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE) return NA_INVALID_ARGUMENT;
    out.pixels.resize(static_cast<std::size_t>(desc.Width)*desc.Height*4);
    desc.Usage=D3D11_USAGE_STAGING; desc.BindFlags=0; desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ; desc.MiscFlags=0;
    ID3D11Texture2D* staging=nullptr;
    if(FAILED(device->CreateTexture2D(&desc,nullptr,&staging))) return NA_CAPACITY_EXCEEDED;
    na_monotonic_ns(&out.sampled_ns);
    context->CopyResource(staging,texture); D3D11_MAPPED_SUBRESOURCE mapped{};
    const auto result=context->Map(staging,0,D3D11_MAP_READ,0,&mapped);
    std::uint64_t mapped_ns=0; na_monotonic_ns(&mapped_ns); out.readback_ns=mapped_ns-out.sampled_ns;
    if(FAILED(result)) { staging->Release(); return NA_IO_ERROR; }
    for(UINT row=0;row<desc.Height;++row) std::memcpy(out.pixels.data()+static_cast<std::size_t>(row)*desc.Width*4,static_cast<const std::uint8_t*>(mapped.pData)+static_cast<std::size_t>(row)*mapped.RowPitch,desc.Width*4);
    std::uint64_t copied=0; na_monotonic_ns(&copied); out.row_copy_ns=copied-mapped_ns;
    context->Unmap(staging,0); staging->Release(); out.width=desc.Width; out.height=desc.Height; return NA_OK;
}
}
