#include "hdr_capture.h"

#include <d3dcompiler.h>
#include <dxgi1_6.h>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "../windows_thread_dpi.h"
#include "hdr_tone_map_math.h"

namespace crossdesk {
using Microsoft::WRL::ComPtr;

namespace {

float ReadSdrWhiteScale(const wchar_t* device_name) {
  for (int attempt = 0; attempt < 3; ++attempt) {
    UINT32 path_count = 0, mode_count = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count,
                                    &mode_count) != ERROR_SUCCESS) break;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths((std::max)(path_count, 1u));
    std::vector<DISPLAYCONFIG_MODE_INFO> modes((std::max)(mode_count, 1u));
    const LONG result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count,
                                           paths.data(), &mode_count,
                                           modes.data(), nullptr);
    if (result == ERROR_INSUFFICIENT_BUFFER) continue;
    if (result != ERROR_SUCCESS) break;
    for (UINT32 i = 0; i < path_count; ++i) {
      const auto& path = paths[i];
      if (!path.targetInfo.targetAvailable) continue;
      DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
      name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name),
                     path.sourceInfo.adapterId, path.sourceInfo.id};
      if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS ||
          _wcsicmp(name.viewGdiDeviceName, device_name) != 0) continue;

      DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
      white.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL,
                      sizeof(white), path.targetInfo.adapterId,
                      path.targetInfo.id};
      if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS &&
          white.SDRWhiteLevel != 0)
        return static_cast<float>(white.SDRWhiteLevel) / 1000.0f;
    }
    break;
  }
  // Windows typically renders desktop SDR white at about 200 nits in HDR.
  return 200.0f / 80.0f;
}

constexpr char kToneMapShader[] = R"hlsl(
Texture2D<float4> hdrFrame : register(t0);
cbuffer CaptureConstants : register(b0) {
  float inverseWhite;
};

float4 FullscreenTriangle(uint vertex : SV_VertexID) : SV_Position {
  return float4(float2((vertex << 1) & 2, vertex & 2) * float2(2, -2)
                    + float2(-1, 1), 0, 1);
}

float SanitizeScRgb(float channel) {
  uint bits = asuint(channel);
  if ((bits & 0x7f800000u) == 0x7f800000u)
    return bits == 0x7f800000u ? 1000.0 : 0.0;
  return channel;
}

// Move an out-of-gamut color toward neutral grey at the same BT.709
// luminance until its lowest channel reaches zero.
float3 CompressToBt709(float3 rgb) {
  float lowest = min(rgb.r, min(rgb.g, rgb.b));
  if (lowest >= 0.0) return rgb;
  float luminance = dot(rgb, float3(0.2126, 0.7152, 0.0722));
  if (luminance <= 0.0) return 0.0;
  float chromaScale = luminance / (luminance - lowest);
  return (rgb - lowest) * chromaScale;
}

float4 MapToSdr(float4 position : SV_Position) : SV_Target {
  float3 src = hdrFrame.Load(int3(int2(position.xy), 0)).rgb;
  float3 rgb = float3(SanitizeScRgb(src.r), SanitizeScRgb(src.g), SanitizeScRgb(src.b));
  rgb = CompressToBt709(rgb) * inverseWhite;
  float peak = max(rgb.r, max(rgb.g, rgb.b));
  // Keep the SDR midtones and reserve a shoulder for HDR highlights. Scale
  // the RGB channels together so a bright color doesn't clip one at a time.
  const float knee = 0.8;
  if (peak > knee) {
    float excess = peak - knee;
    float room = 1.0 - knee;
    rgb *= (knee + room * (excess / (room + excess))) / peak;
  }
  float3 srgb = lerp(12.92 * rgb, 1.055 * pow(rgb, 1.0 / 2.4) - 0.055,
                     step(0.0031308, rgb));
  return float4(srgb, 1);
}
)hlsl";

}  // namespace

