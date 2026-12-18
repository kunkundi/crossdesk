#include "platform/common/gui/opengl_video_renderer.h"

#if !defined(_WIN32) && !defined(__linux__)
#error "OpenGlVideoRenderer is only available on Windows and Linux"
#endif

#if defined(_WIN32)
#include <windows.h>
#include "platform/windows/gui/d3d11_opengl_video.h"
#elif defined(__linux__)
#include <dlfcn.h>
#endif

#include <GL/gl.h>
#include <GL/glext.h>
#if defined(_WIN32)
#include <GL/wglext.h>
#elif defined(__linux__)
#include <GL/glx.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include "rd_log.h"
#include "platform/common/gui/cuda_opengl_interop.h"
#include "platform/common/gui/native_video_frame_ref.h"
#if defined(USE_CUDA) && USE_CUDA &&                                      \
    (defined(_WIN32) ||                                                  \
     (defined(__linux__) && (defined(__x86_64__) || defined(__amd64__))))
#define CROSSDESK_OPENGL_CUDA_INTEROP 1
#else
#define CROSSDESK_OPENGL_CUDA_INTEROP 0
#endif

namespace crossdesk {
namespace {

constexpr size_t kFrameSlotCount = 3;
#if defined(_WIN32)
// Leave room in the D3D11 decoder's four-texture pool for the frame being
// uploaded and the next decode. A larger queue can trigger CPU readback.
constexpr size_t kMaxPendingFrames = 2;
constexpr auto kCatchUpBudget = std::chrono::milliseconds(50);
// Allow one late 60 Hz refresh, but don't spend the entire budget on one frame.
constexpr auto kMaxBurstFrameAge = kCatchUpBudget / 2;
#else
constexpr size_t kMaxPendingFrames = 1;
#endif
#if CROSSDESK_OPENGL_CUDA_INTEROP
constexpr size_t kCudaUploadSlotCount = 3;

#endif

enum class SlotUse {
  available,
  pending,
  uploading,
};

struct FrameSlot {
  std::vector<unsigned char> bytes;
  NativeVideoFrameRef native_frame;
  int width = 0;
  int height = 0;
  std::string remote_id;
  uint64_t sequence = 0;
  VideoLatencyFrame timing;
  SlotUse use = SlotUse::available;
  bool valid = false;
  bool burst_eligible = false;
};

struct SharedFrameState {
  mutable std::mutex mutex;
  std::array<FrameSlot, kFrameSlotCount> slots;
  std::string selected_stream;
  uint64_t next_sequence = 1;
  uint64_t selection_start_sequence = 1;
  std::atomic<bool> suspended{false};
#if defined(_WIN32)
  using Clock = VideoLatencyFrame::Clock;
  Clock::time_point catch_up_deadline{};
  Clock::time_point last_backlog{};
  uint64_t next_in_burst = 0;
#endif

  // Called with mutex held. Never reuse an uploading slot or let a cached
  // snapshot displace a live frame.
  FrameSlot *WritableSlot(bool live, const VideoLatencyFrame &timing) {
    FrameSlot *available = nullptr;
    FrameSlot *oldest_pending = nullptr;
    size_t pending = 0;
    for (auto &slot : slots) {
      if (!live && slot.valid && slot.remote_id == selected_stream &&
          slot.use != SlotUse::available) {
        return nullptr;
      }
      if (slot.use == SlotUse::pending) {
        ++pending;
        if (!oldest_pending || slot.sequence < oldest_pending->sequence) {
          oldest_pending = &slot;
        }
      } else if (slot.use == SlotUse::available &&
                 (!available || !slot.valid ||
                  (available->valid && slot.sequence < available->sequence))) {
        available = &slot;
      }
    }
    auto *target = available && pending < kMaxPendingFrames
                       ? available
                       : oldest_pending;
    if (!target) {
      timing.MarkStage(VideoFrameStage::busy);
      return nullptr;
    }
    // Overflow means we are already behind, even if the remaining pair is
    // young. Draw the newest frame on the next pass.
    target->burst_eligible = live && target->use != SlotUse::pending;
    if (target->use == SlotUse::pending) {
      target->timing.MarkStage(VideoFrameStage::replaced);
    }
    return target;
  }

  void DiscardOlderFrames(uint64_t sequence) {
    for (auto &slot : slots) {
      if (slot.valid && slot.use != SlotUse::uploading &&
          slot.remote_id == selected_stream && slot.sequence < sequence) {
        if (slot.use == SlotUse::pending) {
          slot.timing.MarkStage(VideoFrameStage::replaced);
        }
        slot.use = SlotUse::available;
        slot.valid = false;
        slot.native_frame.Reset();
      }
    }
  }

  void Queue(FrameSlot &slot, int width, int height,
             const VideoLatencyFrame &timing) {
    slot.width = width;
    slot.height = height;
    slot.remote_id = selected_stream;
    slot.sequence = next_sequence++;
    slot.timing = timing;
    slot.use = SlotUse::pending;
    slot.valid = true;
    timing.MarkStage(VideoFrameStage::accepted);
    if (suspended.load(std::memory_order_relaxed)) DiscardOlderFrames(slot.sequence);
  }

  size_t NextPendingSlot(
      std::string_view remote_id,
      [[maybe_unused]] VideoLatencyFrame::Clock::time_point query_started) {
    size_t newest = kFrameSlotCount;
    for (size_t i = 0; i < slots.size(); ++i) {
      if (!slots[i].valid || slots[i].use != SlotUse::pending ||
          slots[i].remote_id != remote_id) {
        continue;
      }
      if (newest == kFrameSlotCount) {
        newest = i;
        continue;
      }
#if defined(_WIN32)
      // At most two slots are pending. Slint's HasPendingFrame check
      // schedules the next draw even if no more decoder callbacks arrive.
      size_t older = i;
      if (slots[i].sequence > slots[newest].sequence) {
        older = newest;
        newest = i;
      }
      const auto &first = slots[older];
      const auto &last = slots[newest];
#if CROSSDESK_OPENGL_CUDA_INTEROP
      // Two displays can have identical dimensions and share the same peer ID.
      // Never replay the previous decoder's frame as part of a two-frame burst.
      const auto *previous = first.native_frame.Get();
      const auto *latest = last.native_frame.Get();
      if (previous && latest && previous->type == MiniRtcNativeVideoFrameCudaNv12 &&
          latest->type == MiniRtcNativeVideoFrameCudaNv12 &&
          previous->payload.cuda_nv12.context != latest->payload.cuda_nv12.context) {
        catch_up_deadline = {};
        return newest;
      }
#endif
      const auto now = Clock::now();
      // A single pending frame followed by an arrival during the driver
      // wait is normal at matched refresh rates. Counting every such draw
      // as a backlog would periodically drop a frame even at steady FPS.
      const bool arrived_during_wait =
          query_started != Clock::time_point{} && last.burst_eligible &&
          first.timing.received_time <= query_started &&
          last.timing.received_time > query_started;
      if (now - last_backlog >= kCatchUpBudget) catch_up_deadline = {};
      if (arrived_during_wait) {
        if (now < catch_up_deadline) catch_up_deadline = {};
      } else {
        if (catch_up_deadline == Clock::time_point{}) {
          catch_up_deadline = now + kCatchUpBudget;
        }
        last_backlog = now;
      }
      if (catch_up_deadline != Clock::time_point{} && now >= catch_up_deadline) {
        return newest;
      }
      // For an ordered burst already in progress, check the lone frame's
      // age at draw entry as before. A slow swap must still expire it.
      const bool continuing_burst =
          arrived_during_wait && first.sequence == next_in_burst;
      const auto selected_at =
          continuing_burst && now - query_started <= kMaxBurstFrameAge
              ? query_started
              : now;
      if (first.burst_eligible && last.burst_eligible &&
          first.width == last.width && first.height == last.height &&
          first.timing.received_time <= last.timing.received_time &&
          last.timing.received_time <= now &&
          selected_at - first.timing.received_time <= kMaxBurstFrameAge) {
        if (!arrived_during_wait || continuing_burst) {
          next_in_burst = last.sequence;
        }
        return older;
      }
      return newest;
#endif
    }
#if defined(_WIN32)
    // A burst drained in time can start afresh. Once the deadline expires,
    // require a quiet interval so sustained overload cannot keep restarting
    // ordered playback after each skipped frame.
    if (newest != kFrameSlotCount && catch_up_deadline != Clock::time_point{} &&
        Clock::now() < catch_up_deadline) {
      catch_up_deadline = {};
    }
#endif
    return newest;
  }
};

template <typename T> bool LoadOpenGlFunction(T *function, const char *name) {
#if defined(_WIN32)
  PROC address = wglGetProcAddress(name);
  if (address == nullptr || address == reinterpret_cast<PROC>(1) ||
      address == reinterpret_cast<PROC>(2) ||
      address == reinterpret_cast<PROC>(3) ||
      address == reinterpret_cast<PROC>(-1)) {
    HMODULE module = GetModuleHandleW(L"opengl32.dll");
    address = module ? GetProcAddress(module, name) : nullptr;
  }
  *function = reinterpret_cast<T>(address);
#elif defined(__linux__)
  void *address = dlsym(RTLD_DEFAULT, name);
  if (address == nullptr) {
    address = reinterpret_cast<void *>(
        glXGetProcAddressARB(reinterpret_cast<const GLubyte *>(name)));
  }
  *function = reinterpret_cast<T>(address);
#endif
  return *function != nullptr;
}

struct OpenGlFunctions {
  PFNGLACTIVETEXTUREPROC active_texture = nullptr;
  PFNGLATTACHSHADERPROC attach_shader = nullptr;
  PFNGLBINDBUFFERPROC bind_buffer = nullptr;
  PFNGLBUFFERDATAPROC buffer_data = nullptr;
  PFNGLCOMPILESHADERPROC compile_shader = nullptr;
  PFNGLCREATEPROGRAMPROC create_program = nullptr;
  PFNGLCREATESHADERPROC create_shader = nullptr;
  PFNGLDELETEBUFFERSPROC delete_buffers = nullptr;
  PFNGLDELETEPROGRAMPROC delete_program = nullptr;
  PFNGLDELETESHADERPROC delete_shader = nullptr;
  PFNGLDISABLEVERTEXATTRIBARRAYPROC disable_vertex_attrib_array = nullptr;
  PFNGLENABLEVERTEXATTRIBARRAYPROC enable_vertex_attrib_array = nullptr;
  PFNGLGENBUFFERSPROC gen_buffers = nullptr;
  PFNGLGETATTRIBLOCATIONPROC get_attrib_location = nullptr;
  PFNGLGETPROGRAMINFOLOGPROC get_program_info_log = nullptr;
  PFNGLGETPROGRAMIVPROC get_program_iv = nullptr;
  PFNGLGETSHADERINFOLOGPROC get_shader_info_log = nullptr;
  PFNGLGETSHADERIVPROC get_shader_iv = nullptr;
  PFNGLGETUNIFORMLOCATIONPROC get_uniform_location = nullptr;
  PFNGLGETVERTEXATTRIBIVPROC get_vertex_attrib_iv = nullptr;
  PFNGLGETVERTEXATTRIBPOINTERVPROC get_vertex_attrib_pointer_v = nullptr;
  PFNGLLINKPROGRAMPROC link_program = nullptr;
  PFNGLSHADERSOURCEPROC shader_source = nullptr;
  PFNGLUNIFORM1FPROC uniform_1f = nullptr;
  PFNGLUNIFORM1IPROC uniform_1i = nullptr;
  PFNGLUNIFORM2FPROC uniform_2f = nullptr;
  PFNGLUNIFORM4FPROC uniform_4f = nullptr;
  PFNGLUSEPROGRAMPROC use_program = nullptr;
  PFNGLVERTEXATTRIBPOINTERPROC vertex_attrib_pointer = nullptr;
  PFNGLGENVERTEXARRAYSPROC gen_vertex_arrays = nullptr;
  PFNGLDELETEVERTEXARRAYSPROC delete_vertex_arrays = nullptr;
  PFNGLBINDVERTEXARRAYPROC bind_vertex_array = nullptr;
  PFNGLGENFRAMEBUFFERSPROC gen_framebuffers = nullptr;
  PFNGLDELETEFRAMEBUFFERSPROC delete_framebuffers = nullptr;
  PFNGLBINDFRAMEBUFFERPROC bind_framebuffer = nullptr;
  PFNGLFRAMEBUFFERTEXTURE2DPROC framebuffer_texture_2d = nullptr;
  PFNGLCHECKFRAMEBUFFERSTATUSPROC check_framebuffer_status = nullptr;
#if CROSSDESK_OPENGL_CUDA_INTEROP
  PFNGLFENCESYNCPROC fence_sync = nullptr;
  PFNGLCLIENTWAITSYNCPROC client_wait_sync = nullptr;
  PFNGLDELETESYNCPROC delete_sync = nullptr;
#endif

