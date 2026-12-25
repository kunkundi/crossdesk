/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-25
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _STREAM_RESTORE_SHORTCUT_H_
#define _STREAM_RESTORE_SHORTCUT_H_

#include <memory>
#include <string>

namespace crossdesk {

// Owned by the UI thread only while a session is minimized by its shortcut.
// The normal session keyboard capturer must be stopped in the background.
class StreamRestoreShortcut {
 public:
  enum class State { Waiting, Triggered, Unavailable };
  static std::unique_ptr<StreamRestoreShortcut> Register(int chord, const std::string& label);
  virtual ~StreamRestoreShortcut() = default;
  virtual State Poll() = 0;
  virtual std::string ActivationToken() const { return {}; }
};

}  // namespace crossdesk

#endif
