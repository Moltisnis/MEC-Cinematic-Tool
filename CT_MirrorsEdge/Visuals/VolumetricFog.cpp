#include "VolumetricFog.h"
#include "VolumetricFogGame.h"
#include "GreenPlane.h"
#include "Weather.h"
#include "D3DStateBackup.h"
#include "../Util/Util.h"
#include "../Util/GameState.h"
#include "VolumetricFogLightCs.h"
#include "VolumetricFogIntegrateCs.h"
#include "VolumetricFogVs.h"
#include "VolumetricFogPs.h"

#include <DirectXMath.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;
using namespace DirectX;

namespace
{
  struct Constants
  {
    XMFLOAT4 RayMiddle, RayX, RayY;
    XMFLOAT4 Camera, Grid, Range;
    XMFLOAT4 Fog1, Fog2;
    XMFLOAT4 Ambient, Albedo, Emissive;
    XMFLOAT4 Sun, SunLight;
    XMFLOAT4 CascadeMin[3];
    XMFLOAT4 Lamps;
    XMFLOAT4 Depth, Projection, Screen;
  };

  // The grid: cells of about this many pixels across, this many slices, closer together near the camera (2^k - 1)
  const UINT CellPixels = 16, Slices = 64;
  const float SliceSpread = 5.f;
  const float SkyViewDepth = 1000000.f;
  const float LampEdgeTexels = 2.f;

  std::mutex g_Mutex;
  heightfog::Params g_Fog;
  volfog::Settings g_Settings;
  bool g_On = false;
  unsigned long long g_SetTick = 0;

  bool g_Made = false, g_Failed = false, g_Logged = false, g_LampsLogged = false;
  std::atomic<bool> g_CanDraw{ true };
  ComPtr<ID3D11ComputeShader> g_LightCs, g_IntegrateCs;
  ComPtr<ID3D11VertexShader> g_Vs;
  ComPtr<ID3D11PixelShader> g_Ps;
  ComPtr<ID3D11Buffer> g_Constants;
  ComPtr<ID3D11SamplerState> g_Sampler;
  ComPtr<ID3D11RasterizerState> g_Rasterizer;
  ComPtr<ID3D11BlendState> g_Blend;
  ComPtr<ID3D11DepthStencilState> g_Depth;
  D3DStateBackup g_Backup;
  // The grid's cells and their sums (rebuilt when the frame's size changes)
  UINT g_GridX = 0, g_GridY = 0;
  UINT g_FailedX = 0, g_FailedY = 0;   // the size its grid last couldn't be made at (not tried again till it changes)
  ComPtr<ID3D11UnorderedAccessView> g_CellsUav, g_SummedUav;
  ComPtr<ID3D11ShaderResourceView> g_CellsSrv, g_SummedSrv;
  void* g_ViewVtable = nullptr;   // a 3D texture's shader view's, ours: the game's views must have it too
  volfog::Drawn g_Drawn;
  bool g_DrawnNow = false;

  DXGI_FORMAT TargetFormat(DXGI_FORMAT format)
  {
    switch (format)
    {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_B8G8R8X8_TYPELESS: return DXGI_FORMAT_B8G8R8X8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default: return format;
    }
  }

