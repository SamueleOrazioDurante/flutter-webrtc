#ifndef FLUTTER_SCREEN_AUDIO_H_
#define FLUTTER_SCREEN_AUDIO_H_

#include <stdint.h>

#include <string>

#include "flutter_common.h"
#include "rtc_audio_source.h"
#include "rtc_audio_track.h"
#include "rtc_media_stream.h"

// Screen-share audio: a custom source, a track and a stream. The capture lives
// outside this plugin (novyse_audio) and pushes blocks through the C ABI below.

namespace flutter_webrtc_plugin {

class FlutterWebRTCBase;

class FlutterScreenAudio {
 public:
  explicit FlutterScreenAudio(FlutterWebRTCBase* base);
  virtual ~FlutterScreenAudio();

  // Creates the stream, the source and the track.
  void CreateScreenAudioTrack(std::unique_ptr<MethodResultProxy> result);

  void ReleaseScreenAudioTrack(int32_t session,
                               std::unique_ptr<MethodResultProxy> result);

  // On shutdown: no capture thread may outlive its source.
  void ReleaseAll();

 private:
  FlutterWebRTCBase* base_;
};

}  // namespace flutter_webrtc_plugin

// The plugin is built with hidden visibility: these are exported by hand.
#if defined(_WIN32)
#define FLUTTER_SCREEN_AUDIO_EXPORT __declspec(dllexport)
#elif defined(__GNUC__)
#define FLUTTER_SCREEN_AUDIO_EXPORT __attribute__((visibility("default")))
#else
#define FLUTTER_SCREEN_AUDIO_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Interleaved float32, |frames| frames of |channels| at |sample_rate| Hz.
// Returns 0 on success, -1 for an unknown session, -2 for bad arguments.
FLUTTER_SCREEN_AUDIO_EXPORT int32_t flutter_webrtc_screen_audio_push(
    uint32_t session,
    const float* samples,
    int32_t frames,
    int32_t sample_rate,
    int32_t channels);

#ifdef __cplusplus
}
#endif

#endif  // FLUTTER_SCREEN_AUDIO_H_
