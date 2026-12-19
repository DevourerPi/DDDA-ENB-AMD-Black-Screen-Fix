#pragma once

#include "bridge/common.h"
#include "bridge/logger.h"

#include <d3d11_1.h>
#include <d3dcompiler.h>

namespace bridge {

struct FullscreenShaderPipeline {
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11RasterizerState> rasterizer;
    ComPtr<ID3D11BlendState> blend;
    ComPtr<ID3D11DepthStencilState> depthStencil;

    HRESULT Initialize(ID3D11Device* device) {
        Shutdown();
        if (!device) {
            return E_INVALIDARG;
        }

        static constexpr const char kShaderSrc[] = R"(
struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint vid : SV_VertexID) {
    VSOut o;
    float2 grid = float2((vid << 1) & 2, vid & 2);
    o.pos = float4(grid * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
    o.uv  = grid;
    return o;
}

Texture2D g_tex : register(t0);
SamplerState g_samp : register(s0);

float4 PSMain(VSOut input) : SV_TARGET {
    return float4(g_tex.Sample(g_samp, input.uv).rgb, 1.0f);
}
)";

        ComPtr<ID3DBlob> vsBlob;
        ComPtr<ID3DBlob> psBlob;
        ComPtr<ID3DBlob> errBlob;

        HRESULT hr = D3DCompile(
            kShaderSrc,
            sizeof(kShaderSrc) - 1,
            "fullscreen_shader.hlsl",
            nullptr,
            nullptr,
            "VSMain",
            "vs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3,
            0,
            &vsBlob,
            &errBlob);
        if (FAILED(hr)) {
            if (errBlob) {
                Logger::Error("D3DCompile(VSMain) error: %s",
                              static_cast<const char*>(errBlob->GetBufferPointer()));
            }
            HR_LOG(hr, "D3DCompile(VSMain)");
            return hr;
        }

        errBlob.Reset();
        hr = D3DCompile(
            kShaderSrc,
            sizeof(kShaderSrc) - 1,
            "fullscreen_shader.hlsl",
            nullptr,
            nullptr,
            "PSMain",
            "ps_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3,
            0,
            &psBlob,
            &errBlob);
        if (FAILED(hr)) {
            if (errBlob) {
                Logger::Error("D3DCompile(PSMain) error: %s",
                              static_cast<const char*>(errBlob->GetBufferPointer()));
            }
            HR_LOG(hr, "D3DCompile(PSMain)");
            return hr;
        }

        hr = device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs);
        if (FAILED(hr)) {
            HR_LOG(hr, "ID3D11Device::CreateVertexShader");
            return hr;
        }

        hr = device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps);
        if (FAILED(hr)) {
            HR_LOG(hr, "ID3D11Device::CreatePixelShader");
            return hr;
        }

        D3D11_SAMPLER_DESC sampDesc{};
        sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sampDesc.MinLOD = 0.0f;
        sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
        hr = device->CreateSamplerState(&sampDesc, &sampler);
        if (FAILED(hr)) {
            HR_LOG(hr, "ID3D11Device::CreateSamplerState");
            return hr;
        }

        D3D11_RASTERIZER_DESC rastDesc{};
        rastDesc.FillMode = D3D11_FILL_SOLID;
        rastDesc.CullMode = D3D11_CULL_NONE;
        rastDesc.DepthClipEnable = FALSE;
        hr = device->CreateRasterizerState(&rastDesc, &rasterizer);
        if (FAILED(hr)) {
            HR_LOG(hr, "ID3D11Device::CreateRasterizerState");
            return hr;
        }

        D3D11_BLEND_DESC blendDesc{};
        blendDesc.RenderTarget[0].BlendEnable = FALSE;
        blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        hr = device->CreateBlendState(&blendDesc, &blend);
        if (FAILED(hr)) {
            HR_LOG(hr, "ID3D11Device::CreateBlendState");
            return hr;
        }

        D3D11_DEPTH_STENCIL_DESC dsDesc{};
        dsDesc.DepthEnable = FALSE;
        dsDesc.StencilEnable = FALSE;
        hr = device->CreateDepthStencilState(&dsDesc, &depthStencil);
        if (FAILED(hr)) {
            HR_LOG(hr, "ID3D11Device::CreateDepthStencilState");
            return hr;
        }

        return S_OK;
    }

    void Shutdown() noexcept {
        depthStencil.Reset();
        blend.Reset();
        rasterizer.Reset();
        sampler.Reset();
        ps.Reset();
        vs.Reset();
    }
};

} // namespace bridge
