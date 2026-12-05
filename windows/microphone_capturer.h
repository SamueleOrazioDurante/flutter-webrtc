#ifndef MICROPHONE_CAPTURER_H_
#define MICROPHONE_CAPTURER_H_

#ifdef _WIN32

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <audioclient.h>
#include <windows.h>

#include "rtc_audio_source.h"

namespace flutter_webrtc_plugin {

using namespace libwebrtc;

// WASAPI mic → custom RTCAudioSource. Bypasses ADM recording, which on
// Windows often muffles / resamples outbound audio vs Chrome getUserMedia.
class MicrophoneCapturer {
 public:
  MicrophoneCapturer();
  ~MicrophoneCapturer();

  // Empty device_id → default capture (eCommunications, then eConsole).
  bool Start(const std::string& device_id, scoped_refptr<RTCAudioSource> source);
  bool SwitchDevice(const std::string& device_id);
  void Stop();

  bool IsRunning() const { return running_.load(); }
  const std::string& device_id() const { return device_id_; }
  int sample_rate() const { return out_sample_rate_; }

 private:
  IAudioClient* TryInitCapture(const std::string& device_id);
  void ReleaseCapture();
  void CaptureThread();
  void FeederThread();

  scoped_refptr<RTCAudioSource> source_;
  std::string device_id_;
  std::atomic<bool> running_{false};
  std::thread capture_thread_;
  std::thread feeder_thread_;

  IAudioClient* audio_client_ = nullptr;
  IAudioCaptureClient* capture_client_ = nullptr;
  WAVEFORMATEX* mix_format_ = nullptr;
  HANDLE buffer_ready_event_ = nullptr;

  std::mutex ring_mutex_;
  std::vector<int16_t> ring_buf_;
  size_t ring_capacity_frames_ = 0;
  size_t ring_write_frame_ = 0;
  size_t ring_read_frame_ = 0;
  size_t ring_frames_avail_ = 0;

  int capture_sample_rate_ = 0;
  int out_sample_rate_ = 48000;
  size_t out_channels_ = 1;

  using SampleExtractor = int16_t (*)(const BYTE*);

  static int16_t ExtractFloat32(const BYTE* ptr) {
    float v = *reinterpret_cast<const float*>(ptr);
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    return static_cast<int16_t>(v * 32767.0f);
  }
  static int16_t ExtractInt32(const BYTE* ptr) {
    return static_cast<int16_t>((*reinterpret_cast<const INT32*>(ptr)) >> 16);
  }
  static int16_t ExtractInt24(const BYTE* ptr) {
    INT32 s = static_cast<INT32>(ptr[0] | (ptr[1] << 8) | (ptr[2] << 16));
    if (s & 0x00800000) s |= static_cast<INT32>(0xFF000000);
    return static_cast<int16_t>(s >> 8);
  }
  static int16_t ExtractInt16(const BYTE* ptr) {
    return *reinterpret_cast<const int16_t*>(ptr);
  }
};

}  // namespace flutter_webrtc_plugin

#endif  // _WIN32
#endif  // MICROPHONE_CAPTURER_H_
