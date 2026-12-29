#include "rendering/slint_video_presenter.h"
#include "crossdesk_ui.h"

#include <libyuv.h>
#include <slint.h>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <optional>
#include <type_traits>
#include <utility>

#include "nv12_scaler.h"
#include "platform/video_renderer.h"
#include "rd_log.h"
#include "rendering/video_geometry.h"

#if defined(__APPLE__)
#include "platform/macos/gui/fullscreen_video_layout.h"
#include "platform/macos/gui/metal_video_renderer.h"
#elif !defined(__OHOS__)
#if defined(_WIN32)
#include <windows.h>

#include "platform/windows/gui/stream_titlebar.h"
#endif
#include <GL/gl.h>

#include "platform/common/gui/opengl_video_renderer.h"
#endif

namespace crossdesk {
namespace {

#if !defined(__APPLE__) && !defined(__OHOS__)
constexpr GLint kGlClampToEdge = 0x812F;
constexpr float kStreamWindowCornerRadius = 12.0f;
#elif defined(__APPLE__)
constexpr int kMetalAttachmentAttemptLimit = 30;

// Software fallback only. Stretch two blurred rows (or columns) behind
// Slint's aspect-fit image, including when an idle session enters fullscreen.
slint::Image FullscreenBackdrop(const slint::Image& frame, float width, float height) {
  const auto size = frame.size();
  const auto layout = MacVideoRaster(size.width, size.height, width, height, true);
  if (!layout.HasBars()) return {};
  const auto pixels = frame.to_rgb8();
  if (!pixels) return {};
  const bool horizontal = layout.inset_y > 0;
  const int length = horizontal ? size.width : size.height;
  const int depth = horizontal ? size.height : size.width;
  constexpr int samples = kBackdropSegments + 1;
  slint::SharedPixelBuffer<slint::Rgb8Pixel> result(horizontal ? samples : 2, horizontal ? 2 : samples);
  // The same binomial Gaussian approximation as Metal's edge_vertex.
  constexpr int weights[] = {1, 8, 28, 56, 70, 56, 28, 8, 1};
  auto* output = result.begin();
  for (int side = 0; side < 2; ++side) {
    for (int k = 0; k < samples; ++k) {
      int red = 0, green = 0, blue = 0;
      for (int j = 0; j < 9; ++j) {
        const int offset = (2 * j + 1) * depth / (4 * kBackdropSegments);
        const int across = side ? depth - 1 - offset : offset;
        for (int i = 0; i < 9; ++i) {
          const int along = std::clamp((k + i - 4) * length / kBackdropSegments, 0, length - 1);
          const auto& pixel = pixels->cbegin()[horizontal ? across * length + along : along * depth + across];
          const int weight = weights[i] * weights[j];
          red += weight * pixel.r;
          green += weight * pixel.g;
          blue += weight * pixel.b;
        }
      }
      constexpr float tint = 0.4f / 65536;
      output[horizontal ? side * samples + k : 2 * k + side] =
          {uint8_t(red * tint), uint8_t(green * tint), uint8_t(blue * tint)};
    }
  }
  return slint::Image(std::move(result));
}
#endif

VideoRenderSize FitVideoToRenderArea(int source_width, int source_height,
                                     int area_width, int area_height) {
  if (source_width <= 0 || source_height <= 0 || area_width <= 0 ||
      area_height <= 0) {
    return {};
  }

  const double scale =
      std::min({1.0, static_cast<double>(area_width) / source_width,
                static_cast<double>(area_height) / source_height});
  int width = std::max(2, static_cast<int>(std::floor(source_width * scale)));
  int height = std::max(2, static_cast<int>(std::floor(source_height * scale)));

  width &= ~1;
  height &= ~1;
  return {std::min(width, source_width & ~1),
          std::min(height, source_height & ~1)};
}

void ClearReceiving(ui::StreamWindow& window) { window.set_receiving_text(""); }
void ClearReceiving(ui::DisplayWindow& window) { window.set_status(""); }

}  // namespace

template <typename Window>
struct SlintVideoPresenter<Window>::Impl : std::enable_shared_from_this<Impl> {
  Impl(std::shared_ptr<VideoRenderer> renderer, std::string remote_id)
      : renderer(std::move(renderer)), remote_id(std::move(remote_id)) {}