  bool Load() {
    return LoadOpenGlFunction(&active_texture, "glActiveTexture") &&
           LoadOpenGlFunction(&attach_shader, "glAttachShader") &&
           LoadOpenGlFunction(&bind_buffer, "glBindBuffer") &&
           LoadOpenGlFunction(&buffer_data, "glBufferData") &&
           LoadOpenGlFunction(&compile_shader, "glCompileShader") &&
           LoadOpenGlFunction(&create_program, "glCreateProgram") &&
           LoadOpenGlFunction(&create_shader, "glCreateShader") &&
           LoadOpenGlFunction(&delete_buffers, "glDeleteBuffers") &&
           LoadOpenGlFunction(&delete_program, "glDeleteProgram") &&
           LoadOpenGlFunction(&delete_shader, "glDeleteShader") &&
           LoadOpenGlFunction(&disable_vertex_attrib_array,
                              "glDisableVertexAttribArray") &&
           LoadOpenGlFunction(&enable_vertex_attrib_array,
                              "glEnableVertexAttribArray") &&
           LoadOpenGlFunction(&gen_buffers, "glGenBuffers") &&
           LoadOpenGlFunction(&get_attrib_location, "glGetAttribLocation") &&
           LoadOpenGlFunction(&get_program_info_log, "glGetProgramInfoLog") &&
           LoadOpenGlFunction(&get_program_iv, "glGetProgramiv") &&
           LoadOpenGlFunction(&get_shader_info_log, "glGetShaderInfoLog") &&
           LoadOpenGlFunction(&get_shader_iv, "glGetShaderiv") &&
           LoadOpenGlFunction(&get_uniform_location, "glGetUniformLocation") &&
           LoadOpenGlFunction(&get_vertex_attrib_iv, "glGetVertexAttribiv") &&
           LoadOpenGlFunction(&get_vertex_attrib_pointer_v,
                              "glGetVertexAttribPointerv") &&
           LoadOpenGlFunction(&link_program, "glLinkProgram") &&
           LoadOpenGlFunction(&shader_source, "glShaderSource") &&
           LoadOpenGlFunction(&uniform_1f, "glUniform1f") &&
           LoadOpenGlFunction(&uniform_1i, "glUniform1i") &&
           LoadOpenGlFunction(&uniform_2f, "glUniform2f") &&
           LoadOpenGlFunction(&uniform_4f, "glUniform4f") &&
           LoadOpenGlFunction(&use_program, "glUseProgram") &&
           LoadOpenGlFunction(&vertex_attrib_pointer, "glVertexAttribPointer");
  }

  bool LoadFramebufferFunctions() {
    return LoadOpenGlFunction(&gen_framebuffers, "glGenFramebuffers") &&
           LoadOpenGlFunction(&delete_framebuffers, "glDeleteFramebuffers") &&
           LoadOpenGlFunction(&bind_framebuffer, "glBindFramebuffer") &&
           LoadOpenGlFunction(&framebuffer_texture_2d, "glFramebufferTexture2D") &&
           LoadOpenGlFunction(&check_framebuffer_status,
                              "glCheckFramebufferStatus");
  }

  bool LoadVertexArrayFunctions() {
    return LoadOpenGlFunction(&gen_vertex_arrays, "glGenVertexArrays") &&
           LoadOpenGlFunction(&delete_vertex_arrays, "glDeleteVertexArrays") &&
           LoadOpenGlFunction(&bind_vertex_array, "glBindVertexArray");
  }

#if CROSSDESK_OPENGL_CUDA_INTEROP
  bool LoadSyncFunctions() {
    return LoadOpenGlFunction(&fence_sync, "glFenceSync") &&
           LoadOpenGlFunction(&client_wait_sync, "glClientWaitSync") &&
           LoadOpenGlFunction(&delete_sync, "glDeleteSync");
  }
#endif
};

GLuint CompileShader(const OpenGlFunctions &gl, GLenum type,
                     const char *source) {
  const GLuint shader = gl.create_shader(type);
  if (shader == 0) {
    return 0;
  }
  gl.shader_source(shader, 1, &source, nullptr);
  gl.compile_shader(shader);

  GLint compiled = GL_FALSE;
  gl.get_shader_iv(shader, GL_COMPILE_STATUS, &compiled);
  if (compiled == GL_TRUE) {
    return shader;
  }

  GLint log_length = 0;
  gl.get_shader_iv(shader, GL_INFO_LOG_LENGTH, &log_length);
  std::string log(static_cast<size_t>(std::max(log_length, 1)), '\0');
  GLsizei written = 0;
  gl.get_shader_info_log(shader, static_cast<GLsizei>(log.size()), &written,
                         log.data());
  if (written >= 0 && static_cast<size_t>(written) < log.size()) {
    log.resize(static_cast<size_t>(written));
  }
  LOG_ERROR("OpenGL NV12 {} shader compilation failed: {}",
            type == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
  gl.delete_shader(shader);
  return 0;
}

bool IsEnabled(GLenum capability) { return glIsEnabled(capability) == GL_TRUE; }

bool HasOpenGlExtension(const char *extensions, const char *extension) {
  if (!extensions) {
    return false;
  }
  const size_t length = std::strlen(extension);
  for (const char *match = std::strstr(extensions, extension); match;
       match = std::strstr(match + length, extension)) {
    if ((match == extensions || match[-1] == ' ') &&
        (match[length] == '\0' || match[length] == ' ')) {
      return true;
    }
  }
  return false;
}

void RestoreCapability(GLenum capability, bool enabled) {
  if (enabled) {
    glEnable(capability);
  } else {
    glDisable(capability);
  }
}

struct VertexAttribState {
  GLint enabled = GL_FALSE;
  GLint size = 4;
  GLint stride = 0;
  GLint type = GL_FLOAT;
  GLint normalized = GL_FALSE;
  GLint buffer = 0;
  void *pointer = nullptr;
};

VertexAttribState CaptureVertexAttrib(const OpenGlFunctions &gl, GLuint index) {
  VertexAttribState state;
  gl.get_vertex_attrib_iv(index, GL_VERTEX_ATTRIB_ARRAY_ENABLED,
                          &state.enabled);
  gl.get_vertex_attrib_iv(index, GL_VERTEX_ATTRIB_ARRAY_SIZE, &state.size);
  gl.get_vertex_attrib_iv(index, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &state.stride);
  gl.get_vertex_attrib_iv(index, GL_VERTEX_ATTRIB_ARRAY_TYPE, &state.type);
  gl.get_vertex_attrib_iv(index, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED,
                          &state.normalized);
  gl.get_vertex_attrib_iv(index, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING,
                          &state.buffer);
  gl.get_vertex_attrib_pointer_v(index, GL_VERTEX_ATTRIB_ARRAY_POINTER,
                                 &state.pointer);
  return state;
}

void RestoreVertexAttrib(const OpenGlFunctions &gl, GLuint index,
                         const VertexAttribState &state) {
  if (state.buffer != 0 || state.pointer != nullptr) {
    gl.bind_buffer(GL_ARRAY_BUFFER, static_cast<GLuint>(state.buffer));
    gl.vertex_attrib_pointer(index, state.size, static_cast<GLenum>(state.type),
                             static_cast<GLboolean>(state.normalized),
                             state.stride, state.pointer);
  }
  if (state.enabled == GL_TRUE) {
    gl.enable_vertex_attrib_array(index);
  } else {
    gl.disable_vertex_attrib_array(index);
  }
}

} // namespace

struct OpenGlVideoRenderer::Impl {
  OpenGlFunctions gl;
  std::shared_ptr<SharedFrameState> frames =
      std::make_shared<SharedFrameState>();
  std::atomic<bool> ready{false};
  GLuint program = 0;
  GLuint vertex_buffer = 0;
  GLuint vertex_array = 0;
  bool modern_gl = false;
  bool select_after_query = false;
  GLuint y_texture = 0;
  GLuint uv_texture = 0;
  GLint position_location = -1;
  GLint texcoord_location = -1;
  GLint y_texture_location = -1;
  GLint uv_texture_location = -1;
  GLint target_size_location = -1;
  GLint video_rect_location = -1;
  GLint corner_radius_location = -1;
  GLint video_enabled_location = -1;
  GLint source_size_location = -1;
  GLint filter_direction_location = -1;
  GLint packed_video_location = -1;
  GLint rgb_video_location = -1;
#if defined(_WIN32)
  D3D11OpenGlVideo d3d_video;
  GLuint displayed_d3d_texture = 0;
  std::atomic<bool> d3d_cpu_fallback{false};
  HWND swap_window = nullptr;
  PFNWGLGETSWAPINTERVALEXTPROC get_swap_interval = nullptr;
  PFNWGLSWAPINTERVALEXTPROC set_swap_interval = nullptr;
  std::optional<int> saved_swap_interval;
#endif
  GLuint scale_framebuffer = 0;
  std::array<GLuint, 2> scale_textures{};
  std::array<std::pair<int, int>, 2> scale_sizes{};
  uint64_t scaled_sequence = 0;
  bool scaling_available = false;
  GLenum framebuffer_target = GL_FRAMEBUFFER;
  GLenum framebuffer_binding = GL_FRAMEBUFFER_BINDING;
  std::array<int, 4> logged_render_size{};
  int texture_width = 0;
  int texture_height = 0;
  int cpu_texture_width = 0;
  int cpu_texture_height = 0;
  bool pixel_unpack_buffer_available = false;
  bool unpack_subimage_available = false;
  uint64_t uploaded_sequence = 0;
  VideoLatencyFrame uploaded_timing;

#if CROSSDESK_OPENGL_CUDA_INTEROP
  enum class CudaUploadResult {
    ready,
    busy,
    unavailable,
  };

