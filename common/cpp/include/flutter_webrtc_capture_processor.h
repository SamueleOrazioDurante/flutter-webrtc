#ifndef FLUTTER_WEBRTC_CAPTURE_PROCESSOR_H_
#define FLUTTER_WEBRTC_CAPTURE_PROCESSOR_H_

#include <stdint.h>

// Optional external capture post-processing: libwebrtc's audio processing
// module runs the handler on every captured frame, before the encoder.
//
// The handler runs on the audio thread once per 10 ms frame and must not
// allocate, lock or block. `samples` is one deinterleaved plane (float S16),
// valid for `num_frames`, and is encoded as soon as the handler returns.

#if defined(_WIN32)
#define FLUTTER_WEBRTC_CAPTURE_EXPORT __declspec(dllexport)
#elif defined(__GNUC__)
#define FLUTTER_WEBRTC_CAPTURE_EXPORT __attribute__((visibility("default")))
#else
#define FLUTTER_WEBRTC_CAPTURE_EXPORT
#endif

#ifdef __cplusplus
namespace libwebrtc {
class RTCAudioProcessing;
}

namespace flutter_webrtc_plugin {
// Internal: called by FlutterWebRTCBase when it creates the audio processing
// module.
void FlutterCaptureProcessorAttach(libwebrtc::RTCAudioProcessing* module);

// Run the installed capture handler at |sample_rate_hz| (float S16 mono).
// On Windows this is the only path into the filter: MicrophoneCapturer calls
// it at 48 kHz before CaptureFrame. Linux uses APM capture post-processing.
void FlutterCaptureProcessorApplyFrame(float* samples,
                                       int32_t num_frames,
                                       int32_t sample_rate_hz);
}  // namespace flutter_webrtc_plugin

extern "C" {
#endif

typedef void (*flutter_webrtc_capture_handler_fn)(float* samples,
                                                  int32_t num_frames,
                                                  int32_t sample_rate_hz,
                                                  void* user_data);

// Registers `handler`; NULL removes the node. Returns 0 when installed, 1 when
// stored for the first peer connection, -1 when the platform has no hook and -2
// when libwebrtc's audio processing module could not be reached.
FLUTTER_WEBRTC_CAPTURE_EXPORT int32_t flutter_webrtc_set_capture_handler(
    flutter_webrtc_capture_handler_fn handler,
    void* user_data);

#ifdef __cplusplus
}
#endif

#endif  // FLUTTER_WEBRTC_CAPTURE_PROCESSOR_H_