float ReadHdrWhiteScale(IDXGIOutput* output) {
  if (!output) return 0;
  ComPtr<IDXGIOutput6> output6;
  DXGI_OUTPUT_DESC1 desc{};
  if (FAILED(output->QueryInterface(IID_PPV_ARGS(output6.GetAddressOf()))) ||
      FAILED(output6->GetDesc1(&desc)) ||
      desc.ColorSpace != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
    return 0;
  return ReadSdrWhiteScale(desc.DeviceName);
}

float ReadHdrWhiteScale(HMONITOR monitor) {
  if (!monitor) return 0;
  ScopedWindowsPhysicalCoordinates physical_coordinates;
  ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) return 0;
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT a = 0; SUCCEEDED(factory->EnumAdapters1(
                       a, adapter.ReleaseAndGetAddressOf())); ++a) {
    ComPtr<IDXGIOutput> output;
    for (UINT o = 0; SUCCEEDED(adapter->EnumOutputs(
                         o, output.ReleaseAndGetAddressOf())); ++o) {
      DXGI_OUTPUT_DESC desc{};
      if (SUCCEEDED(output->GetDesc(&desc)) && desc.AttachedToDesktop &&
          desc.Monitor == monitor) {
        const float white_scale = ReadHdrWhiteScale(output.Get());
        if (white_scale > 0) return white_scale;
      }
    }
  }
  return 0;
}

HRESULT DuplicateDesktopOutput(IDXGIOutput* output, ID3D11Device* device,
                               bool hdr, IDXGIOutputDuplication** duplication) {
  if (hdr) {
    ComPtr<IDXGIOutput5> output5;
    HRESULT hr = output->QueryInterface(IID_PPV_ARGS(output5.GetAddressOf()));
    if (FAILED(hr)) return hr;
    constexpr DXGI_FORMAT formats[] = {DXGI_FORMAT_R16G16B16A16_FLOAT,
                                       DXGI_FORMAT_B8G8R8A8_UNORM};
    ComPtr<IDXGIOutputDuplication> candidate;
    hr = output5->DuplicateOutput1(device, 0, ARRAYSIZE(formats), formats,
                                   candidate.GetAddressOf());
    if (FAILED(hr)) return hr;

    // DXGI may negotiate BGRA8 even on an HDR monitor. Let WGC request FP16
    // before committing to a backend that has already clipped the highlights.
    DXGI_OUTDUPL_DESC desc{};
    candidate->GetDesc(&desc);
    if (desc.ModeDesc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT)
      return DXGI_ERROR_UNSUPPORTED;
    *duplication = candidate.Detach();
    return S_OK;
  }

  ComPtr<IDXGIOutput1> output1;
  const HRESULT result =
      output->QueryInterface(IID_PPV_ARGS(output1.GetAddressOf()));
  return FAILED(result) ? result : output1->DuplicateOutput(device, duplication);
}

HRESULT HdrToneMapper::CreatePipeline(ID3D11Device* device) {
  ComPtr<ID3DBlob> vertex_code, pixel_code;
  HRESULT result = D3DCompile(
      kToneMapShader, sizeof(kToneMapShader) - 1, nullptr, nullptr, nullptr,
      "FullscreenTriangle", "vs_4_0", 0, 0, vertex_code.GetAddressOf(), nullptr);
  if (FAILED(result)) return result;
  result = D3DCompile(kToneMapShader, sizeof(kToneMapShader) - 1,
                      nullptr, nullptr, nullptr, "MapToSdr", "ps_4_0", 0, 0,
                      pixel_code.GetAddressOf(), nullptr);
  if (FAILED(result)) return result;

  ComPtr<ID3D11VertexShader> vertex;
  ComPtr<ID3D11PixelShader> pixel;
  ComPtr<ID3D11Buffer> constants;
  result = device->CreateVertexShader(vertex_code->GetBufferPointer(),
                                      vertex_code->GetBufferSize(), nullptr,
                                      vertex.GetAddressOf());
  if (FAILED(result)) return result;
  result = device->CreatePixelShader(pixel_code->GetBufferPointer(),
                                     pixel_code->GetBufferSize(), nullptr,
                                     pixel.GetAddressOf());
  if (FAILED(result)) return result;
  D3D11_BUFFER_DESC desc{};
  desc.ByteWidth = 4 * sizeof(float);
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  result = device->CreateBuffer(&desc, nullptr, constants.GetAddressOf());
  if (FAILED(result)) return result;
  vertex_shader_ = std::move(vertex);
  pixel_shader_ = std::move(pixel);
  constants_ = std::move(constants);
  return S_OK;
}