  struct CudaUploadSlot {
    GLuint buffer = 0;
    GLuint y_texture = 0;
    GLuint uv_texture = 0;
    size_t capacity = 0;
    int texture_width = 0;
    int texture_height = 0;
    CudaOpenGlVideoBuffer *resource = nullptr;
    void *context = nullptr;
    GLsync fence = nullptr;
  };

  std::array<CudaUploadSlot, kCudaUploadSlotCount> cuda_upload_slots;
  size_t next_cuda_upload_slot = 0;
  size_t displayed_cuda_upload_slot = kCudaUploadSlotCount;
  bool cuda_interop_disabled = false;
  std::atomic<bool> cuda_cpu_fallback{false};
  bool cuda_native_logged = false;
  bool cuda_fallback_logged = false;
  uint64_t cuda_busy_upload_attempts = 0;

  void DisableCudaInterop() {
    cuda_interop_disabled = true;
    cuda_cpu_fallback.store(true, std::memory_order_release);
  }

  bool IsCudaSlotAvailable(CudaUploadSlot &slot) {
    if (!slot.fence) {
      return true;
    }
    const GLenum wait_result =
        gl.client_wait_sync(slot.fence, 0, 0);
    if (wait_result == GL_WAIT_FAILED) {
      LOG_WARN("CUDA/OpenGL glClientWaitSync failed, error={}", glGetError());
      DisableCudaInterop();
      return false;
    }
    if (wait_result != GL_ALREADY_SIGNALED &&
        wait_result != GL_CONDITION_SATISFIED) {
      return false;
    }
    gl.delete_sync(slot.fence);
    slot.fence = nullptr;
    return true;
  }

  void ReleaseCudaInterop() {
    bool has_gl_resources = false;
    for (const auto &slot : cuda_upload_slots) {
      has_gl_resources = has_gl_resources || slot.buffer != 0 || slot.fence;
    }
    if (has_gl_resources) {
      const auto start = std::chrono::steady_clock::now();
      glFinish();
      const auto elapsed = std::chrono::steady_clock::now() - start;
      if (elapsed >= std::chrono::milliseconds(50)) {
        LOG_WARN("Slow CUDA/OpenGL teardown: glFinish took {} ms",
                 std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
      }
    }
    for (auto &slot : cuda_upload_slots) {
      if (slot.fence && gl.delete_sync) {
        gl.delete_sync(slot.fence);
        slot.fence = nullptr;
      }
    }

    for (auto &slot : cuda_upload_slots) {
      DestroyCudaOpenGlVideoBuffer(slot.resource);
      if (slot.buffer != 0 && gl.delete_buffers) {
        gl.delete_buffers(1, &slot.buffer);
      }
      if (slot.y_texture != 0) {
        glDeleteTextures(1, &slot.y_texture);
      }
      if (slot.uv_texture != 0) {
        glDeleteTextures(1, &slot.uv_texture);
      }
      slot = {};
    }
    next_cuda_upload_slot = 0;
    displayed_cuda_upload_slot = kCudaUploadSlotCount;
  }

  // A PBO belongs to the GL context, but its registration belongs to one
  // decoder. Rebind only a completed slot, leaving in-flight draws alone.
  bool RetireCudaRegistration(CudaUploadSlot &slot) {
    const auto result = TryReleaseCudaOpenGlVideoBuffer(slot.resource);
    if (result == CudaBufferRelease::failed) DisableCudaInterop();
    if (result != CudaBufferRelease::released) return false;
    slot.context = nullptr;
    return true;
  }

  void TrimIdleCudaUploads() {
    for (auto &slot : cuda_upload_slots) {
      if (cuda_interop_disabled) break;
      if (!slot.resource || !IsCudaSlotAvailable(slot) ||
          !RetireCudaRegistration(slot)) continue;
      // Only the displayed texture pair is needed to repaint a static desktop.
      gl.delete_buffers(1, &slot.buffer);
      slot.buffer = 0;
      slot.capacity = 0;
      if (displayed_cuda_upload_slot >= cuda_upload_slots.size() ||
          &slot != &cuda_upload_slots[displayed_cuda_upload_slot]) {
        glDeleteTextures(1, &slot.y_texture);
        glDeleteTextures(1, &slot.uv_texture);
        slot = {};
      }
    }
  }

  bool PrepareCudaSlot(CudaUploadSlot &slot, size_t required_size,
                       const MiniRtcNativeVideoFrame *frame) {
    if (slot.buffer == 0) {
      gl.gen_buffers(1, &slot.buffer);
    }
    if (slot.buffer == 0) {
      LOG_WARN("CUDA/OpenGL glGenBuffers failed, error={}", glGetError());
      return false;
    }

    if (slot.capacity < required_size) {
      GLint previous_unpack_buffer = 0;
      glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &previous_unpack_buffer);
      gl.bind_buffer(GL_PIXEL_UNPACK_BUFFER, slot.buffer);
      gl.buffer_data(GL_PIXEL_UNPACK_BUFFER,
                     static_cast<GLsizeiptr>(required_size), nullptr,
                     GL_STREAM_DRAW);
      gl.bind_buffer(GL_PIXEL_UNPACK_BUFFER,
                     static_cast<GLuint>(previous_unpack_buffer));
      const GLenum buffer_error = glGetError();
      if (buffer_error != GL_NO_ERROR) {
        LOG_WARN("CUDA/OpenGL glBufferData failed, error={}", buffer_error);
        return false;
      }
      slot.capacity = required_size;
    }

    if (!slot.resource) {
      slot.resource = CreateCudaOpenGlVideoBuffer(frame, slot.buffer);
      if (slot.resource) slot.context = frame->payload.cuda_nv12.context;
    }
    return slot.resource != nullptr;
  }

  bool PrepareCudaTextures(CudaUploadSlot &slot) {
    const bool needs_configuration =
        slot.y_texture == 0 || slot.uv_texture == 0;
    if (slot.y_texture == 0) {
      glGenTextures(1, &slot.y_texture);
    }
    if (slot.uv_texture == 0) {
      glGenTextures(1, &slot.uv_texture);
    }
    if (slot.y_texture == 0 || slot.uv_texture == 0) {
      return false;
    }
    if (!needs_configuration) {
      return true;
    }
    for (const auto [unit, texture] :
         {std::pair{GL_TEXTURE0, slot.y_texture},
          std::pair{GL_TEXTURE1, slot.uv_texture}}) {
      gl.active_texture(unit);
      glBindTexture(GL_TEXTURE_2D, texture);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    return glGetError() == GL_NO_ERROR;
  }

  CudaUploadResult CopyCudaFrameToUploadBuffer(
      const NativeVideoFrameRef &native_frame, size_t *upload_slot_index) {
    const MiniRtcNativeVideoFrame *frame = native_frame.Get();
    if (!upload_slot_index || !frame || !frame->payload.cuda_nv12.context ||
        cuda_interop_disabled) {
      return CudaUploadResult::unavailable;
    }

    const size_t packed_size =
        static_cast<size_t>(frame->width) * frame->height * 3U / 2U;
    const auto previous_context = displayed_cuda_upload_slot < cuda_upload_slots.size()
        ? cuda_upload_slots[displayed_cuda_upload_slot].context : nullptr;
    const bool switching = previous_context && previous_context != frame->payload.cuda_nv12.context;
    const auto start = switching ? std::chrono::steady_clock::now()
                                 : std::chrono::steady_clock::time_point{};
    size_t selected_index = kCudaUploadSlotCount;
    for (size_t offset = 0; offset < cuda_upload_slots.size(); ++offset) {
      const size_t index =
          (next_cuda_upload_slot + offset) % cuda_upload_slots.size();
      auto &slot = cuda_upload_slots[index];
      const bool rebind = slot.resource &&
          (slot.context != frame->payload.cuda_nv12.context || slot.capacity < packed_size);
      if (IsCudaSlotAvailable(slot) && (!rebind || RetireCudaRegistration(slot))) {
        selected_index = index;
        break;
      }
      if (cuda_interop_disabled) {
        return CudaUploadResult::unavailable;
      }
    }
    if (selected_index == kCudaUploadSlotCount) {
      ++cuda_busy_upload_attempts;
      if (cuda_busy_upload_attempts == 1 || cuda_busy_upload_attempts % 300 == 0) {
        LOG_WARN("CUDA/OpenGL upload ring was busy on {} upload attempts",
                 cuda_busy_upload_attempts);
      }
      return CudaUploadResult::busy;
    }

    CudaUploadSlot &slot = cuda_upload_slots[selected_index];
    if (!PrepareCudaSlot(slot, packed_size, frame) ||
        UploadCudaFrameToOpenGlBuffer(slot.resource, frame) != 0) {
      DisableCudaInterop();
      return CudaUploadResult::unavailable;
    }

    *upload_slot_index = selected_index;
    next_cuda_upload_slot = (selected_index + 1) % cuda_upload_slots.size();
    if (switching) {
      const auto elapsed = std::chrono::steady_clock::now() - start;
      if (elapsed >= std::chrono::milliseconds(50)) {
        LOG_WARN("Slow CUDA/OpenGL context switch: upload took {} ms",
                 std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
      }
    }
    return CudaUploadResult::ready;
  }
#endif

  // The vertex buffer and program are shared with the final underlay draw.
  void DrawVideo(GLuint y, GLuint uv, int source_width, int source_height,
                 int target_width, int target_height, int video_x, int video_y,
                 int video_width, int video_height, int corner_radius,
                 bool enabled, bool packed, float filter_x = 0.0f,
                 float filter_y = 0.0f) {
    gl.active_texture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, y);
    gl.active_texture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, uv);
    gl.uniform_2f(source_size_location, static_cast<GLfloat>(source_width),
                  static_cast<GLfloat>(source_height));
    gl.uniform_2f(target_size_location, static_cast<GLfloat>(target_width),
                  static_cast<GLfloat>(target_height));
    gl.uniform_4f(video_rect_location, static_cast<GLfloat>(video_x),
                  static_cast<GLfloat>(video_y), static_cast<GLfloat>(video_width),
                  static_cast<GLfloat>(video_height));
    gl.uniform_1f(corner_radius_location, static_cast<GLfloat>(corner_radius));
    gl.uniform_1f(video_enabled_location, enabled ? 1.0f : 0.0f);
    gl.uniform_1f(packed_video_location, packed ? 1.0f : 0.0f);
    gl.uniform_2f(filter_direction_location, filter_x, filter_y);
    glViewport(0, 0, target_width, target_height);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  }