  std::shared_ptr<VideoRenderer> renderer;
  const std::string remote_id;
  slint::ComponentHandle<Window>* stream = nullptr;
  DirtyCallback dirty_callback;
  uint64_t displayed_frame_sequence = 0;
  uint64_t seeded_frame_sequence = 0;
  std::vector<uint8_t> scaled_video_frame;
  std::vector<uint8_t> scaled_video_frame_scratch;

  void PresentPixels(const Frame& frame, slint::Image image, PresentResult& result) {
    (*stream)->set_frame(std::move(image));
#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
    (*stream)->window().request_redraw_now();
#endif
    // A resize reuses the last decoded frame. Do not report it again.
    if (!MarkPresented(frame.sequence)) return;
    frame.timing.MarkSubmitted();
    (*stream)->set_has_frame(true);
    ClearReceiving(**stream);
    result.width = frame.width;
    result.height = frame.height;
    ++result.new_frames;
  }

#if defined(_WIN32)
  std::optional<VideoRenderSize> software_area;

  VideoRenderSize SoftwareArea() const {
    const auto& window = (*stream)->window();
    // Slint already reports the client size in physical pixels.
    const auto size = window.size();
    const int top = static_cast<int>(std::lround(
        (*stream)->get_video_area_top() * window.scale_factor()));
    const int height = static_cast<int>(size.height);
    return {static_cast<int>(size.width), height - std::clamp(top, 0, height)};
  }

  bool SoftwareAreaChanged() const {
    return stream && software_area && (*stream)->get_has_frame() &&
           *software_area != SoftwareArea();
  }

  // Slint's software image scaling uses nearest-neighbour sampling. Filter
  // the original frame once at the final size, including odd pixel extents.
  std::optional<slint::Image> ScaleSoftwareFrame(const Frame& frame, VideoRenderSize area) {
    const auto size = FitVideoPixels(frame.width, frame.height, area.width, area.height);
    // Leave 1:1 conversion on the direct NV12 path. Bound additional buffers
    // for unusually large virtual desktops and fall back to Slint's fit.
    constexpr int kMaxPixels = 7680 * 4320;
    if (size == VideoRenderSize{frame.width, frame.height} ||
        size.width <= 0 || size.height <= 0 || size.width > 16384 ||
        size.height > 16384 || size.width * size.height > kMaxPixels) {
      return std::nullopt;
    }
    const auto* y = frame.nv12->data();
    const auto* uv = y + static_cast<size_t>(frame.width) * frame.height;
    const bool shrinking = size.width < frame.width || size.height < frame.height;
    const auto filter = shrinking ? libyuv::kFilterBox : libyuv::kFilterBilinear;
    scaled_video_frame.resize(static_cast<size_t>(size.width) * size.height);
    I420Chroma chroma;
    if (ScaleNv12ToI420(y, frame.width, uv, frame.width, frame.width, frame.height,
                        scaled_video_frame.data(), size.width, chroma, size.width,
                        size.height, filter, &scaled_video_frame_scratch) != 0) {
      return std::nullopt;
    }
    slint::SharedPixelBuffer<slint::Rgb8Pixel> pixels(size.width, size.height);
    if (libyuv::I420ToRAW(scaled_video_frame.data(), size.width, chroma.u, chroma.stride,
                          chroma.v, chroma.stride, reinterpret_cast<uint8_t*>(pixels.begin()),
                          size.width * 3, size.width, size.height) != 0) {
      return std::nullopt;
    }
    return slint::Image(std::move(pixels));
  }
#endif

#if defined(__APPLE__)
  int attachment_attempts = 0;
  bool skip_attachment_once = false;
#elif !defined(__OHOS__)
  std::mutex gl_mutex;
  std::vector<uint8_t> gl_conversion_frame;
  std::vector<uint8_t> gl_pending_frame;
  uint32_t gl_texture = 0;
  VideoRenderSize gl_texture_size;
  VideoRenderSize gl_image_size;
  VideoRenderSize gl_pending_size;
  uint64_t gl_pending_sequence = 0;
  VideoLatencyFrame gl_pending_timing;
  bool gl_use_pixel_buffers = false;
  VideoRenderer::RenderOutcome gl_last_outcome;
  uint64_t gl_requested_sequence = 0;
  bool gl_redraw_pending = false;
  uint64_t gl_last_counted_sequence = 0;
  int gl_presented_since_sync = 0;
#endif

