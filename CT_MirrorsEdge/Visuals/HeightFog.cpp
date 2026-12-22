#include "HeightFog.h"
#include "GreenPlane.h"
#include "Weather.h"
#include "D3DStateBackup.h"
#include "../Util/Util.h"
#include "../Util/GameState.h"
#include "HeightFogVs.h"
#include "HeightFogPs.h"

#include <DirectXMath.h>
#include <algorithm>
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
    XMFLOAT4 Depth;
    XMFLOAT4 Projection;
    XMFLOAT4 Screen;
    XMFLOAT4 Fog1, Fog2;
    XMFLOAT4 Color;
    XMFLOAT4 Sun, SunColor;
  };

  // Past this view depth (m), and for the sky: the fog's rays end here
  const float SkyViewDepth = 1000000.f;

  std::mutex g_Mutex;
  heightfog::Params g_Params;
  bool g_On = false;
  unsigned long long g_SetTick = 0;
  unsigned g_PresentsSinceSet = 0;   // Applies since the last Set with a fog (counted to FreshPresents)

  bool g_Made = false, g_Failed = false, g_Logged = false;
  heightfog::Drawn g_Drawn;
  bool g_DrawnOn = false;
  ComPtr<ID3D11VertexShader> g_Vs;
  ComPtr<ID3D11PixelShader> g_Ps;
  ComPtr<ID3D11Buffer> g_Constants;
  ComPtr<ID3D11RasterizerState> g_Rasterizer;
  ComPtr<ID3D11BlendState> g_Blend;
  ComPtr<ID3D11DepthStencilState> g_Depth;
  D3DStateBackup g_Backup;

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

    D3D11_RASTERIZER_DESC rasterizer{};
    rasterizer.FillMode = D3D11_FILL_SOLID;
    rasterizer.CullMode = D3D11_CULL_NONE;
    rasterizer.DepthClipEnable = TRUE;

    // frame x what's let through (the pixel's alpha) + the fog's color; the frame's alpha left alone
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
    depth.StencilEnable = FALSE;

    HRESULT hr = pDevice->CreateVertexShader(g_HeightFogVs, sizeof(g_HeightFogVs), nullptr, g_Vs.GetAddressOf());
    if (SUCCEEDED(hr)) hr = pDevice->CreatePixelShader(g_HeightFogPs, sizeof(g_HeightFogPs), nullptr, g_Ps.GetAddressOf());
    if (SUCCEEDED(hr)) hr = pDevice->CreateBuffer(&constants, nullptr, g_Constants.GetAddressOf());
    if (SUCCEEDED(hr)) hr = pDevice->CreateRasterizerState(&rasterizer, g_Rasterizer.GetAddressOf());
    if (SUCCEEDED(hr)) hr = pDevice->CreateBlendState(&blend, g_Blend.GetAddressOf());
    if (SUCCEEDED(hr)) hr = pDevice->CreateDepthStencilState(&depth, g_Depth.GetAddressOf());
    if (FAILED(hr))
    {
      g_Failed = true;
      util::log::Error("Height fog: its shaders or render states couldn't be made (HRESULT 0x%X), it's not drawn", hr);
      return false;
    }
    g_Made = true;
    return true;
  }

  XMVECTOR Row(float const* m, int r)
  {
    return XMVectorSet(m[r * 4], m[r * 4 + 1], m[r * 4 + 2], 0.f);
  }

  // The world offset per metre of view depth at a point on the screen (NDC), through the projection's inverse at the
  // depth of a point ref metres ahead (false: no projection to undo)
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
}

void heightfog::Set(Params const* params)
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  g_On = params != nullptr;
  if (params)
  {
    g_Params = *params;
    g_SetTick = GetTickCount64();
    g_PresentsSinceSet = 0;
  }
}

bool heightfog::LastDrawn(Drawn& out)
{
  if (g_DrawnOn)
    out = g_Drawn;
  return g_DrawnOn;
}