  bool PrepareScaleTarget(size_t index, int width, int height) {
    gl.active_texture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, scale_textures[index]);
    if (scale_sizes[index] != std::pair{width, height}) {
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA,
                   GL_UNSIGNED_BYTE, nullptr);
      scale_sizes[index] = {width, height};
    }
    gl.framebuffer_texture_2d(framebuffer_target, GL_COLOR_ATTACHMENT0,
                              GL_TEXTURE_2D, scale_textures[index], 0);
    return gl.check_framebuffer_status(framebuffer_target) ==
               GL_FRAMEBUFFER_COMPLETE &&
           glGetError() == GL_NO_ERROR;
  }

  bool ScaleVideo(GLuint y, GLuint uv, int width, int height, int output_width,
                  int output_height) {
    // A collapsing window can briefly present 4K video at e.g. 9 x 5.
    // Use the final linear draw instead of reallocating both intermediate
    // textures for every reduction pass on every incoming frame.
    if (!scaling_available || std::max(output_width, output_height) <= 64) {
      return false;
    }
    if (scaled_sequence == uploaded_sequence &&
        scale_sizes[1] == std::pair{output_width, output_height}) {
      return true;
    }

    GLint previous_framebuffer = 0;
    glGetIntegerv(framebuffer_binding, &previous_framebuffer);
    if (scale_framebuffer == 0) {
      gl.gen_framebuffers(1, &scale_framebuffer);
      glGenTextures(static_cast<GLsizei>(scale_textures.size()),
                      scale_textures.data());
      gl.active_texture(GL_TEXTURE0);
      for (const GLuint texture : scale_textures) {
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      }
    }
    // A CUDA upload may have left its PBO bound: nullptr below allocates empty
    // render targets and must never be interpreted as a PBO byte offset.
    if (pixel_unpack_buffer_available) {
      gl.bind_buffer(GL_PIXEL_UNPACK_BUFFER, 0);
    }
    gl.bind_framebuffer(framebuffer_target, scale_framebuffer);
    bool success = scale_framebuffer != 0 && scale_textures[0] != 0 &&
                   scale_textures[1] != 0;
    bool packed = false;
    while (success && (width != output_width || height != output_height)) {
      // Bound shader work without truncating the filter for very small windows.
      const int next_width = std::max(output_width, (width + 3) / 4);
      const int next_height = std::max(output_height, (height + 3) / 4);
      if (!PrepareScaleTarget(0, next_width, height)) {
        success = false;
        break;
      }
      DrawVideo(y, uv, width, height, next_width, height, 0, 0, next_width,
                height, 0, true, packed, 1.0f, 0.0f);
      if (!PrepareScaleTarget(1, next_width, next_height)) {
        success = false;
        break;
      }
      DrawVideo(scale_textures[0], uv, next_width, height, next_width,
                next_height, 0, 0, next_width, next_height, 0, true, true,
                0.0f, 1.0f);
      success = glGetError() == GL_NO_ERROR;
      y = scale_textures[1];
      width = next_width;
      height = next_height;
      packed = true;
    }
    gl.bind_framebuffer(framebuffer_target,
                         static_cast<GLuint>(previous_framebuffer));
    if (!success) {
      scaling_available = false;
      while (glGetError() != GL_NO_ERROR) {
      }
      LOG_WARN("OpenGL video downsampling unavailable; using linear sampling");
      return false;
    }
    scaled_sequence = uploaded_sequence;
    return true;
  }

  void ResetGlHandles() {
    program = 0;
    vertex_buffer = 0;
    vertex_array = 0;
    modern_gl = false;
    y_texture = 0;
    uv_texture = 0;
    position_location = -1;
    texcoord_location = -1;
    y_texture_location = -1;
    uv_texture_location = -1;
    target_size_location = -1;
    video_rect_location = -1;
    corner_radius_location = -1;
    video_enabled_location = -1;
    source_size_location = -1;
    filter_direction_location = -1;
    packed_video_location = -1;
    rgb_video_location = -1;
#if defined(_WIN32)
    displayed_d3d_texture = 0;
    d3d_cpu_fallback = false;
    swap_window = nullptr;
    saved_swap_interval.reset();
#endif
    scale_framebuffer = 0;
    scale_textures = {};
    scale_sizes = {};
    scaled_sequence = 0;
    scaling_available = false;
    logged_render_size = {};
    texture_width = 0;
    texture_height = 0;
    cpu_texture_width = 0;
    cpu_texture_height = 0;
    uploaded_sequence = 0;
#if CROSSDESK_OPENGL_CUDA_INTEROP
    displayed_cuda_upload_slot = kCudaUploadSlotCount;
#endif
  }
};

OpenGlVideoRenderer::OpenGlVideoRenderer()
    : impl_(std::make_unique<Impl>()) {}

OpenGlVideoRenderer::~OpenGlVideoRenderer() = default;

bool OpenGlVideoRenderer::Setup() {
  if (IsReady()) {
    return true;
  }
  impl_->ready.store(false, std::memory_order_release);
  impl_->ResetGlHandles();
#if defined(_WIN32)
  if (const HDC dc = wglGetCurrentDC();
      dc && LoadOpenGlFunction(&impl_->get_swap_interval, "wglGetSwapIntervalEXT") &&
      LoadOpenGlFunction(&impl_->set_swap_interval, "wglSwapIntervalEXT")) {
    impl_->swap_window = WindowFromDC(dc);
  }
#endif
  if (!impl_->gl.Load()) {
    LOG_WARN("OpenGL NV12 underlay unavailable: required functions missing");
    return false;
  }
  const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
  const bool is_gles = version && std::strstr(version, "OpenGL ES") != nullptr;
  int major = 0;
  int minor = 0;
  if (version) {
    std::sscanf(is_gles ? version + std::strlen("OpenGL ES ") : version,
                "%d.%d", &major, &minor);
  }
  // Slint may fall back from GLES to a desktop core context. In that context
  // VAO 0, legacy luminance textures and legacy shader inputs are not usable.
  impl_->modern_gl = major >= 3;
  if (impl_->modern_gl && !impl_->gl.LoadVertexArrayFunctions()) {
    LOG_WARN("OpenGL NV12 underlay unavailable: vertex array functions missing");
    return false;
  }
  const auto *extensions = major < 3
      ? reinterpret_cast<const char *>(glGetString(GL_EXTENSIONS)) : nullptr;
  impl_->pixel_unpack_buffer_available = major >= 3 ||
      (!is_gles && ((major == 2 && minor >= 1) ||
                    HasOpenGlExtension(extensions, "GL_ARB_pixel_buffer_object")));
  impl_->unpack_subimage_available = !is_gles || major >= 3 ||
      HasOpenGlExtension(extensions, "GL_EXT_unpack_subimage");
  impl_->scaling_available = impl_->gl.LoadFramebufferFunctions();
  impl_->framebuffer_target = major >= 3 ? GL_DRAW_FRAMEBUFFER : GL_FRAMEBUFFER;
  impl_->framebuffer_binding =
      major >= 3 ? GL_DRAW_FRAMEBUFFER_BINDING : GL_FRAMEBUFFER_BINDING;
#if CROSSDESK_OPENGL_CUDA_INTEROP
  // GLX may return entry points even if the current GLES 2 context cannot
  // use them. Gate CUDA interop on context capabilities as well as symbols.
  const bool sync_available = is_gles ? major >= 3
      : major > 3 || (major == 3 && minor >= 2) ||
            HasOpenGlExtension(extensions, "GL_ARB_sync");
  impl_->cuda_interop_disabled = !impl_->pixel_unpack_buffer_available ||
      !sync_available || !impl_->gl.LoadSyncFunctions();
  impl_->cuda_cpu_fallback.store(impl_->cuda_interop_disabled,
                                std::memory_order_release);
  impl_->cuda_native_logged = false;
  impl_->cuda_fallback_logged = false;
  impl_->cuda_busy_upload_attempts = 0;
  if (impl_->cuda_interop_disabled) {
    LOG_WARN("CUDA/OpenGL sync functions unavailable; using CPU fallback");
  }
#endif

  const std::string shader_version = is_gles
      ? (impl_->modern_gl ? "#version 300 es\n" : "#version 100\n")
      : (major > 3 || (major == 3 && minor >= 2) ? "#version 150\n"
         : impl_->modern_gl ? "#version 130\n" : "#version 110\n");
  const std::string vertex_source = shader_version +
      (impl_->modern_gl ? "#define INPUT in\n#define OUTPUT out\n"
                        : "#define INPUT attribute\n#define OUTPUT varying\n") + R"glsl(
INPUT vec2 position;
INPUT vec2 texcoord;
OUTPUT vec2 video_texcoord;
void main() {
  video_texcoord = texcoord;
  gl_Position = vec4(position, 0.0, 1.0);
}
)glsl";
  const std::string fragment_source = shader_version +
#if defined(_WIN32)
      "#define SHORT_LANCZOS_PASS\n" +
#endif
      (is_gles ? "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
                 "precision highp float;\n"
                 "#else\nprecision mediump float;\n#endif\n" : "") +
      (impl_->modern_gl
           ? "#define INPUT in\n#define SAMPLE texture\n"
             "#define UV_CHANNELS rg\nout vec4 fragment_color;\n"
           : "#define INPUT varying\n#define SAMPLE texture2D\n"
             "#define UV_CHANNELS ra\n#define fragment_color gl_FragColor\n") + R"glsl(
