// Exercise the renderer's actual transfer function and its blend in D3D11 WARP.
// Takes the path to the patched gpui_windows/src/shaders.hlsl. Requires no HWND.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <bit>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <vector>

using Microsoft::WRL::ComPtr;
using Color=std::array<float,4>;

static void check(HRESULT hr) {
    if (FAILED(hr)) throw std::runtime_error("D3D call failed " + std::to_string(hr));
}

static std::string read(const std::filesystem::path& file) {
    std::ifstream input(file);
    if (!input) throw std::runtime_error("Unreadable shader");
    std::ostringstream content;
    content<<input.rdbuf();
    return content.str();
}

static ComPtr<ID3DBlob> compile(const std::string& source, const char* entry, const char* target) {
    ComPtr<ID3DBlob> code,errors;
    auto hr=D3DCompile(source.data(),source.size(),nullptr,nullptr,nullptr,entry,target,
                       D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&errors);
    if (FAILED(hr) && errors)
        std::cerr.write(static_cast<const char*>(errors->GetBufferPointer()),errors->GetBufferSize());
    check(hr);
    return code;
}

int wmain(int argc,wchar_t** argv) try {
    if (argc!=2) return 2;
    std::filesystem::path file(argv[1]);
    auto shader=read(file);
    const std::string include="#include \"alpha_correction.hlsl\"";
    shader.replace(shader.find(include),include.size(),read(file.parent_path()/"alpha_correction.hlsl"));
    // Validate the eight production pixel paths as well as the measured swatches.
    for (auto name:{"quad","opaque_quad","path_tile","shadow","underline","monochrome_sprite",
                    "subpixel_sprite","polychrome_sprite"})
        compile(shader,(std::string(name)+"_fragment").c_str(),"ps_4_1");
    shader+=R"(
float4 color_test_vs(uint vertex: SV_VertexID): SV_Position {
    return float4(vertex == 1 ? 3.0 : -1.0, vertex == 2 ? 3.0 : -1.0,0,1);
}
float4 color_test_ps(float4 pos: SV_Position): SV_Target {
    const float4 samples[6]={float4(1,1,1,1), float4(1,130.0/255,50.0/255,1),
        float4(0.040,0.041,0.5,0.5), float4(0.5,0.5,0.5,1),
        float4(0.501,0.501,0.501,1),float4(1,0,0,0)};
    return ui_output(samples[(uint)pos.x]);
}
)";
    auto vsCode=compile(shader,"color_test_vs","vs_4_1"),psCode=compile(shader,"color_test_ps","ps_4_1");
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                            nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&ctx));
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    check(device->CreateVertexShader(vsCode->GetBufferPointer(),vsCode->GetBufferSize(),nullptr,&vs));
    check(device->CreatePixelShader(psCode->GetBufferPointer(),psCode->GetBufferSize(),nullptr,&ps));
    ctx->VSSetShader(vs.Get(),nullptr,0);
    ctx->PSSetShader(ps.Get(),nullptr,0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode=D3D11_FILL_SOLID;
    raster.CullMode=D3D11_CULL_NONE;
    raster.DepthClipEnable=TRUE;
    ComPtr<ID3D11RasterizerState> ras;
    check(device->CreateRasterizerState(&raster,&ras));
    ctx->RSSetState(ras.Get());
    D3D11_VIEWPORT viewport{0,0,6,1,0,1};
    ctx->RSSetViewports(1,&viewport);
    D3D11_BLEND_DESC blend{};
    auto& rt=blend.RenderTarget[0];
    rt.BlendEnable=TRUE;
    rt.SrcBlend=D3D11_BLEND_SRC_ALPHA;
    rt.DestBlend=D3D11_BLEND_INV_SRC_ALPHA;
    rt.BlendOp=D3D11_BLEND_OP_ADD;
    rt.SrcBlendAlpha=D3D11_BLEND_ONE;
    rt.DestBlendAlpha=D3D11_BLEND_INV_SRC_ALPHA;
    rt.BlendOpAlpha=D3D11_BLEND_OP_ADD;
    rt.RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_ALL;
    ComPtr<ID3D11BlendState> blendState;
    check(device->CreateBlendState(&blend,&blendState));
    ctx->OMSetBlendState(blendState.Get(),nullptr,~0u);
    const Color input[]={{1,1,1,1},{1,130.f/255,50.f/255,1},{.040f,.041f,.5f,.5f},
                         {.5f,.5f,.5f,1},{.501f,.501f,.501f,1},{1,0,0,0}};
    for (float white:{0.f,1.f,3.f}) {
        float globals[12]{};
        globals[10]=white;
        D3D11_BUFFER_DESC cb{sizeof(globals),D3D11_USAGE_IMMUTABLE,D3D11_BIND_CONSTANT_BUFFER,0,0,0};
        D3D11_SUBRESOURCE_DATA init{globals,0,0};
        ComPtr<ID3D11Buffer> constants;
        check(device->CreateBuffer(&cb,&init,&constants));
        ctx->PSSetConstantBuffers(0,1,constants.GetAddressOf());
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=6;desc.Height=desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;
        desc.Format=white?DXGI_FORMAT_R16G16B16A16_FLOAT:DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.BindFlags=D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> target,staging;
        check(device->CreateTexture2D(&desc,nullptr,&target));
        ComPtr<ID3D11RenderTargetView> view;
        check(device->CreateRenderTargetView(target.Get(),nullptr,&view));
        const float zero[4]{};
        ctx->ClearRenderTargetView(view.Get(),zero);
        ctx->OMSetRenderTargets(1,view.GetAddressOf(),nullptr);
        ctx->Draw(3,0);
        desc.BindFlags=0;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        check(device->CreateTexture2D(&desc,nullptr,&staging));
        ctx->CopyResource(staging.Get(),target.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        check(ctx->Map(staging.Get(),0,D3D11_MAP_READ,0,&map));
        bool ok=true;
        for (int x=0;x<6;++x) {
            for (int c=0;c<4;++c) {
                const auto value=input[x][c],a=input[x][3];
                float expected=c==3 ? a : value*a;
                if (white && c<3) expected=a*white*(value<=0.04045f ? value/12.92f :
                                                   std::pow((value+0.055f)/1.055f,2.4f));
                float actual;
                if (white) {
                    const auto raw=static_cast<const uint16_t*>(map.pData)[4*x+c];
                    actual=static_cast<float>(std::bit_cast<_Float16>(raw));
                } else {
                    const int bgra[]={2,1,0,3};
                    actual=static_cast<const uint8_t*>(map.pData)[4*x+bgra[c]]/255.f;
                }
                const float tolerance=white?std::max(0.000008f,std::abs(expected)*.0012f):.0041f;
                if (std::abs(actual-expected)>tolerance) {
                    std::cerr<<"x="<<x<<" channel="<<c<<" expected="<<expected<<" actual="<<actual<<'\n';
                    ok=false;
                }
            }
        }
        if (white) {
            const auto* values=static_cast<const uint16_t*>(map.pData);
            ok &= values[12]!=values[16]; // distinct colors within one 8-bit code
        }
        ctx->Unmap(staging.Get(),0);
        if (!ok) return 1;
        std::cout<<"PASS DXGI_FORMAT="<<desc.Format<<" whiteScale="<<white<<" swatches=6\n";
    }
    return 0;
} catch(const std::exception& e) {
    std::cerr<<e.what()<<'\n'; return 1;
}
