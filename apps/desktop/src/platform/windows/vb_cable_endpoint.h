/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-10
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _VB_CABLE_ENDPOINT_H_
#define _VB_CABLE_ENDPOINT_H_

#include <windows.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <string_view>

namespace crossdesk {
inline bool IsVbCableEndpoint(IMMDevice* device) {
  Microsoft::WRL::ComPtr<IPropertyStore> props;
  if (FAILED(device->OpenPropertyStore(STGM_READ, &props))) return false;

  PROPVARIANT value{};
  props->GetValue(PKEY_DeviceInterface_FriendlyName, &value);
  bool cable = value.vt == VT_LPWSTR && value.pwszVal &&
               std::wstring_view(value.pwszVal) == L"VB-Audio Virtual Cable";
  PropVariantClear(&value);
  if (cable) return true;

  props->GetValue(PKEY_Device_FriendlyName, &value);
  if (value.vt == VT_LPWSTR && value.pwszVal) {
    constexpr std::wstring_view suffix = L" (VB-Audio Virtual Cable)";
    const std::wstring_view name(value.pwszVal);
    cable = name.size() >= suffix.size() && name.substr(name.size() - suffix.size()) == suffix;
  }
  PropVariantClear(&value);
  return cable;
}
}  // namespace crossdesk

#endif