uniform sampler2D y_texture;
uniform sampler2D uv_texture;
uniform vec2 target_size;
uniform vec2 source_size;
uniform vec2 filter_direction;
uniform float packed_video;
uniform float rgb_video;
uniform vec4 video_rect;
uniform float corner_radius;
uniform float video_enabled;
INPUT vec2 video_texcoord;
// A separable Lanczos-2 low-pass filter. Each pass reduces by at most 4x,
// so 16 taps cover its complete support even for non-integer scale ratios.
float lanczos2(float x) {
  x = abs(x);
#ifdef SHORT_LANCZOS_PASS
  // Keep the special cases without branching out of each unrolled tap.
  float p = 3.14159265359 * max(x, 0.0001);
  float weight = sin(p) * sin(p * 0.5) / (p * p * 0.5);
  return x < 0.0001 ? 1.0 : (x >= 2.0 ? 0.0 : weight);
#else
  if (x < 0.0001) return 1.0;
  if (x >= 2.0) return 0.0;
  float p = 3.14159265359 * x;
  return sin(p) * sin(p * 0.5) / (p * p * 0.5);
#endif
}
vec4 sample_plane(sampler2D plane, vec2 size, vec2 coord) {
  // FBO textures have the opposite vertical origin to the decoded NV12 planes.
  if (packed_video > 0.5) coord.y = 1.0 - coord.y;
  if (filter_direction.x + filter_direction.y < 0.5)
    return SAMPLE(plane, coord);
  float scale = max(1.0, dot(size / video_rect.zw, filter_direction));
  float center = dot(coord * size - vec2(0.5), filter_direction);
  float first = floor(center - 2.0 * scale) + 1.0;
  vec4 sum = vec4(0.0);
  float weight_sum = 0.0;
#ifdef SHORT_LANCZOS_PASS
  // A Lanczos-2 kernel spans 4 * scale input pixels. For modest reductions
  // six taps cover the full kernel without a per-pixel loop exit.
  if (scale <= 1.5) {
    for (int tap = 0; tap < 6; ++tap) {
      float offset = first + float(tap) - center;
      float weight = lanczos2(offset / scale);
      sum += weight * SAMPLE(plane, coord + filter_direction * offset / size);
      weight_sum += weight;
    }
    return sum / weight_sum;
  }
#endif
  for (int tap = 0; tap < 16; ++tap) {
    float offset = first + float(tap) - center;
    if (offset >= 2.0 * scale) break;
    float weight = lanczos2(offset / scale);
    sum += weight * SAMPLE(plane, coord + filter_direction * offset / size);
    weight_sum += weight;
  }
  return sum / weight_sum;
}
vec3 sample_video(vec2 coord) {
  vec4 y_sample = sample_plane(y_texture, source_size, coord);
  if (packed_video > 0.5 || rgb_video > 0.5) return y_sample.rgb;
  return vec3(y_sample.r,
              sample_plane(uv_texture, source_size * 0.5, coord).UV_CHANNELS);
}
void main() {
  vec2 surface_point = video_texcoord * target_size;
  vec3 rgb = vec3(0.0);
  if (video_enabled > 0.5 &&
      surface_point.x >= video_rect.x &&
      surface_point.x <= video_rect.x + video_rect.z &&
      surface_point.y >= video_rect.y &&
      surface_point.y <= video_rect.y + video_rect.w) {
    vec2 frame_texcoord =
        (surface_point - video_rect.xy) / video_rect.zw;
    vec3 sample_color = sample_video(frame_texcoord);
    if (filter_direction.x + filter_direction.y > 0.5) {
      // Keep the source color space through both scaling passes.
      fragment_color = vec4(sample_color, 1.0);
      return;
    }
    if (rgb_video > 0.5) {
      rgb = sample_color;
    } else {
      float y = 1.16438356 * (sample_color.x - 16.0 / 255.0);
      vec2 uv = sample_color.yz - vec2(128.0 / 255.0);
      rgb = clamp(vec3(y + 1.59602678 * uv.y,
                       y - 0.39176229 * uv.x - 0.81296764 * uv.y,
                       y + 2.01723214 * uv.x),
                  0.0, 1.0);
    }
  }
  float coverage = 1.0;
  if (corner_radius > 0.0) {
    vec2 half_size = target_size * 0.5;
    vec2 corner = abs(surface_point - half_size) -
                  (half_size - vec2(corner_radius));
    float distance_to_edge =
        length(max(corner, vec2(0.0))) +
        min(max(corner.x, corner.y), 0.0) - corner_radius;
    coverage = clamp(0.5 - distance_to_edge, 0.0, 1.0);
  }
  fragment_color = vec4(rgb * coverage, coverage);
}
)glsl";

  const GLuint vertex_shader =
      CompileShader(impl_->gl, GL_VERTEX_SHADER, vertex_source.c_str());
  const GLuint fragment_shader =
      CompileShader(impl_->gl, GL_FRAGMENT_SHADER, fragment_source.c_str());
  if (vertex_shader == 0 || fragment_shader == 0) {
    if (vertex_shader != 0)
      impl_->gl.delete_shader(vertex_shader);
    if (fragment_shader != 0)
      impl_->gl.delete_shader(fragment_shader);
    return false;
  }

  impl_->program = impl_->gl.create_program();
  impl_->gl.attach_shader(impl_->program, vertex_shader);
  impl_->gl.attach_shader(impl_->program, fragment_shader);
  impl_->gl.link_program(impl_->program);
  impl_->gl.delete_shader(vertex_shader);
  impl_->gl.delete_shader(fragment_shader);

  GLint linked = GL_FALSE;
  impl_->gl.get_program_iv(impl_->program, GL_LINK_STATUS, &linked);
  if (linked != GL_TRUE) {
    GLint log_length = 0;
    impl_->gl.get_program_iv(impl_->program, GL_INFO_LOG_LENGTH, &log_length);
    std::string log(static_cast<size_t>(std::max(log_length, 1)), '\0');
    GLsizei written = 0;
    impl_->gl.get_program_info_log(
        impl_->program, static_cast<GLsizei>(log.size()), &written, log.data());
    if (written >= 0 && static_cast<size_t>(written) < log.size()) {
      log.resize(static_cast<size_t>(written));
    }
    LOG_ERROR("OpenGL NV12 program link failed: {}", log);
    impl_->gl.delete_program(impl_->program);
    impl_->ResetGlHandles();
    return false;
  }

  impl_->position_location =
      impl_->gl.get_attrib_location(impl_->program, "position");
  impl_->texcoord_location =
      impl_->gl.get_attrib_location(impl_->program, "texcoord");
  impl_->y_texture_location =
      impl_->gl.get_uniform_location(impl_->program, "y_texture");
  impl_->uv_texture_location =
      impl_->gl.get_uniform_location(impl_->program, "uv_texture");
  impl_->target_size_location =
      impl_->gl.get_uniform_location(impl_->program, "target_size");
  impl_->video_rect_location =
      impl_->gl.get_uniform_location(impl_->program, "video_rect");
  impl_->corner_radius_location =
      impl_->gl.get_uniform_location(impl_->program, "corner_radius");
  impl_->video_enabled_location =
      impl_->gl.get_uniform_location(impl_->program, "video_enabled");
  impl_->source_size_location =
      impl_->gl.get_uniform_location(impl_->program, "source_size");
  impl_->filter_direction_location =
      impl_->gl.get_uniform_location(impl_->program, "filter_direction");
  impl_->packed_video_location =
      impl_->gl.get_uniform_location(impl_->program, "packed_video");
  impl_->rgb_video_location =
      impl_->gl.get_uniform_location(impl_->program, "rgb_video");
  if (impl_->position_location < 0 || impl_->texcoord_location < 0 ||
      impl_->y_texture_location < 0 || impl_->uv_texture_location < 0 ||
      impl_->target_size_location < 0 || impl_->video_rect_location < 0 ||
      impl_->corner_radius_location < 0 ||
      impl_->video_enabled_location < 0 || impl_->source_size_location < 0 ||
      impl_->filter_direction_location < 0 || impl_->packed_video_location < 0 ||
      impl_->rgb_video_location < 0) {
    LOG_ERROR("OpenGL NV12 program is missing required shader bindings");
    impl_->gl.delete_program(impl_->program);
    impl_->ResetGlHandles();
    return false;
  }

  static constexpr GLfloat kVertices[] = {
      -1.0f, 1.0f,  0.0f, 0.0f, // top-left
      -1.0f, -1.0f, 0.0f, 1.0f, // bottom-left
      1.0f,  1.0f,  1.0f, 0.0f, // top-right
      1.0f,  -1.0f, 1.0f, 1.0f, // bottom-right
  };
  GLint previous_array_buffer = 0;
  glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previous_array_buffer);
  while (glGetError() != GL_NO_ERROR) {
  }
  if (impl_->modern_gl) {
    impl_->gl.gen_vertex_arrays(1, &impl_->vertex_array);
  }
  impl_->gl.gen_buffers(1, &impl_->vertex_buffer);
  impl_->gl.bind_buffer(GL_ARRAY_BUFFER, impl_->vertex_buffer);
  impl_->gl.buffer_data(GL_ARRAY_BUFFER, sizeof(kVertices), kVertices,
                        GL_STATIC_DRAW);
  impl_->gl.bind_buffer(GL_ARRAY_BUFFER,
                        static_cast<GLuint>(previous_array_buffer));

  GLint previous_active_texture = GL_TEXTURE0;
  glGetIntegerv(GL_ACTIVE_TEXTURE, &previous_active_texture);
  impl_->gl.active_texture(GL_TEXTURE0);
  GLint previous_texture_0 = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture_0);
  impl_->gl.active_texture(GL_TEXTURE1);
  GLint previous_texture_1 = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture_1);
  glGenTextures(1, &impl_->y_texture);
  glGenTextures(1, &impl_->uv_texture);
  for (const auto [unit, texture] :
       {std::pair{GL_TEXTURE0, impl_->y_texture},
        std::pair{GL_TEXTURE1, impl_->uv_texture}}) {
    impl_->gl.active_texture(unit);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }
  impl_->gl.active_texture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous_texture_0));
  impl_->gl.active_texture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous_texture_1));
  impl_->gl.active_texture(static_cast<GLenum>(previous_active_texture));

  const GLenum setup_error = glGetError();
  if (impl_->program == 0 || impl_->vertex_buffer == 0 ||
      (impl_->modern_gl && impl_->vertex_array == 0) ||
      impl_->y_texture == 0 || impl_->uv_texture == 0 ||
      setup_error != GL_NO_ERROR) {
    LOG_ERROR("OpenGL NV12 resource setup failed, error={}", setup_error);
    Teardown();
    return false;
  }

  const auto *vendor = reinterpret_cast<const char *>(glGetString(GL_VENDOR));
  const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
#if defined(_WIN32)
  const std::string_view gl_vendor = vendor ? vendor : "";
  impl_->select_after_query = gl_vendor.starts_with("NVIDIA");
  // AMD systems report black frames even when WGL texture sharing succeeds (#423).
  // Select NV12 readback before the decoder submits the first D3D11 frame.
  if (gl_vendor.starts_with("ATI Technologies") ||
      gl_vendor.starts_with("AMD") ||
      gl_vendor.starts_with("Advanced Micro Devices")) {
    impl_->d3d_cpu_fallback.store(true, std::memory_order_release);
    LOG_INFO("Using NV12 readback for D3D11 frames on AMD OpenGL ({})",
             renderer ? renderer : "unknown");
  }
#endif
  impl_->ready.store(true, std::memory_order_release);
  GLint profile = 0;
  if (!is_gles && (major > 3 || (major == 3 && minor >= 2))) {
    glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &profile);
  }
  LOG_INFO("OpenGL NV12 underlay initialized ({}), vendor={}, renderer={}, "
           "profile={}, textures={}, vao={}",
           version ? version : "unknown OpenGL version",
           vendor ? vendor : "unknown", renderer ? renderer : "unknown",
           profile, impl_->modern_gl ? "R/RG" : "luminance",
           impl_->vertex_array);
  return true;
}

#if defined(_WIN32)
void OpenGlVideoRenderer::SetWindowMoving(bool moving) {
  // WGL swap intervals belong to the drawable. A different stream may have
  // rendered since the move message, so only change our own current window.
  auto &saved = impl_->saved_swap_interval;
  if (!impl_->swap_window || moving == saved.has_value()) return;
  const HDC dc = wglGetCurrentDC();
  if (!dc || WindowFromDC(dc) != impl_->swap_window) return;

  if (moving) {
    const int interval = impl_->get_swap_interval();
    if (interval == 0 || impl_->set_swap_interval(0)) saved = interval;
  } else if (*saved == 0 || impl_->set_swap_interval(*saved)) {
    saved.reset();
  }
}
#endif

