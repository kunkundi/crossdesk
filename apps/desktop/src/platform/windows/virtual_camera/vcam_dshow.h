#ifndef CROSSDESK_VCAM_DSHOW_H_
#define CROSSDESK_VCAM_DSHOW_H_

#include <guiddef.h>

// Windows 10 fallback virtual camera: a DirectShow source filter registered in
// the video input device category. Registration is only performed on builds
// before Windows 11 (22000), where the Media Foundation virtual camera API is
// not available.
namespace crossdesk::vcam {

inline constexpr GUID kDirectShowFilterClsid = {
    0x7c4a1e62, 0x3b5d, 0x4e8a, {0x9f, 0x21, 0x5d, 0x6c, 0x8b, 0xa4, 0x13, 0x7e}};
inline constexpr wchar_t kDirectShowFriendlyName[] = L"CrossDesk Camera";

}  // namespace crossdesk::vcam

#endif  // CROSSDESK_VCAM_DSHOW_H_
