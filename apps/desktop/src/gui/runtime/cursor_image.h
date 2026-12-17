#ifndef CROSSDESK_GUI_CURSOR_IMAGE_H_
#define CROSSDESK_GUI_CURSOR_IMAGE_H_

#include <string>

#include <remote_action.h>

#include <remote_cursor_bitmap.h>

namespace crossdesk {

uint64_t CursorImageId(const CapturedCursorImage& image);
std::string EncodeCursorImage(const CapturedCursorImage& image, uint64_t id);

}  // namespace crossdesk

#endif