void OpenGlVideoRenderer::Teardown() {
  impl_->ready.store(false, std::memory_order_release);
#if defined(_WIN32)
  SetWindowMoving(false);
  impl_->d3d_video.Reset();
#endif
  if (impl_->scale_framebuffer != 0) {
    impl_->gl.delete_framebuffers(1, &impl_->scale_framebuffer);
  }
  glDeleteTextures(static_cast<GLsizei>(impl_->scale_textures.size()),
                    impl_->scale_textures.data());
#if CROSSDESK_OPENGL_CUDA_INTEROP
  impl_->ReleaseCudaInterop();
#endif
  if (impl_->y_texture != 0)
    glDeleteTextures(1, &impl_->y_texture);
  if (impl_->uv_texture != 0)
    glDeleteTextures(1, &impl_->uv_texture);
  if (impl_->vertex_buffer != 0 && impl_->gl.delete_buffers) {
    impl_->gl.delete_buffers(1, &impl_->vertex_buffer);
  }
  if (impl_->vertex_array != 0 && impl_->gl.delete_vertex_arrays) {
    impl_->gl.delete_vertex_arrays(1, &impl_->vertex_array);
  }
  if (impl_->program != 0 && impl_->gl.delete_program) {
    impl_->gl.delete_program(impl_->program);
  }
  {
    std::lock_guard lock(impl_->frames->mutex);
#if defined(_WIN32)
    impl_->frames->catch_up_deadline = {};
#endif
    for (auto &slot : impl_->frames->slots) {
      slot.native_frame.Reset();
      slot.valid = false;
      slot.use = SlotUse::available;
    }
  }
  impl_->ResetGlHandles();
}

bool OpenGlVideoRenderer::IsReady() const {
  return impl_->ready.load(std::memory_order_acquire);
}

bool OpenGlVideoRenderer::IsActive() const { return IsReady(); }

void OpenGlVideoRenderer::SetSuspended(bool suspended) {
  auto &frames = *impl_->frames;
  std::lock_guard lock(frames.mutex);
  frames.suspended = suspended;
  if (suspended) {
    frames.DiscardOlderFrames(frames.next_sequence - 1);
#if defined(_WIN32)
    frames.catch_up_deadline = {};
    frames.next_in_burst = 0;
#endif
  }
}

void OpenGlVideoRenderer::TrimIdleUploads() {
#if CROSSDESK_OPENGL_CUDA_INTEROP
  if (IsReady()) impl_->TrimIdleCudaUploads();
#endif
}

bool OpenGlVideoRenderer::HasPendingFrame(std::string_view remote_id) const {
  std::lock_guard lock(impl_->frames->mutex);
  for (const auto &slot : impl_->frames->slots) {
    if (slot.valid && slot.use == SlotUse::pending &&
        slot.remote_id == remote_id) {
      return true;
    }
  }
  return false;
}

bool OpenGlVideoRenderer::SetSelectedStream(std::string remote_id) {
  std::lock_guard lock(impl_->frames->mutex);
  if (impl_->frames->selected_stream == remote_id) {
    return false;
  }
  impl_->frames->selected_stream = std::move(remote_id);
  // The presenter can reselect the same ID after disconnect. Reject any
  // texture uploaded before this selection, including uploads still in flight.
  impl_->frames->selection_start_sequence = impl_->frames->next_sequence;
#if defined(_WIN32)
  impl_->frames->catch_up_deadline = {};
#endif
  for (auto &slot : impl_->frames->slots) {
    if (slot.use == SlotUse::pending &&
        slot.remote_id != impl_->frames->selected_stream) {
      slot.use = SlotUse::available;
      slot.valid = false;
      slot.native_frame.Reset();
    }
  }
  return true;
}

void OpenGlVideoRenderer::DiscardStream(std::string_view remote_id) {
  std::lock_guard lock(impl_->frames->mutex);
  for (auto &slot : impl_->frames->slots) {
    if (slot.remote_id != remote_id) continue;
    slot.valid = false;
    // An upload retains its own native frame but still borrows slot.bytes.
    if (slot.use != SlotUse::uploading) slot.use = SlotUse::available;
    slot.remote_id.clear();
    slot.native_frame.Reset();
  }
  if (impl_->frames->selected_stream == remote_id) {
    impl_->frames->selected_stream.clear();
  }
}

OpenGlVideoRenderer::SubmitResult OpenGlVideoRenderer::SubmitNv12(
    std::string_view remote_id, const uint8_t *data, size_t size, int width,
    int height, VideoLatencyFrame timing) {
  return SubmitNv12Internal(remote_id, data, size, width, height, true, timing);
}

OpenGlVideoRenderer::SubmitResult OpenGlVideoRenderer::SubmitCachedNv12(
    std::string_view remote_id, const uint8_t *data, size_t size, int width,
    int height, VideoLatencyFrame timing) {
  return SubmitNv12Internal(remote_id, data, size, width, height, false,
                            timing);
}

OpenGlVideoRenderer::SubmitResult OpenGlVideoRenderer::SubmitNv12Internal(
    std::string_view remote_id, const uint8_t *data, size_t size, int width,
    int height, bool live, VideoLatencyFrame timing) {
  if (!IsReady()) {
    return SubmitResult::failed;
  }
  if (data == nullptr || width <= 0 || height <= 0 || (width & 1) != 0 ||
      (height & 1) != 0) {
    return SubmitResult::failed;
  }
  const size_t y_size = static_cast<size_t>(width) * height;
  const size_t required_size = y_size + y_size / 2;
  if (size < required_size) {
    return SubmitResult::failed;
  }

  auto &frames = *impl_->frames;
  std::lock_guard lock(frames.mutex);
  if (!IsReady()) {
    return SubmitResult::failed;
  }
  if (frames.selected_stream != remote_id) {
    return SubmitResult::not_selected;
  }

  auto *target = frames.WritableSlot(live, timing);
  if (!target) {
    return SubmitResult::dropped;
  }

  target->bytes.resize(required_size);
  std::memcpy(target->bytes.data(), data, required_size);
  target->native_frame.Reset();
  frames.Queue(*target, width, height, timing);
  return SubmitResult::submitted;
}

OpenGlVideoRenderer::SubmitResult OpenGlVideoRenderer::SubmitNativeFrame(
    std::string_view remote_id, const MiniRtcNativeVideoFrame &frame,
    VideoLatencyFrame timing) {
  if (!IsReady()) {
    return SubmitResult::failed;
  }
  const MiniRtcNativeVideoFrame *native = GetOpenGlNativeFrame(frame);
  if (!native) {
    return SubmitResult::failed;
  }

  auto &frames = *impl_->frames;
  std::lock_guard lock(frames.mutex);
  if (!IsReady()) {
    return SubmitResult::failed;
  }
  if (frames.selected_stream != remote_id) {
    return SubmitResult::not_selected;
  }

  auto *target = frames.WritableSlot(true, timing);
  if (!target) {
    return SubmitResult::dropped;
  }

  bool materialize = false;
#if defined(_WIN32)
  materialize = native->type == MiniRtcNativeVideoFrameD3D11DecodedNv12 &&
                impl_->d3d_cpu_fallback.load(std::memory_order_acquire);
#endif
#if CROSSDESK_OPENGL_CUDA_INTEROP
  materialize |= native->type == MiniRtcNativeVideoFrameCudaNv12 &&
                 impl_->cuda_cpu_fallback.load(std::memory_order_acquire);
#endif
  if (materialize) {
    const size_t required_size =
        static_cast<size_t>(native->width) * native->height * 3U / 2U;
    target->bytes.resize(required_size);
    if (native->copy_to_nv12(native->owner, target->bytes.data(),
                             target->bytes.size()) != 0) {
      target->bytes.clear();
      target->native_frame.Reset();
      target->valid = false;
      target->use = SlotUse::available;
      return SubmitResult::failed;
    }
    target->native_frame.Reset();
  } else {
    target->bytes.clear();
    target->native_frame = NativeVideoFrameRef(native);
  }
  frames.Queue(*target, static_cast<int>(native->width),
               static_cast<int>(native->height), timing);
  return SubmitResult::submitted;
}