HRESULT HdrToneMapper::CreateTextures(ID3D11Device* device, UINT width, UINT height,
                                      bool use_shader) {
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
  desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  desc.Usage = use_shader ? D3D11_USAGE_DEFAULT : D3D11_USAGE_STAGING;
  desc.BindFlags = use_shader ? D3D11_BIND_SHADER_RESOURCE : 0;
  desc.CPUAccessFlags = use_shader ? 0 : D3D11_CPU_ACCESS_READ;

  ComPtr<ID3D11Texture2D> input, output;
  ComPtr<ID3D11ShaderResourceView> input_view;
  ComPtr<ID3D11RenderTargetView> output_view;
  HRESULT result = device->CreateTexture2D(&desc, nullptr, input.GetAddressOf());
  if (FAILED(result)) return result;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.BindFlags = use_shader ? D3D11_BIND_RENDER_TARGET : 0;
  desc.CPUAccessFlags = use_shader ? 0 : D3D11_CPU_ACCESS_WRITE;
  result = device->CreateTexture2D(&desc, nullptr, output.GetAddressOf());
  if (FAILED(result)) return result;
  if (use_shader) {
    result = device->CreateShaderResourceView(input.Get(), nullptr,
                                              input_view.GetAddressOf());
    if (FAILED(result)) return result;
    result = device->CreateRenderTargetView(output.Get(), nullptr,
                                            output_view.GetAddressOf());
    if (FAILED(result)) return result;
  }
  input_ = std::move(input);
  output_ = std::move(output);
  input_view_ = std::move(input_view);
  output_view_ = std::move(output_view);
  width_ = width;
  height_ = height;
  return S_OK;
}

HRESULT HdrToneMapper::Convert(ID3D11DeviceContext* context, ID3D11Texture2D* source,
                               float white_scale) {
  if (!context || !source || !std::isfinite(white_scale) || white_scale <= 0)
    return E_INVALIDARG;
  D3D11_TEXTURE2D_DESC desc{};
  source->GetDesc(&desc);
  if (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT ||
      desc.MipLevels != 1 || desc.ArraySize != 1 || desc.SampleDesc.Count != 1)
    return E_INVALIDARG;
  if (!input_ || width_ != desc.Width || height_ != desc.Height) {
    ComPtr<ID3D11Device> device;
    context->GetDevice(device.GetAddressOf());
    HRESULT result = constants_ ? S_OK : CreatePipeline(device.Get());
    if (SUCCEEDED(result))
      result = CreateTextures(device.Get(), desc.Width, desc.Height, true);
    if (FAILED(result)) {
      result = CreateTextures(device.Get(), desc.Width, desc.Height, false);
      if (FAILED(result)) return result;
    }
  }

  context->CopyResource(input_.Get(), source);
  return Remap(context, white_scale);
}

HRESULT HdrToneMapper::MapOnCpu(ID3D11DeviceContext* context, float inverse_white) {
  D3D11_MAPPED_SUBRESOURCE input{}, output{};
  HRESULT result = context->Map(input_.Get(), 0, D3D11_MAP_READ, 0, &input);
  if (FAILED(result)) return result;
  result = context->Map(output_.Get(), 0, D3D11_MAP_WRITE, 0, &output);
  if (SUCCEEDED(result)) {
    const auto* src = static_cast<const uint8_t*>(input.pData);
    auto* dst = static_cast<uint8_t*>(output.pData);
    for (UINT y = 0; y < height_; ++y) {
      ToneMapScRgbRow(reinterpret_cast<const uint16_t*>(src), dst, width_,
                      inverse_white);
      src += input.RowPitch;
      dst += output.RowPitch;
    }
    context->Unmap(output_.Get(), 0);
  }
  context->Unmap(input_.Get(), 0);
  return result;
}

HRESULT HdrToneMapper::Remap(ID3D11DeviceContext* context, float white_scale) {
  if (!context || !input_ || !std::isfinite(white_scale) || white_scale <= 0)
    return E_INVALIDARG;
  if (!output_view_) return MapOnCpu(context, 1.0f / white_scale);
  const float constants[4] = {1.0f / white_scale, 0, 0, 0};
  context->UpdateSubresource(constants_.Get(), 0, nullptr, constants, 0, 0);
  const D3D11_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(width_),
                                static_cast<float>(height_), 0.0f, 1.0f};
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context->RSSetViewports(1, &viewport);
  context->OMSetRenderTargets(1, output_view_.GetAddressOf(), nullptr);
  context->VSSetShader(vertex_shader_.Get(), nullptr, 0);
  context->PSSetShader(pixel_shader_.Get(), nullptr, 0);
  context->PSSetConstantBuffers(0, 1, constants_.GetAddressOf());
  context->PSSetShaderResources(0, 1, input_view_.GetAddressOf());
  context->Draw(3, 0);
  ID3D11ShaderResourceView* no_input = nullptr;
  context->PSSetShaderResources(0, 1, &no_input);
  context->OMSetRenderTargets(0, nullptr, nullptr);
  return S_OK;
}

}  // namespace crossdesk