  bool Make(ID3D11Device* pDevice)
  {
    D3D11_BUFFER_DESC constants{};
    constants.ByteWidth = sizeof(Constants);
    constants.Usage = D3D11_USAGE_DYNAMIC;
    constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    constants.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;

    D3D11_RASTERIZER_DESC rasterizer{};
    rasterizer.FillMode = D3D11_FILL_SOLID;
    rasterizer.CullMode = D3D11_CULL_NONE;
    rasterizer.DepthClipEnable = TRUE;

    // frame x what's let through (the pixel's alpha) + what the fog adds; the frame's alpha left alone
    D3D11_BLEND_DESC blend{};
    blend.RenderTarget[0].BlendEnable = TRUE;
    blend.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    blend.RenderTarget[0].DestBlend = D3D11_BLEND_SRC_ALPHA;
    blend.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    blend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN |
      D3D11_COLOR_WRITE_ENABLE_BLUE;

    D3D11_DEPTH_STENCIL_DESC depth{};
    depth.DepthEnable = FALSE;
    depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    depth.DepthFunc = D3D11_COMPARISON_ALWAYS;

    HRESULT hr = pDevice->CreateComputeShader(g_VolumetricFogLightCs, sizeof(g_VolumetricFogLightCs), nullptr,
      g_LightCs.GetAddressOf());
    if (SUCCEEDED(hr)) hr = pDevice->CreateComputeShader(g_VolumetricFogIntegrateCs, sizeof(g_VolumetricFogIntegrateCs),
      nullptr, g_IntegrateCs.GetAddressOf());
    if (SUCCEEDED(hr)) hr = pDevice->CreateVertexShader(g_VolumetricFogVs, sizeof(g_VolumetricFogVs), nullptr,
      g_Vs.GetAddressOf());
    if (SUCCEEDED(hr)) hr = pDevice->CreatePixelShader(g_VolumetricFogPs, sizeof(g_VolumetricFogPs), nullptr,
      g_Ps.GetAddressOf());
    if (SUCCEEDED(hr)) hr = pDevice->CreateBuffer(&constants, nullptr, g_Constants.GetAddressOf());
    if (SUCCEEDED(hr)) hr = pDevice->CreateSamplerState(&sampler, g_Sampler.GetAddressOf());
    if (SUCCEEDED(hr)) hr = pDevice->CreateRasterizerState(&rasterizer, g_Rasterizer.GetAddressOf());
    if (SUCCEEDED(hr)) hr = pDevice->CreateBlendState(&blend, g_Blend.GetAddressOf());
    if (SUCCEEDED(hr)) hr = pDevice->CreateDepthStencilState(&depth, g_Depth.GetAddressOf());
    if (FAILED(hr))
    {
      g_Failed = true;
      util::log::Error("Volumetric fog: its shaders or render states couldn't be made (HRESULT 0x%X), it's not drawn", hr);
      return false;
    }
    g_Made = true;
    return true;
  }

  // The grid's two volumes for a frame of this size
  bool MakeGrid(ID3D11Device* pDevice, UINT width, UINT height)
  {
    UINT x = (width + CellPixels - 1) / CellPixels, y = (height + CellPixels - 1) / CellPixels;
    if (x == g_GridX && y == g_GridY && g_CellsUav)
      return true;
    if (x == g_FailedX && y == g_FailedY)
      return false;
    g_CellsUav.Reset(); g_SummedUav.Reset(); g_CellsSrv.Reset(); g_SummedSrv.Reset();
    g_GridX = g_GridY = 0;
    D3D11_TEXTURE3D_DESC desc{};
    desc.Width = x;
    desc.Height = y;
    desc.Depth = Slices;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;   // (the cells' density needs full floats)
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    ComPtr<ID3D11Texture3D> cells, summed;
    HRESULT hr = pDevice->CreateTexture3D(&desc, nullptr, cells.GetAddressOf());
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (SUCCEEDED(hr)) hr = pDevice->CreateTexture3D(&desc, nullptr, summed.GetAddressOf());
    if (SUCCEEDED(hr)) hr = pDevice->CreateUnorderedAccessView(cells.Get(), nullptr, g_CellsUav.GetAddressOf());
    if (SUCCEEDED(hr)) hr = pDevice->CreateUnorderedAccessView(summed.Get(), nullptr, g_SummedUav.GetAddressOf());
    if (SUCCEEDED(hr)) hr = pDevice->CreateShaderResourceView(cells.Get(), nullptr, g_CellsSrv.GetAddressOf());
    if (SUCCEEDED(hr)) hr = pDevice->CreateShaderResourceView(summed.Get(), nullptr, g_SummedSrv.GetAddressOf());
    if (FAILED(hr))
    {
      g_CellsUav.Reset(); g_SummedUav.Reset(); g_CellsSrv.Reset(); g_SummedSrv.Reset();
      g_FailedX = x;
      g_FailedY = y;
      util::log::Error("Volumetric fog: its grid (%u x %u x %u) couldn't be made (HRESULT 0x%X)", x, y, Slices, hr);
      return false;
    }
    g_FailedX = g_FailedY = 0;
    g_ViewVtable = *(void**)g_SummedSrv.Get();
    g_GridX = x;
    g_GridY = y;
    return true;
  }

