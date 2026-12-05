#include "flutter_webrtc_capture_processor.h"

#include <atomic>
#include <mutex>

#include "flutter_webrtc/flutter_web_r_t_c_plugin.h"
#include "rtc_audio_processing.h"

#if defined(_WIN32) || defined(__linux__)

namespace flutter_webrtc_plugin {
namespace {

// Read on the audio thread, written at setup only: no lock on the capture path.
std::atomic<flutter_webrtc_capture_handler_fn> g_handler{nullptr};
std::atomic<void*> g_user_data{nullptr};

class CaptureProcessor final
    : public libwebrtc::RTCAudioProcessing::CustomProcessing {
 public:
  void Initialize(int sample_rate_hz, int /*num_channels*/) override {
    sample_rate_hz_ = sample_rate_hz;
  }

  void Process(int /*num_bands*/,
               int num_frames,
               int /*buffer_size*/,
               float* buffer) override {
#if defined(_WIN32)
    (void)num_frames;
    (void)buffer;
    return;
#else
    const flutter_webrtc_capture_handler_fn handler =
        g_handler.load(std::memory_order_acquire);
    if (handler == nullptr || buffer == nullptr || num_frames <= 0)
      return;
    handler(buffer, num_frames, sample_rate_hz_ > 0 ? sample_rate_hz_ : 48000,
            g_user_data.load(std::memory_order_acquire));
#endif
  }

  void Reset(int new_rate) override {
    if (new_rate > 0) sample_rate_hz_ = new_rate;
  }

  void Release() override {}

 private:
  int sample_rate_hz_ = 0;
};

// Process lifetime: the module keeps the raw pointer and calls it from the
// audio thread, so it is never replaced while a callback may be running.
CaptureProcessor g_processor;

// Guards g_module (platform thread), never the audio thread.
std::mutex g_module_mutex;
libwebrtc::RTCAudioProcessing* g_module = nullptr;

void Apply(std::unique_lock<std::mutex>& lock) {
  if (!g_module)
    return;
  lock.unlock();
#if defined(_WIN32)
  // Always install the no-op processor (see Process). Never pass nullptr:
  // some libwebrtc builds assume a non-null capture post-processing slot
  // once audio send is active.
  g_module->SetCapturePostProcessing(&g_processor);
#else
  g_module->SetCapturePostProcessing(
      g_handler.load(std::memory_order_acquire) != nullptr ? &g_processor
                                                           : nullptr);
#endif
}

}  // namespace

void FlutterCaptureProcessorAttach(libwebrtc::RTCAudioProcessing* module) {
  std::unique_lock<std::mutex> lock(g_module_mutex);
  g_module = module;
  Apply(lock);
}

void FlutterCaptureProcessorApplyFrame(float* samples,
                                       int32_t num_frames,
                                       int32_t sample_rate_hz) {
  const flutter_webrtc_capture_handler_fn handler =
      g_handler.load(std::memory_order_acquire);
  if (handler == nullptr || samples == nullptr || num_frames <= 0) return;
  handler(samples, num_frames, sample_rate_hz,
          g_user_data.load(std::memory_order_acquire));
}

}  // namespace flutter_webrtc_plugin

extern "C" FLUTTER_WEBRTC_CAPTURE_EXPORT int32_t
flutter_webrtc_set_capture_handler(flutter_webrtc_capture_handler_fn handler,
                                   void* user_data) {
  flutter_webrtc_plugin::g_user_data.store(user_data,
                                           std::memory_order_release);
  flutter_webrtc_plugin::g_handler.store(handler, std::memory_order_release);
  std::unique_lock<std::mutex> lock(flutter_webrtc_plugin::g_module_mutex);
  // No module yet: Attach() installs the handler with the first peer
  // connection.
  if (!flutter_webrtc_plugin::g_module)
    return 1;
  flutter_webrtc_plugin::Apply(lock);
  return 0;
}

#else

namespace flutter_webrtc_plugin {

void FlutterCaptureProcessorAttach(libwebrtc::RTCAudioProcessing* /*module*/) {}

void FlutterCaptureProcessorApplyFrame(float* /*samples*/,
                                       int32_t /*num_frames*/,
                                       int32_t /*sample_rate_hz*/) {}

}  // namespace flutter_webrtc_plugin

extern "C" FLUTTER_WEBRTC_CAPTURE_EXPORT int32_t
flutter_webrtc_set_capture_handler(flutter_webrtc_capture_handler_fn handler,
                                   void* user_data) {
  (void)handler;
  (void)user_data;
  // Android, iOS and macOS own the capture path in their audio manager.
  return -1;
}

#endif  // _WIN32 || __linux__