OpenGlVideoRenderer::RenderOutcome
OpenGlVideoRenderer::RenderLatest(std::string_view remote_id,
                                  int target_width, int target_height,
                                  int top_inset_pixels,
                                  int corner_radius_pixels, bool transparent_top_inset) {
  if (!IsReady()) {
    return {RenderResult::failed};
  }
  // Windows can report a tiny nonzero client area before the minimized
  // flag changes. Do not consume the pending frame or switch CUDA contexts.
#if defined(_WIN32)
  constexpr int minimum_extent = 16;
#else
  constexpr int minimum_extent = 1;
#endif
  if (impl_->frames->suspended.load(std::memory_order_relaxed) ||
      target_width < minimum_extent || target_height < minimum_extent ||
      target_height - std::max(0, top_inset_pixels) < minimum_extent) {
    TrimIdleUploads();
    return {RenderResult::idle};
  }

  // NVIDIA WGL can wait for the previous swap on the first GL state query.
  // Let the decoder update the queue during that wait, before pinning pixels.
  GLint previous_program = 0;
  VideoLatencyFrame::Clock::time_point query_started{};
  if (impl_->select_after_query) {
    query_started = VideoLatencyFrame::Clock::now();
    glGetIntegerv(GL_CURRENT_PROGRAM, &previous_program);
  }

  size_t slot_index = kFrameSlotCount;
  uint64_t sequence = 0;
  int source_width = 0;
  int source_height = 0;
  const unsigned char *y_data = nullptr;
  const unsigned char *uv_data = nullptr;
  NativeVideoFrameRef active_native_frame;
  VideoLatencyFrame timing;
  {
    std::lock_guard lock(impl_->frames->mutex);
    slot_index = impl_->frames->NextPendingSlot(remote_id, query_started);
    if (slot_index != kFrameSlotCount) {
      auto &selected = impl_->frames->slots[slot_index];
      sequence = selected.sequence;
      selected.use = SlotUse::uploading;
      source_width = selected.width;
      source_height = selected.height;
      active_native_frame = selected.native_frame;
      timing = selected.timing;
      if (!selected.bytes.empty()) {
        const size_t y_size = static_cast<size_t>(source_width) * source_height;
        y_data = selected.bytes.data();
        uv_data = selected.bytes.data() + y_size;
      }
      // Snapshots only need the newest frame. Release older decoded surfaces
      // as soon as their replacement is selected so the decoder can reuse them.
      impl_->frames->DiscardOlderFrames(sequence);
    }
  }

  GLint previous_active_texture = GL_TEXTURE0;
  GLint previous_array_buffer = 0;
  GLint previous_unpack_buffer = 0;
  GLint previous_unpack_alignment = 4;
  GLint previous_unpack_row_length = 0;
  GLint previous_unpack_skip_rows = 0;
  GLint previous_unpack_skip_pixels = 0;
  GLint previous_viewport[4] = {};
  GLint previous_scissor_box[4] = {};
  GLfloat previous_clear_color[4] = {};
  GLboolean previous_color_mask[4] = {};
  if (!impl_->select_after_query) {
    glGetIntegerv(GL_CURRENT_PROGRAM, &previous_program);
  }
  glGetIntegerv(GL_ACTIVE_TEXTURE, &previous_active_texture);
  glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previous_array_buffer);
  if (impl_->pixel_unpack_buffer_available) {
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &previous_unpack_buffer);
    impl_->gl.bind_buffer(GL_PIXEL_UNPACK_BUFFER, 0);
  }
  if (impl_->unpack_subimage_available) {
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &previous_unpack_row_length);
    glGetIntegerv(GL_UNPACK_SKIP_ROWS, &previous_unpack_skip_rows);
    glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &previous_unpack_skip_pixels);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
  }
  glGetIntegerv(GL_UNPACK_ALIGNMENT, &previous_unpack_alignment);
  glGetIntegerv(GL_VIEWPORT, previous_viewport);
  glGetIntegerv(GL_SCISSOR_BOX, previous_scissor_box);
  glGetFloatv(GL_COLOR_CLEAR_VALUE, previous_clear_color);
  glGetBooleanv(GL_COLOR_WRITEMASK, previous_color_mask);
  const bool blend_enabled = IsEnabled(GL_BLEND);
  const bool cull_enabled = IsEnabled(GL_CULL_FACE);
  const bool depth_enabled = IsEnabled(GL_DEPTH_TEST);
  const bool scissor_enabled = IsEnabled(GL_SCISSOR_TEST);
  const bool stencil_enabled = IsEnabled(GL_STENCIL_TEST);

  impl_->gl.active_texture(GL_TEXTURE0);
  GLint previous_texture_0 = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture_0);
  impl_->gl.active_texture(GL_TEXTURE1);
  GLint previous_texture_1 = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture_1);

  GLint previous_vertex_array = 0;
  VertexAttribState position_state;
  VertexAttribState texcoord_state;
  if (impl_->vertex_array != 0) {
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previous_vertex_array);
    impl_->gl.bind_vertex_array(impl_->vertex_array);
  } else {
    position_state = CaptureVertexAttrib(
        impl_->gl, static_cast<GLuint>(impl_->position_location));
    texcoord_state = CaptureVertexAttrib(
        impl_->gl, static_cast<GLuint>(impl_->texcoord_location));
  }

  glDisable(GL_BLEND);
  glDisable(GL_CULL_FACE);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_STENCIL_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glViewport(0, 0, target_width, target_height);
  // The Slint items above this underlay are transparent around the custom
  // window corners. Keep those pixels transparent so the compositor can show
  // the desktop instead of an opaque black framebuffer clear.
  glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
  glClear(GL_COLOR_BUFFER_BIT);

  bool upload_succeeded = true;
  bool upload_deferred = false;
  if (slot_index != kFrameSlotCount) {
    while (glGetError() != GL_NO_ERROR) {
    }
    const size_t y_size = static_cast<size_t>(source_width) * source_height;
    const size_t required_size = y_size + y_size / 2U;
    bool should_upload = true;
#if defined(_WIN32)
    GLuint d3d_texture = 0;
#endif
    bool use_pixel_unpack_buffer = false;
    size_t cuda_upload_slot = 0;
    std::vector<unsigned char> cpu_fallback;
    if (const MiniRtcNativeVideoFrame *native = active_native_frame.Get()) {
      if (native->type == MiniRtcNativeVideoFrameCpuNv12 &&
          native->payload.cpu_nv12.y_stride == native->width &&
          native->payload.cpu_nv12.uv_stride == native->width) {
        y_data = native->payload.cpu_nv12.y_plane;
        uv_data = native->payload.cpu_nv12.uv_plane;
#if defined(_WIN32)
      } else if (native->type == MiniRtcNativeVideoFrameD3D11DecodedNv12 &&
                 !impl_->d3d_cpu_fallback.load(std::memory_order_acquire)) {
        impl_->gl.active_texture(GL_TEXTURE0);
        d3d_texture = impl_->d3d_video.Convert(*native);
        if (d3d_texture) {
          if (!impl_->displayed_d3d_texture)
            LOG_INFO("Rendering native D3D11 decoder textures through WGL");
#if CROSSDESK_OPENGL_CUDA_INTEROP
          impl_->displayed_cuda_upload_slot = kCudaUploadSlotCount;
#endif
          should_upload = false;
        } else {
          impl_->d3d_cpu_fallback.store(true, std::memory_order_release);
          LOG_WARN("D3D11/OpenGL interop unavailable; using CPU fallback");
        }
#endif
      } else if (native->type == MiniRtcNativeVideoFrameCudaNv12) {
#if CROSSDESK_OPENGL_CUDA_INTEROP
        const auto cuda_result = impl_->CopyCudaFrameToUploadBuffer(
            active_native_frame, &cuda_upload_slot);
        use_pixel_unpack_buffer =
            cuda_result == OpenGlVideoRenderer::Impl::CudaUploadResult::ready;
        upload_deferred =
            cuda_result == OpenGlVideoRenderer::Impl::CudaUploadResult::busy;
        should_upload = !upload_deferred;
        if (use_pixel_unpack_buffer && !impl_->cuda_native_logged) {
          LOG_INFO("Native NV12 using asynchronous CUDA/OpenGL ring");
          impl_->cuda_native_logged = true;
        }
        if (should_upload && !use_pixel_unpack_buffer &&
            !impl_->cuda_fallback_logged) {
          LOG_WARN("CUDA/OpenGL native upload unavailable; using CPU fallback");
          impl_->cuda_fallback_logged = true;
        }
#endif
      }

      if (should_upload && !use_pixel_unpack_buffer && (!y_data || !uv_data)) {
        cpu_fallback.resize(required_size);
        if (native->copy_to_nv12(native->owner, cpu_fallback.data(),
                                 cpu_fallback.size()) == 0) {
          y_data = cpu_fallback.data();
          uv_data = cpu_fallback.data() + y_size;
        } else {
          upload_succeeded = false;
        }
      }
    }
    if (should_upload && !use_pixel_unpack_buffer && (!y_data || !uv_data)) {
      upload_succeeded = false;
    }

    GLuint upload_y_texture = impl_->y_texture;
    GLuint upload_uv_texture = impl_->uv_texture;
#if CROSSDESK_OPENGL_CUDA_INTEROP
    if (should_upload && upload_succeeded && use_pixel_unpack_buffer) {
      auto &cuda_slot = impl_->cuda_upload_slots[cuda_upload_slot];
      upload_succeeded = impl_->PrepareCudaTextures(cuda_slot);
      upload_y_texture = cuda_slot.y_texture;
      upload_uv_texture = cuda_slot.uv_texture;
      if (!upload_succeeded) {
        impl_->DisableCudaInterop();
      }
    }
#endif
    if (should_upload && upload_succeeded) {
      glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
      impl_->gl.active_texture(GL_TEXTURE0);
      glBindTexture(GL_TEXTURE_2D, upload_y_texture);
      impl_->gl.active_texture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D, upload_uv_texture);
      if (use_pixel_unpack_buffer) {
#if CROSSDESK_OPENGL_CUDA_INTEROP
        impl_->gl.bind_buffer(
            GL_PIXEL_UNPACK_BUFFER,
            impl_->cuda_upload_slots[cuda_upload_slot].buffer);
#endif
      }
      const void *y_pixels = use_pixel_unpack_buffer
                                 ? nullptr
                                 : static_cast<const void *>(y_data);
      const void *uv_pixels =
          use_pixel_unpack_buffer
              ? reinterpret_cast<const void *>(static_cast<uintptr_t>(y_size))
              : static_cast<const void *>(uv_data);
      int uploaded_texture_width = impl_->cpu_texture_width;
      int uploaded_texture_height = impl_->cpu_texture_height;
#if CROSSDESK_OPENGL_CUDA_INTEROP
      if (use_pixel_unpack_buffer) {
        uploaded_texture_width =
            impl_->cuda_upload_slots[cuda_upload_slot].texture_width;
        uploaded_texture_height =
            impl_->cuda_upload_slots[cuda_upload_slot].texture_height;
      }
#endif
      if (uploaded_texture_width != source_width ||
          uploaded_texture_height != source_height) {
        impl_->gl.active_texture(GL_TEXTURE0);
        glTexImage2D(GL_TEXTURE_2D, 0,
                     impl_->modern_gl ? GL_R8 : GL_LUMINANCE, source_width,
                     source_height, 0,
                     impl_->modern_gl ? GL_RED : GL_LUMINANCE, GL_UNSIGNED_BYTE,
                     y_pixels);
        impl_->gl.active_texture(GL_TEXTURE1);
        glTexImage2D(GL_TEXTURE_2D, 0,
                     impl_->modern_gl ? GL_RG8 : GL_LUMINANCE_ALPHA,
                     source_width / 2, source_height / 2, 0,
                     impl_->modern_gl ? GL_RG : GL_LUMINANCE_ALPHA,
                     GL_UNSIGNED_BYTE, uv_pixels);
      } else {
        impl_->gl.active_texture(GL_TEXTURE0);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, source_width, source_height,
                        impl_->modern_gl ? GL_RED : GL_LUMINANCE,
                        GL_UNSIGNED_BYTE, y_pixels);
        impl_->gl.active_texture(GL_TEXTURE1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, source_width / 2,
                        source_height / 2,
                        impl_->modern_gl ? GL_RG : GL_LUMINANCE_ALPHA,
                        GL_UNSIGNED_BYTE, uv_pixels);
      }
      const GLenum upload_error = glGetError();
      upload_succeeded = upload_error == GL_NO_ERROR;
      if (upload_succeeded) {
        if (!use_pixel_unpack_buffer) {
          impl_->cpu_texture_width = source_width;
          impl_->cpu_texture_height = source_height;
        }
#if CROSSDESK_OPENGL_CUDA_INTEROP
        if (use_pixel_unpack_buffer) {
          auto &cuda_slot = impl_->cuda_upload_slots[cuda_upload_slot];
          cuda_slot.texture_width = source_width;
          cuda_slot.texture_height = source_height;
          impl_->displayed_cuda_upload_slot = cuda_upload_slot;
        } else {
          impl_->displayed_cuda_upload_slot = kCudaUploadSlotCount;
        }
#endif
      } else {
        LOG_WARN("OpenGL NV12 texture upload failed, error={}", upload_error);
#if CROSSDESK_OPENGL_CUDA_INTEROP
        if (use_pixel_unpack_buffer) {
          // No draw fence will cover this failed upload. The upload handle retains its source
          // until the upload handle is destroyed.
          impl_->DisableCudaInterop();
        }
#endif
      }
    }
    bool updated = should_upload && upload_succeeded;
#if defined(_WIN32)
    updated |= d3d_texture != 0;
    if (updated) impl_->displayed_d3d_texture = d3d_texture;