  XMVECTOR Row(float const* m, int r)
  {
    return XMVectorSet(m[r * 4], m[r * 4 + 1], m[r * 4 + 2], 0.f);
  }

  // The world offset per metre of view depth at a point on the screen (NDC), as HeightFog.cpp's
  bool RayAt(XMMATRIX const& inverse, float const* t, float x, float y, float ref, XMVECTOR& out)
  {
    XMVECTOR v = XMVector4Transform(XMVectorSet(x, y, ref, 1.f), inverse);
    float w = XMVectorGetW(v);
    if (!(std::fabs(w) > 1e-12f))
      return false;
    v = XMVectorScale(v, 1.f / w);
    float z = XMVectorGetZ(v);
    if (!(z < -1e-6f))
      return false;
    v = XMVectorScale(v, -1.f / z);
    out = XMVectorScale(Row(t, 0), XMVectorGetX(v)) + XMVectorScale(Row(t, 1), XMVectorGetY(v)) +
      XMVectorScale(Row(t, 2), XMVectorGetZ(v));
    return true;
  }

  float Clamped(float v, float lo, float hi)
  {
    return std::isfinite(v) ? (std::max)(lo, (std::min)(hi, v)) : lo;
  }

  // The compute stage's slots this pass uses, put back after it
  struct ComputeBackup
  {
    ID3D11ComputeShader* Shader = nullptr;
    ID3D11ClassInstance* Instances[256] = {};
    UINT InstanceCount = 256;
    ID3D11Buffer* Constants = nullptr;
    ID3D11SamplerState* Sampler = nullptr;
    ID3D11ShaderResourceView* Views[9] = {};
    ID3D11UnorderedAccessView* Uavs[D3D11_PS_CS_UAV_REGISTER_COUNT] = {};
    ID3D11ShaderResourceView* PsView1 = nullptr;
    void Save(ID3D11DeviceContext* c)
    {
      InstanceCount = 256;
      c->CSGetShader(&Shader, Instances, &InstanceCount);
      c->CSGetConstantBuffers(0, 1, &Constants);
      c->CSGetSamplers(0, 1, &Sampler);
      c->CSGetShaderResources(0, 9, Views);
      c->CSGetUnorderedAccessViews(0, D3D11_PS_CS_UAV_REGISTER_COUNT, Uavs);
      c->PSGetShaderResources(1, 1, &PsView1);
    }
    void Restore(ID3D11DeviceContext* c)
    {
      c->CSSetShader(Shader, Instances, InstanceCount);
      c->CSSetConstantBuffers(0, 1, &Constants);
      c->CSSetSamplers(0, 1, &Sampler);
      c->CSSetShaderResources(0, 9, Views);
      UINT keep[D3D11_PS_CS_UAV_REGISTER_COUNT];
      for (UINT& k : keep)
        k = (UINT)-1;
      c->CSSetUnorderedAccessViews(0, D3D11_PS_CS_UAV_REGISTER_COUNT, Uavs, keep);
      c->PSSetShaderResources(1, 1, &PsView1);
      auto release = [](IUnknown* p) { if (p) p->Release(); };
      release(Shader);
      for (UINT i = 0; i < InstanceCount; ++i)
        release(Instances[i]);
      release(Constants);
      release(Sampler);
      for (auto* v : Views)
        release(v);
      for (auto* u : Uavs)
        release(u);
      release(PsView1);
    }
  };
}

void volfog::Set(heightfog::Params const* fog, Settings const* settings)
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  g_On = fog && settings;
  if (g_On)
  {
    g_Fog = *fog;
    g_Settings = *settings;
    g_SetTick = GetTickCount64();
  }
}

bool volfog::CanDraw()
{
  return g_CanDraw;
}

void volfog::Shutdown()
{
  g_DrawnNow = false;
  game::SwitchVolume(false);
}

bool volfog::LastDrawn(Drawn& out)
{
  if (!g_DrawnNow)
    return false;
  out = g_Drawn;
  return true;
}