  void MarkDirty() const {
    if (dirty_callback) {
      dirty_callback();
    }
  }

  bool MarkPresented(uint64_t sequence) {
    if (sequence == 0 || displayed_frame_sequence == sequence) {
      return false;
    }
    displayed_frame_sequence = sequence;
    return true;
  }

#if !defined(__APPLE__) && !defined(__OHOS__)
  void ConfigureOpenGlNotifier() {
    if (!stream) {
      return;
    }

    const auto error = (*stream)->window().set_rendering_notifier(
        // The backend can deliver GL teardown after the component is hidden.
        [this, lifetime = this->shared_from_this()](slint::RenderingState state, slint::GraphicsAPI graphics_api) {
          if (graphics_api != slint::GraphicsAPI::NativeOpenGL) {
            return;
          }

          std::lock_guard lock(gl_mutex);
          auto* opengl_renderer =
              dynamic_cast<OpenGlVideoRenderer*>(renderer.get());
          if (state == slint::RenderingState::RenderingSetup && stream) {
            gl_use_pixel_buffers = false;
            gl_last_outcome = {};
            gl_requested_sequence = 0;
            gl_redraw_pending = false;
            gl_last_counted_sequence = 0;
            displayed_frame_sequence = 0;
            seeded_frame_sequence = 0;
            GLuint texture = 0;
            glGenTextures(1, &texture);
            if (texture == 0) {
              return;
            }
            GLint previous_texture = 0;
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, kGlClampToEdge);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, kGlClampToEdge);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous_texture));
            gl_texture = texture;
            if (opengl_renderer && opengl_renderer->Setup()) {
              opengl_renderer->SetSelectedStream(remote_id);
              MarkDirty();
            }
            return;
          }

#if defined(_WIN32)
          if (state == slint::RenderingState::BeforeRendering && opengl_renderer) {
            // Leave the move completion for the work-area check on the UI tick.
            const auto move = stream ? PollWindowsStreamMove(*stream, /*consume_finished=*/false)
                                     : WindowsStreamMove::Idle;
            opengl_renderer->SetWindowMoving(move == WindowsStreamMove::Active);
          }
#endif

          // Slint can still repaint during minimize, independent of the
          // video scheduler. Keep both native and fallback uploads pending.
          if (state == slint::RenderingState::BeforeRendering &&
              (!stream || !(*stream)->window().is_visible() ||
               (*stream)->window().is_minimized())) {
            if (opengl_renderer) opengl_renderer->TrimIdleUploads();
            gl_requested_sequence = 0;
            gl_redraw_pending = true;
            return;
          }

