/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-01
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _HDR_CAPTURE_H_
#define _HDR_CAPTURE_H_

#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

namespace crossdesk {

// Zero means the output is SDR. Otherwise this is the SDR reference white
// in scRGB units, where 1.0 corresponds to 80 nits.
float ReadHdrWhiteScale(IDXGIOutput* output);
float ReadHdrWhiteScale(HMONITOR monitor);

HRESULT DuplicateDesktopOutput(IDXGIOutput* output, ID3D11Device* device,
                               bool hdr, IDXGIOutputDuplication** duplication);

// One instance per capture device, used on its capture thread. Output is BGRA8
// sRGB, ready for the same cursor, rotation and NV12 paths as an SDR frame.
class HdrToneMapper {
 public:
  HRESULT Convert(ID3D11DeviceContext* context, ID3D11Texture2D* source,
                  float white_scale);
  // Reapply the SDR reference white to the last successfully copied FP16 frame.
  HRESULT Remap(ID3D11DeviceContext* context, float white_scale);
  ID3D11Texture2D* Output() const { return output_.Get(); }

 private:
  HRESULT CreatePipeline(ID3D11Device* device);
  HRESULT CreateTextures(ID3D11Device* device, UINT width, UINT height,
                         bool use_shader);
  HRESULT MapOnCpu(ID3D11DeviceContext* context, float inverse_white);

  Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex_shader_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel_shader_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> constants_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> input_, output_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> input_view_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> output_view_;
  UINT width_ = 0, height_ = 0;
};

}  // namespace crossdesk

#endif
