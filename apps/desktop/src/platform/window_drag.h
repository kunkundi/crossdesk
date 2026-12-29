#pragma once

#include <display_resolution.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace crossdesk {

// Starts the platform's native move loop for the window receiving the current
// left-mouse-down event. Returns false when no suitable native event exists.
bool StartNativeWindowDrag();

enum class ThemePreference;
void SetMacApplicationTheme(ThemePreference preference);

// Gives a titled AppKit window an opaque backing, preserving its resize
// and fullscreen behavior. Returns false until its native window is ready.
bool ConfigureOpaqueWindowChrome(void* slint_view);
// Centers the complete AppKit window frame in its screen's usable area.
// Returns false until its native window and screen are ready.
bool CenterNativeWindowOnScreen(void* slint_view);
DisplayResolution MacPrimaryDesktopResolution(float& scale);
bool MacStreamViewportModes(void* stream_view, float windowed_titlebar_height, bool logical,
                            std::vector<DisplayResolution>& modes);

// Configures the connection or DeskHub window with a native titlebar.
// Only DeskHub is resizable. |slint_view| is its AppKit NSView*.
// Returns false while the native window or its titlebar controls are not ready.
bool ConfigureMainWindowChrome(void* slint_view, bool gallery = false);
// Winit's initial macOS position is a content origin, while subsequent moves
// use the outer frame. Return the logical titlebar inset for initial placement.
float MainWindowInitialPositionYOffset();
bool SetGalleryWindowFullscreen(bool fullscreen);
bool IsGalleryWindowFullscreen();
bool IsGalleryWindowActive();
// AppKit's animated zoom spins a nested run loop and cannot be called from a
// Slint timer. Restore maximization by setting the visible screen frame directly.
bool MaximizeGalleryWindowWithoutAnimation();
bool IsGalleryWindowMaximized();

// AppKit applies this preference the next time a window enters a fullscreen Space.
void SetMacStreamImmersiveFullscreen(bool enabled);
// Called before hiding/destroying the owning stream window, even if AppKit
// does not emit NSWindowWillCloseNotification.
void ReleaseMacStreamFullscreenPresentation(void* slint_view);

// Configures live resize, the local fullscreen shortcut, and fullscreen Space
// transitions. The callback returns whether the video surface can resize
// independently of Slint. |slint_view| is the control window's NSView*.
bool ConfigureStreamWindowLiveResize(void* slint_view,
                                     std::function<bool(bool)> transition_changed,
                                     std::function<bool()> request_fullscreen);
bool IsStreamWindowFullscreenTransitioning(void* slint_view);
bool IsStreamWindowFullscreenKeyDown(void* slint_view);
bool IsStreamWindowFullscreen(void* slint_view);
// Minimize the stream window and restore its fullscreen mode on Dock activation.
void MinimizeMacStreamWindow(void* slint_view);
// Signed top inset for an aspect-fit video in the moving control window.
float StreamWindowVideoTransitionInset(void* view, float content_width, float content_height,
                                      bool* transitioning = nullptr);

// Returns whether the configured stream window is currently the active AppKit
// key window.
bool IsStreamWindowActive(void* slint_view);
bool IsMacStreamKeyboardTarget(void* slint_view);
bool IsMacCrossDeskKeyboardEvent();
int MacWindowShortcut(int fallback);
// Zero until the window first becomes key. Newer activations have larger values.
std::uint64_t StreamWindowActivationOrder(void* slint_view);
bool MacFileDragScreenPoint(void* slint_view, float x, float y, int& screen_x, int& screen_y);
std::int64_t MacDisplayDragWindow(int screen_x, int screen_y, bool& external);
bool MacDisplayDragPosition(void* slint_view, std::int64_t window_number,
                            int screen_x, int screen_y, float& x, float& y);
bool MacFileDropPosition(void* slint_view, float& x, float& y);
// Coordinates are in logical points relative to the stream view.
bool PlaceMacStreamControlPointer(void* slint_view, float x, float y);
// Places the hidden system pointer at a video edge exit without posting a move.
bool PlaceMacStreamEdgePointer(void* slint_view, float x, float y);
bool GetMacStreamPointerPosition(void* slint_view, float& x, float& y);

// Shows a desktop transfer notification without replacing the current key
// window, including while the stream is fullscreen.
// |slint_view| must be the notification's existing AppKit NSView*.
void ShowFileTransferNotification(void* slint_view,
                                  const std::function<void()>& show);

// Schedule hidden initialization after the main window's initial display.
void PrepareNativeFileDialog();
// Opens a macOS file picker asynchronously on the main thread, without a
// nested modal loop. Completion receives an empty path on cancel or failure.
void OpenNativeFileDialog(const std::string& title,
                          std::function<void(std::string)> completion);
// Asynchronous ZIP destination picker with native overwrite confirmation.
void SaveNativeFileDialog(const std::string& title, const std::string& filename,
                          std::function<void(std::string)> completion);
// Cancels an open or pending picker, completes it once with an empty path, and
// releases the cached panel and pending initialization during application exit.
void CancelNativeFileDialog();

} // namespace crossdesk