          if (state == slint::RenderingState::BeforeRendering && stream &&
              opengl_renderer && opengl_renderer->IsReady() &&
              (*stream)->get_native_video_enabled()) {
            const auto window_size = (*stream)->window().size();
            const float scale_factor =
                std::max(1.0f, (*stream)->window().scale_factor());
            const int top_inset = static_cast<int>(std::lround(
                (*stream)->get_video_area_top() * scale_factor));
            int corner_radius = 0;
            if ((*stream)->get_custom_titlebar() && !(*stream)->get_fullscreen_enabled() &&
                !(*stream)->window().is_maximized()) {
              corner_radius = static_cast<int>(std::lround(kStreamWindowCornerRadius * scale_factor));
            }
            const auto outcome = opengl_renderer->RenderLatest(
                remote_id, static_cast<int>(window_size.width),
                static_cast<int>(window_size.height), top_inset, corner_radius, (*stream)->get_windows_titlebar());
            if (outcome.result == VideoRenderer::RenderResult::idle) {
              // Keep redraws pending until the surface becomes non-empty.
              gl_requested_sequence = 0;
              gl_redraw_pending = true;
              return;
            }
            gl_redraw_pending = false;
            if (outcome.result == VideoRenderer::RenderResult::failed) {
              // RenderLatest stops native submissions. Apply the UI fallback
              // on the next UI tick, outside Slint's rendering callback.
              gl_use_pixel_buffers = true;
              LOG_WARN("Switching Slint video presentation to pixel buffers");
            }
            const bool changed = gl_last_outcome.result != outcome.result ||
                gl_last_outcome.sequence != outcome.sequence ||
                gl_last_outcome.width != outcome.width ||
                gl_last_outcome.height != outcome.height;
            // Several distinct frames can be drawn before Slint polls our last
            // outcome. Count them here, once per sequence, so a window repaint
            // of the same texture does not add a frame to the FPS reading.
            if (outcome.result == VideoRenderer::RenderResult::rendered &&
                outcome.sequence && gl_last_counted_sequence != outcome.sequence) {
              gl_last_counted_sequence = outcome.sequence;
              ++gl_presented_since_sync;
            }
            gl_last_outcome = outcome;
            if (changed) {
              MarkDirty();
            }
            return;
          }

          if (state == slint::RenderingState::BeforeRendering &&
              gl_texture != 0 && gl_pending_sequence != 0 &&
              !gl_pending_frame.empty()) {
            GLint previous_texture = 0;
            GLint previous_unpack_alignment = 0;
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture);
            glGetIntegerv(GL_UNPACK_ALIGNMENT, &previous_unpack_alignment);
            while (glGetError() != GL_NO_ERROR) {}
            glBindTexture(GL_TEXTURE_2D, gl_texture);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            if (gl_texture_size != gl_pending_size) {
              glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, gl_pending_size.width,
                           gl_pending_size.height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                           gl_pending_frame.data());
            } else {
              glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, gl_pending_size.width,
                              gl_pending_size.height, GL_RGBA, GL_UNSIGNED_BYTE,
                              gl_pending_frame.data());
            }
            const auto upload_error = glGetError();
            glPixelStorei(GL_UNPACK_ALIGNMENT, previous_unpack_alignment);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous_texture));
            if (upload_error == GL_NO_ERROR) {
              gl_texture_size = gl_pending_size;
              gl_presented_since_sync += MarkPresented(gl_pending_sequence);
              gl_pending_timing.MarkSubmitted();
            } else {
              LOG_WARN("Slint video texture upload failed with GL error {}; using pixel buffers", upload_error);
              gl_use_pixel_buffers = true;
            }
            gl_pending_sequence = 0;
            MarkDirty();
            return;
          }

          if (state == slint::RenderingState::RenderingTeardown) {
            if (opengl_renderer) {
              opengl_renderer->Teardown();
            }
            if (gl_texture != 0) {
              const GLuint texture = gl_texture;
              glDeleteTextures(1, &texture);
            }
            gl_texture = 0;
            gl_texture_size = {};
            gl_image_size = {};
            gl_pending_size = {};
            gl_pending_sequence = 0;
            gl_pending_frame.clear();
            gl_last_outcome = {};
            gl_requested_sequence = 0;
            gl_redraw_pending = false;
          }
        });

    if (error.has_value()) {
      LOG_WARN("Slint OpenGL video renderer unavailable, using pixel buffers");
    }
  }