void heightfog::Apply(IDXGISwapChain* pSwapChain, ID3D11Device* pDevice, ID3D11DeviceContext* pContext)
{
  g_DrawnOn = false;
  if (!pSwapChain || !pDevice || !pContext)
    return;
  Params p;
  bool on = false;
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    on = g_On && (g_PresentsSinceSet < FreshPresents || GetTickCount64() - g_SetTick <= FreshMs);
    if (g_PresentsSinceSet < FreshPresents)
      ++g_PresentsSinceSet;
    p = g_Params;
  }
  // (none over the game's loading screen, its pause menu or map, as the wet look; none after its shaders failed)
  on = on && !g_Failed && !gamestate::Loading() && !gamestate::Paused();
  greenplane::WantDepth(on, greenplane::WantHeightFog);
  greenplane::FrameDepth frame;
  if (!on || !greenplane::TakeFrameDepth(pSwapChain, pDevice, pContext, frame))
    return;
  if (g_Failed || (!g_Made && !Make(pDevice)))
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

  ComPtr<ID3D11Texture2D> pBack;
  if (FAILED(pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)pBack.GetAddressOf())) || !pBack)
    return;
  D3D11_TEXTURE2D_DESC back{};
  pBack->GetDesc(&back);
  if (back.SampleDesc.Count != 1 || !back.Width || !back.Height)
    return;
  ComPtr<ID3D11RenderTargetView> pTarget;
  D3D11_RENDER_TARGET_VIEW_DESC targetDesc{};
  targetDesc.Format = TargetFormat(back.Format);
  targetDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
  if (FAILED(pDevice->CreateRenderTargetView(pBack.Get(), targetDesc.Format != back.Format ? &targetDesc : nullptr,
      pTarget.GetAddressOf())))
    return;

  // The game's sun (the glow round it only where it's known)
  weather::FogParams game = weather::GetFog();
  float sun[3] = { game.SunDir[0], game.SunDir[1], game.SunDir[2] };
  float sunLength = std::sqrt(sun[0] * sun[0] + sun[1] * sun[1] + sun[2] * sun[2]);
  bool sunKnown = game.SunKnown && std::fabs(sunLength - 1.f) < 0.01f;

  D3D11_MAPPED_SUBRESOURCE mapped;
  if (FAILED(pContext->Map(g_Constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    return;
  Constants* c = (Constants*)mapped.pData;
  XMStoreFloat4(&c->RayMiddle, middle);
  XMStoreFloat4(&c->RayX, right - middle);
  XMStoreFloat4(&c->RayY, up - middle);
  c->Depth = XMFLOAT4(frame.Scale[0], frame.Scale[1], frame.Reversed ? 1.f : 0.f, frame.SkyDepth);
  c->Projection = XMFLOAT4(projection[10], projection[11], projection[14], projection[15]);
  c->Screen = XMFLOAT4(1.f / (float)back.Width, 1.f / (float)back.Height, t[13], SkyViewDepth);
  // (Unreal's density and falloff are per 1000 cm: / 10 a metre)
  c->Fog1 = XMFLOAT4(p.Density * 0.1f, p.Falloff * 0.1f, p.Height, 1.f - (std::max)(0.f, (std::min)(1.f, p.MaxOpacity)));
  c->Fog2 = XMFLOAT4(p.Density2 * 0.1f, p.Falloff2 * 0.1f, p.Height + p.Height2, (std::max)(0.f, p.Start));
  c->Color = XMFLOAT4(p.Color[0], p.Color[1], p.Color[2], (std::max)(0.f, p.Cutoff));
  c->Sun = XMFLOAT4(sun[0], sun[1], sun[2], sunKnown ? p.SunExponent : 0.f);
  c->SunColor = XMFLOAT4(p.SunColor[0], p.SunColor[1], p.SunColor[2], (std::max)(0.f, p.SunStart));
  Drawn drawn;
  auto put = [](float* to, XMFLOAT4 const& v) { to[0] = v.x; to[1] = v.y; to[2] = v.z; to[3] = v.w; };
  put(drawn.Fog1, c->Fog1);
  put(drawn.Fog2, c->Fog2);
  put(drawn.Color, c->Color);
  put(drawn.Sun, c->Sun);
  put(drawn.SunColor, c->SunColor);
  drawn.CameraHeight = c->Screen.z;
  pContext->Unmap(g_Constants.Get(), 0);

  g_Backup.Save(pContext);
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
  pContext->PSSetShaderResources(0, 1, &frame.View);
  pContext->Draw(3, 0);
  ID3D11ShaderResourceView* none = nullptr;
  pContext->PSSetShaderResources(0, 1, &none);
  g_Backup.Restore(pContext);
  g_Drawn = drawn;
  g_DrawnOn = true;
  if (!g_Logged)
  {
    g_Logged = true;
    util::log::Write("Height fog: drawn (the game's sun %s)", sunKnown ? "known" : "not known: no glow round it");
  }
}