#endif
    if (updated) {
      impl_->texture_width = source_width;
      impl_->texture_height = source_height;
      impl_->uploaded_sequence = sequence;
      impl_->uploaded_timing = timing;
    }
  }

  bool current_texture;
  {
    auto &frames = *impl_->frames;
    std::lock_guard lock(frames.mutex);
    current_texture = frames.selected_stream == remote_id &&
                      impl_->uploaded_sequence >= frames.selection_start_sequence;
    if (slot_index != kFrameSlotCount) {
      auto &slot = frames.slots[slot_index];
      if (slot.sequence == sequence && slot.use == SlotUse::uploading) {
        bool newer_pending = false;
        if (upload_deferred) {
          for (const auto &other : frames.slots) {
            if (other.valid && other.use == SlotUse::pending &&
                other.remote_id == remote_id && other.sequence > sequence) {
              newer_pending = true;
              break;
            }
          }
        }
        if (slot.valid && upload_deferred && !newer_pending) {
          // Keep the unuploaded frame pending so NeedsRedraw retries once a
          // CUDA/OpenGL upload slot becomes available.
          slot.use = SlotUse::pending;
        } else {
          if (upload_deferred) {
            slot.timing.MarkStage(VideoFrameStage::replaced);
          }
          slot.use = SlotUse::available;
        }
      }
    }
  }

  const int content_y = std::clamp(top_inset_pixels, 0, target_height);
  const int content_height = target_height - content_y;
  const bool has_video =
      upload_succeeded && current_texture &&
      impl_->texture_width > 0 && impl_->texture_height > 0 &&
      content_height > 0;
  int video_x = 0;
  int video_y = content_y;
  int video_width = target_width;
  int video_height = content_height;
  if (has_video) {
    source_width = impl_->texture_width;
    source_height = impl_->texture_height;
    sequence = impl_->uploaded_sequence;
    const double source_aspect =
        static_cast<double>(source_width) / source_height;
    const double target_aspect =
        static_cast<double>(target_width) / content_height;
    if (source_aspect > target_aspect) {
      video_height =
          std::max(1, static_cast<int>(target_width / source_aspect + 0.5));
      video_y = content_y + (content_height - video_height) / 2;
    } else {
      video_width =
          std::max(1, static_cast<int>(content_height * source_aspect + 0.5));
      video_x = (target_width - video_width) / 2;
    }
  }

  while (glGetError() != GL_NO_ERROR) {
  }
  GLuint displayed_y_texture = impl_->y_texture;
  GLuint displayed_uv_texture = impl_->uv_texture;
#if CROSSDESK_OPENGL_CUDA_INTEROP
  if (impl_->displayed_cuda_upload_slot < impl_->cuda_upload_slots.size()) {
    const auto &cuda_slot =
        impl_->cuda_upload_slots[impl_->displayed_cuda_upload_slot];
    displayed_y_texture = cuda_slot.y_texture;
    displayed_uv_texture = cuda_slot.uv_texture;
  }
#endif
  impl_->gl.use_program(impl_->program);
#if defined(_WIN32)
  if (impl_->displayed_d3d_texture) {
    displayed_y_texture = displayed_uv_texture = impl_->displayed_d3d_texture;
  }
  impl_->gl.uniform_1f(impl_->rgb_video_location,
                       impl_->displayed_d3d_texture ? 1.0f : 0.0f);
#endif
  impl_->gl.uniform_1i(impl_->y_texture_location, 0);
  impl_->gl.uniform_1i(impl_->uv_texture_location, 1);
  impl_->gl.bind_buffer(GL_ARRAY_BUFFER, impl_->vertex_buffer);
  impl_->gl.vertex_attrib_pointer(
      static_cast<GLuint>(impl_->position_location), 2, GL_FLOAT, GL_FALSE,
      4 * static_cast<GLsizei>(sizeof(GLfloat)), nullptr);
  impl_->gl.vertex_attrib_pointer(
      static_cast<GLuint>(impl_->texcoord_location), 2, GL_FLOAT, GL_FALSE,
      4 * static_cast<GLsizei>(sizeof(GLfloat)),
      reinterpret_cast<const void *>(2 * sizeof(GLfloat)));
  impl_->gl.enable_vertex_attrib_array(
      static_cast<GLuint>(impl_->position_location));
  impl_->gl.enable_vertex_attrib_array(
      static_cast<GLuint>(impl_->texcoord_location));
  const bool downscaled = has_video &&
      (source_width > video_width || source_height > video_height) &&
      impl_->ScaleVideo(displayed_y_texture, displayed_uv_texture, source_width,
                        source_height, video_width, video_height);
  // Leave the top inset to Slint, including when clearing a failed video draw.
  if (transparent_top_inset && content_y > 0) {
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, target_width, content_height);
  }
  impl_->DrawVideo(
      downscaled ? impl_->scale_textures[1] : displayed_y_texture,
      displayed_uv_texture, downscaled ? video_width : source_width,
      downscaled ? video_height : source_height, target_width, target_height,
      video_x, video_y, video_width, video_height,
      std::clamp(corner_radius_pixels, 0, std::min(target_width, target_height) / 2),
      has_video, downscaled);
  const std::array<int, 4> render_size{
      source_width, source_height, video_width, video_height};
  if (has_video && impl_->logged_render_size != render_size) {
    LOG_INFO("OpenGL video presentation: source={}x{}, display={}x{} physical "
             "pixels, filter={}", source_width, source_height, video_width,
             video_height, downscaled ? "Lanczos2" : "linear");
    impl_->logged_render_size = render_size;
  }
#if CROSSDESK_OPENGL_CUDA_INTEROP
  if (impl_->displayed_cuda_upload_slot < impl_->cuda_upload_slots.size()) {
    auto &cuda_slot =
        impl_->cuda_upload_slots[impl_->displayed_cuda_upload_slot];
    if (cuda_slot.fence) {
      impl_->gl.delete_sync(cuda_slot.fence);
    }
    cuda_slot.fence =
        impl_->gl.fence_sync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (!cuda_slot.fence) {
      // No more reuse or trimming until teardown can drain this context.
      impl_->DisableCudaInterop();
    }
  }
#endif
  const GLenum draw_error = glGetError();
  if (has_video && draw_error == GL_NO_ERROR) {
    const auto now = VideoLatencyFrame::Clock::now();
    if (slot_index != kFrameSlotCount && !upload_deferred) {
      impl_->uploaded_timing.MarkStage(VideoFrameStage::committed, now);
    }
    impl_->uploaded_timing.MarkSubmitted(now);
  }
  RenderOutcome outcome{
      !upload_succeeded || draw_error != GL_NO_ERROR
          ? RenderResult::failed
          : has_video ? RenderResult::rendered : RenderResult::empty,
      has_video ? source_width : 0, has_video ? source_height : 0,
      has_video ? sequence : 0};

  if (outcome.result == RenderResult::failed) {
    LOG_WARN("OpenGL NV12 presentation failed: upload={}, draw_error={}, "
             "vao={}; disabling native video until the context is recreated",
             upload_succeeded, draw_error, impl_->vertex_array);
    // Do not expose the desktop during the UI tick that switches to pixels.
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
  }

  if (impl_->vertex_array != 0) {
    impl_->gl.bind_vertex_array(static_cast<GLuint>(previous_vertex_array));
  } else {
    RestoreVertexAttrib(impl_->gl, static_cast<GLuint>(impl_->position_location),
                        position_state);
    RestoreVertexAttrib(impl_->gl, static_cast<GLuint>(impl_->texcoord_location),
                        texcoord_state);
  }
  impl_->gl.bind_buffer(GL_ARRAY_BUFFER,
                        static_cast<GLuint>(previous_array_buffer));
  if (impl_->pixel_unpack_buffer_available) {
    impl_->gl.bind_buffer(GL_PIXEL_UNPACK_BUFFER,
                          static_cast<GLuint>(previous_unpack_buffer));
  }
  if (impl_->unpack_subimage_available) {
    glPixelStorei(GL_UNPACK_ROW_LENGTH, previous_unpack_row_length);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, previous_unpack_skip_rows);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, previous_unpack_skip_pixels);
  }
  impl_->gl.active_texture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous_texture_0));
  impl_->gl.active_texture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous_texture_1));
  impl_->gl.active_texture(static_cast<GLenum>(previous_active_texture));
  impl_->gl.use_program(static_cast<GLuint>(previous_program));
  glPixelStorei(GL_UNPACK_ALIGNMENT, previous_unpack_alignment);
  glViewport(previous_viewport[0], previous_viewport[1], previous_viewport[2],
             previous_viewport[3]);
  glScissor(previous_scissor_box[0], previous_scissor_box[1],
            previous_scissor_box[2], previous_scissor_box[3]);
  glClearColor(previous_clear_color[0], previous_clear_color[1],
               previous_clear_color[2], previous_clear_color[3]);
  glColorMask(previous_color_mask[0], previous_color_mask[1],
              previous_color_mask[2], previous_color_mask[3]);
  RestoreCapability(GL_BLEND, blend_enabled);
  RestoreCapability(GL_CULL_FACE, cull_enabled);
  RestoreCapability(GL_DEPTH_TEST, depth_enabled);
  RestoreCapability(GL_SCISSOR_TEST, scissor_enabled);
  RestoreCapability(GL_STENCIL_TEST, stencil_enabled);
  const GLenum restore_error = glGetError();
  if (restore_error != GL_NO_ERROR) {
    LOG_WARN("OpenGL NV12 state restoration failed, error={}", restore_error);
    outcome.result = RenderResult::failed;
  }
  if (outcome.result == RenderResult::failed) {
    // Keep the last decoded frame available for a CPU snapshot. GL resources
    // are released by RenderingTeardown while the owning context is current.
    std::lock_guard lock(impl_->frames->mutex);
    impl_->ready.store(false, std::memory_order_release);
  }
  return outcome;
}

bool OpenGlVideoRenderer::CopyLatestNv12(
    std::string_view remote_id, std::vector<unsigned char> *output, int *width,
    int *height) const {
  if (!output || !width || !height) {
    return false;
  }
  std::vector<unsigned char> cpu_frame;
  NativeVideoFrameRef native_frame;
  {
    std::lock_guard lock(impl_->frames->mutex);
    const FrameSlot *newest = nullptr;
    for (const auto &slot : impl_->frames->slots) {
      if (slot.valid && slot.remote_id == remote_id &&
          (!newest || slot.sequence > newest->sequence)) {
        newest = &slot;
      }
    }
    if (!newest) {
      return false;
    }
    *width = newest->width;
    *height = newest->height;
    cpu_frame = newest->bytes;
    native_frame = newest->native_frame;
  }

  if (!cpu_frame.empty()) {
    *output = std::move(cpu_frame);
    return true;
  }
  if (const MiniRtcNativeVideoFrame *native = native_frame.Get()) {
    const size_t required_size =
        static_cast<size_t>(native->width) * native->height * 3U / 2U;
    output->resize(required_size);
    return native->copy_to_nv12(native->owner, output->data(),
                                output->size()) == 0;
  }
  return false;
}

} // namespace crossdesk