#endif
};

template <typename Window>
SlintVideoPresenter<Window>::SlintVideoPresenter(
    std::shared_ptr<VideoRenderer> renderer, std::string remote_id)
    : impl_(std::make_shared<Impl>(std::move(renderer), std::move(remote_id))) {}

template <typename Window>
SlintVideoPresenter<Window>::~SlintVideoPresenter() = default;

template <typename Window>
void SlintVideoPresenter<Window>::PrepareWindow(
    slint::ComponentHandle<Window>& stream, DirtyCallback dirty_callback) {
  impl_->stream = &stream;
  impl_->renderer->SetSelectedStream(impl_->remote_id);
  impl_->dirty_callback = std::move(dirty_callback);
#if defined(__APPLE__)
  stream->on_fullscreen_backdrop(FullscreenBackdrop);
  stream->set_native_video_enabled(false);
  impl_->attachment_attempts = kMetalAttachmentAttemptLimit;
  impl_->skip_attachment_once = true;
#elif !defined(__OHOS__)
  stream->set_native_video_enabled(false);
  impl_->ConfigureOpenGlNotifier();
#endif
}

template <typename Window>
bool SlintVideoPresenter<Window>::EnsureAttached() {
#if defined(__APPLE__)
  if (!impl_->stream || impl_->attachment_attempts <= 0) {
    return false;
  }
  if (impl_->skip_attachment_once) {
    impl_->skip_attachment_once = false;
    return false;
  }

  auto* metal_renderer =
      dynamic_cast<MacMetalVideoRenderer*>(impl_->renderer.get());
  if (!metal_renderer) {
    impl_->attachment_attempts = 0;
    (*impl_->stream)->set_native_video_enabled(false);
    return false;
  }
  if (!metal_renderer->IsReady()) {
    impl_->attachment_attempts = 0;
    (*impl_->stream)->set_native_video_enabled(false);
    return false;
  }
  if (metal_renderer->IsAttached()) {
    impl_->attachment_attempts = 0;
    return false;
  }

  if (void* view = (*impl_->stream)->window().appkit_view()) {
    if (metal_renderer->Attach(view, impl_->dirty_callback, std::is_same_v<Window, ui::StreamWindow>)) {
      (*impl_->stream)->set_native_video_enabled(true);
      impl_->attachment_attempts = 0;
      impl_->displayed_frame_sequence = 0;
      impl_->seeded_frame_sequence = 0;
      if (metal_renderer->SetSelectedStream(impl_->remote_id)) {
        impl_->MarkDirty();
      }
      return true;
    }
  }

  if (--impl_->attachment_attempts == 0) {
    LOG_WARN("No compatible Slint surface for Metal video, using CPU rendering "
             "with Slint pixel buffers");
  }
#endif
  return false;
}

template <typename Window>
bool SlintVideoPresenter<Window>::NeedsRedraw() const {
#if defined(__APPLE__)
  const auto* metal_renderer =
      dynamic_cast<const MacMetalVideoRenderer*>(impl_->renderer.get());
  return metal_renderer && metal_renderer->IsActive() &&
         metal_renderer->NeedsSurfaceRedraw();
#elif !defined(__OHOS__)
  const auto* opengl_renderer =
      dynamic_cast<const OpenGlVideoRenderer*>(impl_->renderer.get());
  const bool native_gl_ready = opengl_renderer && opengl_renderer->IsReady();
  if (native_gl_ready && opengl_renderer->HasPendingFrame(impl_->remote_id)) {
    return true;
  }
#if defined(_WIN32)
  if (!native_gl_ready && impl_->SoftwareAreaChanged()) return true;
#endif
  std::lock_guard lock(impl_->gl_mutex);
  return (native_gl_ready && impl_->gl_redraw_pending) ||
         impl_->gl_pending_sequence != 0;
#else
  return false;
#endif
}

