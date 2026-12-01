#include "hdr_capture.h"

#include <DirectXPackedVector.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace {

using DirectX::PackedVector::XMConvertFloatToHalf;
using Microsoft::WRL::ComPtr;

struct Pixel {
  uint16_t red, green, blue, alpha;
};

struct Bgra {
  uint8_t blue, green, red, alpha;
};

constexpr std::array<float, 8> kRamp{0.0f, 0.003f, 0.18f, 0.72f,
                                    0.9f, 1.0f, 2.0f, 4.0f};

bool CheckRamp(ID3D11Device* device, ID3D11DeviceContext* context,
               crossdesk::HdrToneMapper& mapper, float white_scale,
               UINT height) {
  std::array<Pixel, kRamp.size() + 1> pixels{};
  const auto half = [&](float linear) {
    return XMConvertFloatToHalf(linear * white_scale);
  };
  for (size_t i = 0; i < kRamp.size(); ++i) {
    const uint16_t value = half(kRamp[i]);
    pixels[i] = {value, value, value, XMConvertFloatToHalf(1.0f)};
  }
  pixels.back() = {half(1.8f), half(0.45f), half(0.15f),
                   XMConvertFloatToHalf(1.0f)};

  // Use two rows to check that resizing the converter also updates its viewport.
  const std::array<decltype(pixels), 2> rows{pixels, pixels};
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = static_cast<UINT>(pixels.size());
  desc.Height = height;
  desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
  desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  desc.Usage = D3D11_USAGE_DEFAULT;
  D3D11_SUBRESOURCE_DATA data{rows.data(), static_cast<UINT>(sizeof(pixels)), 0};
  ComPtr<ID3D11Texture2D> input;
  if (FAILED(device->CreateTexture2D(&desc, &data, input.GetAddressOf())) ||
      FAILED(mapper.Convert(context, input.Get(), white_scale))) return false;

  mapper.Output()->GetDesc(&desc);
  if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
      desc.Width != pixels.size() || desc.Height != height) return false;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> staging;
  if (FAILED(device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf())))
    return false;
  context->CopyResource(staging.Get(), mapper.Output());
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
    return false;

  bool valid = true;
  for (UINT y = 0; y < height; ++y) {
    const auto* row = reinterpret_cast<const Bgra*>(
        static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch);
    for (size_t i = 0; i < kRamp.size(); ++i) {
      valid &= row[i].red == row[i].green && row[i].red == row[i].blue &&
               row[i].alpha == 255;
      if (i > 0) valid &= row[i].red > row[i - 1].red;
    }
    valid &= row[0].red == 0 && std::abs(int(row[2].red) - 118) <= 1 &&
             row[5].red >= 242 && row[5].red <= 245 &&
             row[5].red - row[4].red >= 3;
    const auto& color = row[kRamp.size()];
    valid &= color.red > color.green && color.green > color.blue;
    if (!valid) {
      std::fprintf(stderr, "HDR ramp at %.0f nits:", white_scale * 80.0f);
      for (size_t i = 0; i < kRamp.size(); ++i)
        std::fprintf(stderr, " %u", static_cast<unsigned>(row[i].red));
      std::fprintf(stderr, "\n");
      break;
    }
  }
  context->Unmap(staging.Get(), 0);
  return valid && mapper.Convert(context, staging.Get(), white_scale) == E_INVALIDARG;
}

}  // namespace

int main() {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                               D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                               D3D11_SDK_VERSION, device.GetAddressOf(),
                               nullptr, context.GetAddressOf()))) return 1;
  crossdesk::HdrToneMapper mapper;
  if (!CheckRamp(device.Get(), context.Get(), mapper, 1.0f, 1) ||
      !CheckRamp(device.Get(), context.Get(), mapper, 2.5f, 1) ||
      !CheckRamp(device.Get(), context.Get(), mapper, 3.5f, 2) ||
      !CheckRamp(device.Get(), context.Get(), mapper, 6.0f, 2)) return 1;
  std::puts("HDR tone mapping passed on WARP at 80, 200, 280, and 480 nits");
  return 0;
}
