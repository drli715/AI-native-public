#include "perception.hpp"
#include "lifecycle_fixture.hpp"
#include "d3d11_readback.hpp"
#include <dxgi.h>
#include <iostream>
using namespace native_agent_c;
int main() {
    ID3D11Device* device=nullptr; ID3D11DeviceContext* context=nullptr; ID3D11Texture2D* texture=nullptr;
    try {
        auto driver=D3D_DRIVER_TYPE_HARDWARE; D3D_FEATURE_LEVEL feature{};
        auto hr=D3D11CreateDevice(nullptr,driver,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,&feature,&context);
        if(FAILED(hr)) { driver=D3D_DRIVER_TYPE_WARP; hr=D3D11CreateDevice(nullptr,driver,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,&feature,&context); }
        if(FAILED(hr)) throw std::runtime_error("no D3D11 hardware or WARP device");
        std::vector<std::uint8_t> pixels(64*64*4);
        for(std::size_t i=0;i<pixels.size();++i) pixels[i]=static_cast<std::uint8_t>(i*17);
        D3D11_TEXTURE2D_DESC desc{}; desc.Width=64; desc.Height=64; desc.MipLevels=desc.ArraySize=1; desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM; desc.SampleDesc.Count=1; desc.Usage=D3D11_USAGE_DEFAULT; desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA initial{}; initial.pSysMem=pixels.data(); initial.SysMemPitch=64*4;
        if(FAILED(device->CreateTexture2D(&desc,&initial,&texture))) throw std::runtime_error("texture creation");
        Runtime runtime; Lifecycle life(runtime); Perception p(runtime);
        auto hc=lifecycle_config(); hc.manifest.max_observation_age_ns=60000000000ULL;
        auto host=life.attach(hc); auto session=life.session(host,{sizeof(na_session_config),2,1,0,1}); auto agent=life.bind(session,{sizeof(na_agent_binding),1,101,1});
        auto config=p.defaults(); config.max_age_ns=60000000000ULL; p.open(host,config);
        std::uint64_t readback_total=0,row_copy_total=0;
        for(unsigned n=1;n<=16;++n) {
            native_agent_adapter::D3D11Image image; check(native_agent_adapter::readback_rgba8(device,context,texture,image));
            if(image.pixels!=pixels||!image.readback_ns) throw std::runtime_error("GPU texture content differs");
            readback_total+=image.readback_ns; row_copy_total+=image.row_copy_ns;
            // The synthetic host snapshot and texture describe the same fixed
            // scene, sampled when the readback CopyResource was submitted.
            na_perception_frame semantic{}; semantic.struct_size=sizeof(semantic); semantic.kind=1; semantic.permissions=1; semantic.sequence=n*2-1; semantic.observation=lifecycle_observation(runtime.handle(),agent,n,102); semantic.observation.sampled_monotonic_ns=image.sampled_ns; semantic.sampled_monotonic_ns=image.sampled_ns; std::strcpy(semantic.source,"fixed-scene");
            auto sid=p.publish(agent,semantic); auto f=semantic; f.kind=2; f.sequence=n*2; f.base_sequence=n; f.pixel_format=3; f.width=f.height=64; f.row_stride=256; f.image_bytes=16384; f.transfer=1; f.gpu_readback_ns=image.readback_ns; std::strcpy(f.source,"d3d11-camera");
            auto frame=p.publish(agent,f,image.pixels.data(),16384); auto v=p.acquire(agent,frame); p.release(frame); p.release(sid);
            if(p.read(v.lease,0,16384)!=pixels) throw std::runtime_error("perception GPU roundtrip");
            na_perception_output output{}; output.struct_size=sizeof(output); na_perception_completion done{}; check(p.complete(v.lease,&output,done));
        }
        const auto stats=p.stats(host);
        if(stats.gpu_readback_count!=16||stats.gpu_readback_ns!=readback_total||stats.copy_bytes!=16*16384*2||stats.live_image_bytes) throw std::runtime_error("GPU metrics");
        IDXGIDevice* dxgi_device=nullptr; IDXGIAdapter* adapter=nullptr; DXGI_ADAPTER_DESC adapter_desc{};
        if(SUCCEEDED(device->QueryInterface(__uuidof(IDXGIDevice),reinterpret_cast<void**>(&dxgi_device)))) { if(SUCCEEDED(dxgi_device->GetAdapter(&adapter))) { adapter->GetDesc(&adapter_desc); adapter->Release(); } dxgi_device->Release(); }
        std::string adapter_name; for(auto c:adapter_desc.Description) { if(!c) break; adapter_name+=c<128?static_cast<char>(c):'?'; }
        p.close(host); texture->Release(); texture=nullptr; context->Release(); context=nullptr; device->Release(); device=nullptr;
        std::cout<<"{\"status\":\"passed\",\"driver\":\""<<(driver==D3D_DRIVER_TYPE_HARDWARE?"hardware":"WARP software")<<"\",\"adapter\":\""<<adapter_name<<"\",\"vendor_id\":"<<adapter_desc.VendorId<<",\"device_id\":"<<adapter_desc.DeviceId<<",\"feature_level\":"<<feature<<",\"frames\":16,\"gpu_readback_ns\":"<<readback_total<<",\"row_copy_ns\":"<<row_copy_total<<",\"core_copy_ns\":"<<stats.copy_ns<<",\"perception_ns\":"<<stats.perception_ns<<"}\n"; return 0;
    } catch(const std::exception& e) { if(texture) texture->Release(); if(context) context->Release(); if(device) device->Release(); std::cerr<<e.what()<<'\n'; return 1; }
}