template <typename Window>
void SlintVideoPresenter<Window>::OnVisibilityChanged([[maybe_unused]] bool visible) {
#if !defined(__APPLE__) && !defined(__OHOS__)
  auto* opengl_renderer = dynamic_cast<OpenGlVideoRenderer*>(impl_->renderer.get());
  std::lock_guard lock(impl_->gl_mutex);
  if (opengl_renderer) opengl_renderer->SetSuspended(!visible);
  impl_->gl_requested_sequence = 0;
  impl_->gl_redraw_pending = visible && opengl_renderer && opengl_renderer->IsReady();
#endif
}

template <typename Window>
void SlintVideoPresenter<Window>::ClearFrame() {
  impl_->renderer->DiscardStream(impl_->remote_id);
  impl_->renderer->SetSelectedStream(impl_->remote_id);
  impl_->seeded_frame_sequence = 0;
#if defined(_WIN32)
  impl_->software_area.reset();
#endif
#if !defined(__APPLE__) && !defined(__OHOS__)
  {
    std::lock_guard lock(impl_->gl_mutex);
    impl_->gl_last_outcome = {};
    impl_->gl_pending_sequence = 0;
    impl_->gl_image_size = {};
    impl_->gl_presented_since_sync = 0;
    impl_->gl_redraw_pending = false;
  }
#endif
  impl_->displayed_frame_sequence = 0;
  if (impl_->stream) {
    (*impl_->stream)->set_has_frame(false);
    (*impl_->stream)->set_frame(slint::Image{});
  }
}

