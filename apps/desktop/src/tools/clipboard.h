/*
 * @Author: DI JUNKUN
 * @Date: 2025-12-28
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CLIPBOARD_H_
#define _CLIPBOARD_H_

#include "clipboard_file_promise.h"
#include "clipboard_image.h"

#include <functional>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace crossdesk {

class Clipboard {
 public:
  using OnClipboardChanged = std::function<int(const char* data, size_t size)>;

  Clipboard() = default;
  ~Clipboard() = default;

  static std::string GetText();
#ifdef __OHOS__
  // Only an explicit Ctrl+V may consume the system's one-use paste grant.
  static std::optional<std::string> TryGetText(bool* permission_denied = nullptr);
  static std::optional<std::string> ReadPasteText();
#endif
#ifdef _WIN32
  // An empty string means there is no text. A failed snapshot can be retried.
  static std::optional<std::string> TryGetText();
  enum class TextWriteResult { Written, Busy, Superseded, Failed };
  // On retry, replace the clipboard only if no newer copy has taken its place.
  static TextWriteResult TrySetText(const std::string& text,
                                    std::optional<uint64_t> expected_change,
                                    uint64_t* written_sequence = nullptr);
#endif

#if defined(__linux__) && !defined(__OHOS__)
  static bool UseWaylandClipboard();
  static std::optional<std::string> TryGetWaylandText();
  static bool TrySetWaylandText(const std::string& text);
  static void SetWaylandChangeCallback(std::function<void()> callback);
#endif

  static bool SetText(const std::string& text);

  static bool HasText();

  // Metadata only. May be sampled by a transport callback after UI initialization.
  // Zero indicates that a native change counter is unavailable.
  static uint64_t ChangeCount();

  // Main/UI thread only. File paths are UTF-8; a nonempty list takes precedence
  // over a file manager's accompanying text representation. No move/delete.
#ifdef _WIN32
  // If supplied, verify the expected sequence under the clipboard lock and
  // return the sequence after rendering CF_HDROP.
  static std::optional<std::vector<std::string>> GetFiles(uint64_t* sequence = nullptr);
#else
  static std::optional<std::vector<std::string>> GetFiles();
#endif
  // Inspect native pixels alongside the file list from the same copy.
  // An empty image preserves the files. Retry a busy clipboard on nullopt.
  static std::optional<ClipboardImage> GetImage(uint64_t& sequence,
                                                const std::vector<std::string>& files);
#if defined(_WIN32) || defined(__APPLE__)
  struct FilePasteTarget {
    bool file_manager = false;
    std::function<bool()> still_focused;
  };
  static FilePasteTarget CaptureFilePasteTarget();
  static bool PublishCachedFiles(const std::shared_ptr<ClipboardFilePromise>& offer,
                                 const std::vector<std::string>& paths);
  static bool SetFiles(const std::vector<std::string>& paths, uint64_t expected_change,
                       uint64_t& written_change);
#else
  static bool SetFiles(const std::vector<std::string>& paths);
#endif
  // Publish metadata only. File contents are requested by an actual OS paste.
  // Keep enumerators distinct from X11 macros, including None and Success.
  enum class FileOfferError { NoError, UnavailableRuntime, MountFailed, PublishFailed };
  static bool SetFileOffer(std::shared_ptr<ClipboardFilePromise> offer,
                           FileOfferError* error = nullptr);
  static bool OwnsFileOffer(const std::shared_ptr<ClipboardFilePromise>& offer);
  static void ClearFileOffer();

  static void StartMonitoring(int check_interval_ms = 100,
                              OnClipboardChanged on_changed = nullptr);

  static void StopMonitoring();

  static bool IsMonitoring();
};

}  // namespace crossdesk

#endif