void volfog::Apply(IDXGISwapChain* pSwapChain, ID3D11Device* pDevice, ID3D11DeviceContext* pContext)
{
  g_DrawnNow = false;
  if (!pSwapChain || !pDevice || !pContext)
    return;
  heightfog::Params p;
  Settings s;
  bool on = false, held = false;
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    unsigned long long age = GetTickCount64() - g_SetTick;
    on = g_On && age <= FreshMs;
    held = g_On && age <= SwitchHoldMs;
    p = g_Fog;
    s = g_Settings;
  }
  float start = (std::max)(0.f, Clamped(p.Start, 0.f, 1e7f));
  float farEnd = Clamped(s.ViewDistance, 0.f, 1e6f);
  if (p.Cutoff > 0.f)
    farEnd = (std::min)(farEnd, p.Cutoff);

  // Whether it can draw: a range, a single-sampled frame, its shaders and its grid for the frame's size
  bool drawable = held && !g_Failed && farEnd > start + 0.01f;
  ComPtr<ID3D11Texture2D> pBack;
  D3D11_TEXTURE2D_DESC back{};
  if (drawable)
  {
    if (SUCCEEDED(pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)pBack.GetAddressOf())) && pBack)
      pBack->GetDesc(&back);
    drawable = pBack && back.SampleDesc.Count == 1 && back.Width && back.Height && (g_Made || Make(pDevice)) &&
      MakeGrid(pDevice, back.Width, back.Height);
    g_CanDraw = drawable;
  }
  // The game's light volume while the lamps light the fog it draws (kept through slow frames, its pause menu and
  // loads: switching makes the game build its renderer's parts again)
  game::SwitchVolume(drawable && s.LampScattering > 0.f);
  // (the depth is the height fog's: it's on whenever this is)
  if (!on || !drawable || gamestate::Loading() || gamestate::Paused())
    return;
  greenplane::FrameDepth frame;
  if (!greenplane::TakeFrameDepth(pSwapChain, pDevice, pContext, frame))
    return;

  // Its rays: the screen's middle and its change across and up
  float const* t = frame.Transform;
  float const* projection = frame.Projection;
  XMMATRIX inverse = XMMatrixInverse(nullptr, XMLoadFloat4x4((XMFLOAT4X4 const*)projection));
  float w1 = -projection[11] + projection[15];
  if (!(std::fabs(w1) > 1e-12f))
    return;
  float ref = (-projection[10] + projection[14]) / w1;
  XMVECTOR middle, right, up;
  if (!RayAt(inverse, t, 0.f, 0.f, ref, middle) || !RayAt(inverse, t, 1.f, 0.f, ref, right) ||
    !RayAt(inverse, t, 0.f, 1.f, ref, up))
    return;

  ComPtr<ID3D11RenderTargetView> pTarget;
  D3D11_RENDER_TARGET_VIEW_DESC targetDesc{};
  targetDesc.Format = TargetFormat(back.Format);
  targetDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
  if (FAILED(pDevice->CreateRenderTargetView(pBack.Get(), targetDesc.Format != back.Format ? &targetDesc : nullptr,
      pTarget.GetAddressOf())))
    return;

  // The game's light: its exposure, the sun, the lamps' volume (its views held till drawn)
  game::Light light{};
  bool lightKnown = game::Read(light, s.LampScattering > 0.f ? g_ViewVtable : nullptr);
  weather::FogParams sky = weather::GetFog();
  float sunLength = std::sqrt(sky.SunDir[0] * sky.SunDir[0] + sky.SunDir[1] * sky.SunDir[1] + sky.SunDir[2] * sky.SunDir[2]);
  bool sunOn = lightKnown && sky.SunKnown && std::fabs(sunLength - 1.f) < 0.01f && s.SunScattering > 0.f;
  bool lampsOn = lightKnown && light.Volume;
  ID3D11ShaderResourceView** lampViews = light.Views;
  float exposure = light.Exposure;
  if (lampsOn && !g_LampsLogged)
  {
    g_LampsLogged = true;
    util::log::Write("Volumetric fog: lit by the game's light volume (%u cubed, cascades %.0f, %.0f, %.0f m; exposure %.3g)",
      light.Resolution, light.Size[0], light.Size[1], light.Size[2], exposure);
  }

  D3D11_MAPPED_SUBRESOURCE mapped;
  if (FAILED(pContext->Map(g_Constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
  {
    for (int i = 0; i < 9; ++i)
      if (lampViews[i]) lampViews[i]->Release();
    return;
  }
  Constants* c = (Constants*)mapped.pData;
  float spread = std::exp2(SliceSpread) - 1.f;
  float extinction = Clamped(s.ExtinctionScale, 0.f, 1000.f);
  float g = Clamped(s.Distribution, -0.9f, 0.9f);
  XMStoreFloat4(&c->RayMiddle, middle);
  XMStoreFloat4(&c->RayX, right - middle);
  XMStoreFloat4(&c->RayY, up - middle);
  c->Camera = XMFLOAT4(t[12], t[13], t[14], SliceSpread);
  c->Grid = XMFLOAT4((float)g_GridX, (float)g_GridY, (float)Slices, 1.f / (float)Slices);
  float least = 1.f - Clamped(p.MaxOpacity, 0.f, 1.f);
  c->Range = XMFLOAT4(start, farEnd, least, spread);
  // (Unreal's density and falloff are per 1000 cm: / 10 a metre, as the height fog)
  c->Fog1 = XMFLOAT4(p.Density * 0.1f * extinction, p.Falloff * 0.1f, p.Height, (std::max)(0.f, p.Cutoff));
  c->Fog2 = XMFLOAT4(p.Density2 * 0.1f * extinction, p.Falloff2 * 0.1f, p.Height + p.Height2, 0.f);
  float ambient = Clamped(s.AmbientScattering, 0.f, 100.f);
  c->Ambient = XMFLOAT4(p.Color[0] * ambient, p.Color[1] * ambient, p.Color[2] * ambient, g);
  c->Albedo = XMFLOAT4(Clamped(s.Albedo[0], 0.f, 1.f), Clamped(s.Albedo[1], 0.f, 1.f), Clamped(s.Albedo[2], 0.f, 1.f),
    lampsOn ? exposure * Clamped(s.LampScattering, 0.f, 1000.f) : 0.f);
  c->Emissive = XMFLOAT4(Clamped(s.Emissive[0], 0.f, 1000.f), Clamped(s.Emissive[1], 0.f, 1000.f),
    Clamped(s.Emissive[2], 0.f, 1000.f), 0.f);
  c->Sun = XMFLOAT4(sky.SunDir[0], sky.SunDir[1], sky.SunDir[2], sunOn ? 1.f : 0.f);
  float sunScale = sunOn ? exposure * Clamped(s.SunScattering, 0.f, 1000.f) : 0.f;
  c->SunLight = XMFLOAT4(light.Sun[0] * sunScale, light.Sun[1] * sunScale, light.Sun[2] * sunScale, 0.f);
  for (int i = 0; i < 3; ++i)
    c->CascadeMin[i] = XMFLOAT4(light.Corner[i][0], light.Corner[i][1], light.Corner[i][2],
      lampsOn ? 1.f / light.Size[i] : 0.f);
  c->Lamps = XMFLOAT4(lampsOn ? 3.f : 0.f, (float)light.Resolution, LampEdgeTexels, 0.f);
  c->Depth = XMFLOAT4(frame.Scale[0], frame.Scale[1], frame.Reversed ? 1.f : 0.f, frame.SkyDepth);
  c->Projection = XMFLOAT4(projection[10], projection[11], projection[14], projection[15]);
  c->Screen = XMFLOAT4(1.f / (float)back.Width, 1.f / (float)back.Height, 0.f, SkyViewDepth);
  pContext->Unmap(g_Constants.Get(), 0);

  ComputeBackup compute;
  compute.Save(pContext);
  g_Backup.Save(pContext);
  ID3D11ShaderResourceView* noViews[9] = {};
  UINT keep = (UINT)-1;
  // The cells' light and density
  pContext->CSSetShader(g_LightCs.Get(), nullptr, 0);
  pContext->CSSetConstantBuffers(0, 1, g_Constants.GetAddressOf());
  pContext->CSSetSamplers(0, 1, g_Sampler.GetAddressOf());
  pContext->CSSetShaderResources(0, 9, lampViews);
  pContext->CSSetUnorderedAccessViews(0, 1, g_CellsUav.GetAddressOf(), &keep);
  pContext->Dispatch((g_GridX + 3) / 4, (g_GridY + 3) / 4, Slices / 4);
  // Summed along each ray
  ID3D11UnorderedAccessView* noUav = nullptr;
  pContext->CSSetUnorderedAccessViews(0, 1, &noUav, &keep);
  pContext->CSSetShaderResources(0, 9, noViews);
  pContext->CSSetShader(g_IntegrateCs.Get(), nullptr, 0);
  pContext->CSSetShaderResources(0, 1, g_CellsSrv.GetAddressOf());
  pContext->CSSetUnorderedAccessViews(0, 1, g_SummedUav.GetAddressOf(), &keep);
  pContext->Dispatch((g_GridX + 7) / 8, (g_GridY + 7) / 8, 1);
  pContext->CSSetUnorderedAccessViews(0, 1, &noUav, &keep);
  pContext->CSSetShaderResources(0, 1, noViews);
  for (int i = 0; i < 9; ++i)
    if (lampViews[i]) lampViews[i]->Release();

  // Over the frame
  D3D11_VIEWPORT viewport{ 0.f, 0.f, (float)back.Width, (float)back.Height, 0.f, 1.f };
  ID3D11Buffer* noBuffer = nullptr;
  UINT zero = 0;
  const float blendFactor[4] = { 0.f, 0.f, 0.f, 0.f };
  pContext->OMSetRenderTargets(1, pTarget.GetAddressOf(), nullptr);
  pContext->RSSetViewports(1, &viewport);
  pContext->RSSetState(g_Rasterizer.Get());
  pContext->OMSetBlendState(g_Blend.Get(), blendFactor, 0xFFFFFFFF);
  pContext->OMSetDepthStencilState(g_Depth.Get(), 0);
  pContext->IASetInputLayout(nullptr);
  pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  pContext->IASetVertexBuffers(0, 1, &noBuffer, &zero, &zero);
  pContext->IASetIndexBuffer(nullptr, DXGI_FORMAT_R16_UINT, 0);
  pContext->VSSetShader(g_Vs.Get(), nullptr, 0);
  pContext->VSSetConstantBuffers(0, 1, g_Constants.GetAddressOf());
  pContext->GSSetShader(nullptr, nullptr, 0);
  pContext->HSSetShader(nullptr, nullptr, 0);
  pContext->DSSetShader(nullptr, nullptr, 0);
  pContext->PSSetShader(g_Ps.Get(), nullptr, 0);
  pContext->PSSetConstantBuffers(0, 1, g_Constants.GetAddressOf());
  pContext->PSSetSamplers(0, 1, g_Sampler.GetAddressOf());
  ID3D11ShaderResourceView* psViews[2] = { frame.View, g_SummedSrv.Get() };
  pContext->PSSetShaderResources(0, 2, psViews);
  pContext->Draw(3, 0);
  pContext->PSSetShaderResources(0, 2, noViews);
  g_Backup.Restore(pContext);
  compute.Restore(pContext);
  g_Drawn.Summed = g_SummedSrv.Get();
  g_Drawn.Range[0] = start;
  g_Drawn.Range[1] = farEnd;
  g_Drawn.Range[2] = least;
  g_Drawn.Range[3] = spread;
  g_Drawn.Grid[0] = SliceSpread;
  g_Drawn.Grid[1] = (float)Slices;
  g_Drawn.Grid[2] = 1.f / (float)Slices;
  g_Drawn.Grid[3] = (std::max)(0.f, p.Cutoff);
  g_DrawnNow = true;
  if (!g_Logged)
  {
    g_Logged = true;
    util::log::Write("Volumetric fog: drawn (%u x %u x %u cells, %.1f to %.1f m; the sun %s, the game's lamps %s)",
      g_GridX, g_GridY, Slices, start, farEnd, sunOn ? "lights it" : "not known or off",
      lampsOn ? "light it" : "not there yet or off");
  }
}