template <typename Window>
typename SlintVideoPresenter<Window>::PresentResult SlintVideoPresenter<Window>::Present(
    const Frame& incoming_frame) {
#if !defined(__APPLE__) && !defined(__OHOS__)
  Frame frame = incoming_frame;
#else
  const Frame& frame = incoming_frame;
#endif
  PresentResult result;
  if (!impl_->stream) {
    return result;
  }

  if (impl_->renderer->IsActive() && frame.nv12 && frame.width > 0 &&
      frame.height > 0 && frame.sequence > 0 &&
      impl_->seeded_frame_sequence != frame.sequence) {
    const auto submit_result = impl_->renderer->SubmitCachedNv12(
        impl_->remote_id, frame.nv12->data(), frame.nv12->size(), frame.width,
        frame.height, frame.timing);
    if (submit_result == VideoRenderer::SubmitResult::submitted ||
        submit_result == VideoRenderer::SubmitResult::dropped) {
      impl_->seeded_frame_sequence = frame.sequence;
    }
  }

#if defined(__APPLE__)
  auto* metal_renderer =
      dynamic_cast<MacMetalVideoRenderer*>(impl_->renderer.get());
  if (metal_renderer && metal_renderer->IsActive()) {
    const double top_inset = (*impl_->stream)->get_video_area_top();
    const auto outcome = metal_renderer->RenderLatest(impl_->remote_id, top_inset);
    if (outcome.result == VideoRenderer::RenderResult::rendered) {
      (*impl_->stream)->set_has_frame(true);
      ClearReceiving(**impl_->stream);
      result.width = outcome.width;
      result.height = outcome.height;
      result.new_frames =
          impl_->MarkPresented(outcome.sequence);
    } else if (outcome.result == VideoRenderer::RenderResult::empty) {
      (*impl_->stream)->set_has_frame(false);
    }
    return result;
  }
#elif !defined(__OHOS__)
  auto* opengl_renderer =
      dynamic_cast<OpenGlVideoRenderer*>(impl_->renderer.get());
  VideoRenderer::RenderOutcome outcome;
  bool pending_gl_upload = false;
  uint32_t texture_id = 0;
  {
    std::lock_guard lock(impl_->gl_mutex);
    texture_id = impl_->gl_use_pixel_buffers ? 0 : impl_->gl_texture;
    outcome = impl_->gl_last_outcome;
    result.new_frames = std::exchange(impl_->gl_presented_since_sync, 0);
    pending_gl_upload = impl_->gl_pending_sequence &&
                        impl_->gl_pending_sequence == frame.sequence;
  }
  if (pending_gl_upload) {
    (*impl_->stream)->window().request_redraw_now();
    return result;
  }
  if (opengl_renderer && opengl_renderer->IsReady()) {
    bool needs_redraw = opengl_renderer->SetSelectedStream(impl_->remote_id);
    if (!(*impl_->stream)->get_native_video_enabled()) {
      (*impl_->stream)->set_native_video_enabled(true);
      needs_redraw = true;
    }

    const bool has_frame =
        outcome.result == VideoRenderer::RenderResult::rendered;
    (*impl_->stream)->set_has_frame(has_frame);
    if (has_frame) {
      ClearReceiving(**impl_->stream);
      result.width = outcome.width;
      result.height = outcome.height;
    }
    // A rendering acknowledgement also schedules Present(). Do not draw the
    // same video again solely to acknowledge it, especially for low-FPS peers,
    // unless an unconsumed frame or deferred/invalidated redraw is still pending.
    bool should_redraw =
        needs_redraw || opengl_renderer->HasPendingFrame(impl_->remote_id);
    {
      std::lock_guard lock(impl_->gl_mutex);
      if (should_redraw || impl_->gl_redraw_pending ||
          impl_->gl_requested_sequence != frame.sequence) {
        impl_->gl_requested_sequence = frame.sequence;
        should_redraw = true;
      }
    }
    if (should_redraw) {
      (*impl_->stream)->window().request_redraw_now();
    }
    return result;
  }
  if ((*impl_->stream)->get_native_video_enabled()) {
    (*impl_->stream)->set_native_video_enabled(false);
    (*impl_->stream)->set_has_frame(false);
    (*impl_->stream)->set_frame(slint::Image{});
    impl_->displayed_frame_sequence = 0;
    impl_->seeded_frame_sequence = 0;
    std::lock_guard lock(impl_->gl_mutex);
    impl_->gl_redraw_pending = false;
  }
  if (!frame.nv12 && impl_->gl_use_pixel_buffers) {
    // Native submissions intentionally release the session's CPU buffers.
    // Recover the retained frame so even a static remote desktop can switch
    // immediately; subsequent decode callbacks will supply CPU frames.
    auto pixels = std::make_shared<std::vector<unsigned char>>();
    if (impl_->renderer->CopyLatestNv12(impl_->remote_id, pixels.get(),
                                      &frame.width, &frame.height)) {
      frame.nv12 = std::move(pixels);
    }
  }
#endif

  const size_t nv12_size =
      static_cast<size_t>(frame.width) * frame.height * 3 / 2;
  if (!frame.nv12 || frame.width <= 0 || frame.height <= 0 ||
      frame.nv12->size() < nv12_size) {
#if defined(_WIN32)
    impl_->software_area.reset();
#endif
    (*impl_->stream)->set_has_frame(false);
    return result;
  }
  if (impl_->displayed_frame_sequence == frame.sequence) {
#if defined(_WIN32)
    if (texture_id || !impl_->SoftwareAreaChanged()) return result;
#else
    return result;
#endif
  }

#if defined(_WIN32)
  if (texture_id == 0) {
    impl_->software_area = impl_->SoftwareArea();
    if (auto image = impl_->ScaleSoftwareFrame(frame, *impl_->software_area)) {
      impl_->PresentPixels(frame, std::move(*image), result);
      return result;
    }
  } else {
    impl_->software_area.reset();
  }
#endif

  const auto window_size = (*impl_->stream)->window().size();
  const VideoRenderSize render_size = FitVideoToRenderArea(
      frame.width, frame.height, static_cast<int>(window_size.width),
      static_cast<int>(window_size.height));
  const uint8_t* y_plane = frame.nv12->data();
  const uint8_t* uv_plane =
      frame.nv12->data() + static_cast<size_t>(frame.width) * frame.height;
  int output_width = frame.width;
  int output_height = frame.height;

  if (render_size.width > 0 && render_size.height > 0 &&
      (render_size.width != frame.width ||
       render_size.height != frame.height)) {
    const size_t scaled_nv12_size =
        static_cast<size_t>(render_size.width) * render_size.height * 3 / 2;
    impl_->scaled_video_frame.resize(scaled_nv12_size);
    uint8_t* scaled_y = impl_->scaled_video_frame.data();
    uint8_t* scaled_uv =
        scaled_y + static_cast<size_t>(render_size.width) * render_size.height;
    if (ScaleNv12ViaI420(y_plane, frame.width, uv_plane, frame.width,
                         frame.width, frame.height, scaled_y, render_size.width,
                         scaled_uv, render_size.width, render_size.width,
                         render_size.height, libyuv::kFilterBox,
                         &impl_->scaled_video_frame_scratch) == 0) {
      y_plane = scaled_y;
      uv_plane = scaled_uv;
      output_width = render_size.width;
      output_height = render_size.height;
    }
  }

#if !defined(__APPLE__) && !defined(__OHOS__)
  if (texture_id != 0) {
    impl_->gl_conversion_frame.resize(static_cast<size_t>(output_width) *
                                      output_height * 4);
    if (libyuv::NV12ToABGR(y_plane, output_width, uv_plane, output_width,
                           impl_->gl_conversion_frame.data(), output_width * 4,
                           output_width, output_height) != 0) {
      return result;
    }
    {
      std::lock_guard lock(impl_->gl_mutex);
      if (impl_->gl_texture == 0) {
        return result;
      }
      texture_id = impl_->gl_texture;
      impl_->gl_pending_frame.swap(impl_->gl_conversion_frame);
      impl_->gl_pending_size = {output_width, output_height};
      // BeforeRendering can consume only the latest queued upload.
      impl_->gl_pending_sequence = frame.sequence;
      impl_->gl_pending_timing = frame.timing;
    }
    const VideoRenderSize output_size{output_width, output_height};
    if (impl_->gl_image_size != output_size) {
      (*impl_->stream)
          ->set_frame(slint::Image::create_from_borrowed_gl_2d_rgba_texture(
              texture_id,
              slint::Size<uint32_t>{static_cast<uint32_t>(output_width),
                                    static_cast<uint32_t>(output_height)}));
      impl_->gl_image_size = output_size;
    }
    (*impl_->stream)->set_has_frame(true);
    ClearReceiving(**impl_->stream);
    (*impl_->stream)->window().request_redraw_now();
    result.width = frame.width;
    result.height = frame.height;
    return result;
  }
#endif

  slint::SharedPixelBuffer<slint::Rgb8Pixel> pixels(output_width,
                                                    output_height);
  if (libyuv::NV12ToRAW(y_plane, output_width, uv_plane, output_width,
                        reinterpret_cast<uint8_t*>(pixels.begin()),
                        output_width * 3, output_width, output_height) != 0) {
    return result;
  }

  impl_->PresentPixels(frame, slint::Image(std::move(pixels)), result);
  return result;
}

template <typename Window>
void SlintVideoPresenter<Window>::Detach() {
  impl_->renderer->SetSelectedStream({});
#if defined(_WIN32)
  impl_->software_area.reset();
#endif
#if defined(__APPLE__)
  if (auto* metal_renderer =
          dynamic_cast<MacMetalVideoRenderer*>(impl_->renderer.get())) {
    metal_renderer->Detach();
  }
  impl_->attachment_attempts = 0;
  impl_->skip_attachment_once = false;
#endif
  impl_->stream = nullptr;
  impl_->dirty_callback = {};
}

template class SlintVideoPresenter<ui::StreamWindow>;
template class SlintVideoPresenter<ui::DisplayWindow>;

}  // namespace crossdesk
