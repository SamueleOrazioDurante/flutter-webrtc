#ifdef _WIN32

#include "microphone_capturer.h"

#include "flutter_webrtc_capture_processor.h"

#include <avrt.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <timeapi.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>

namespace flutter_webrtc_plugin {
namespace {

// PKEY_Device_FriendlyName without functiondiscoverykeys_devpkey.h.
constexpr PROPERTYKEY kPkeyDeviceFriendlyName = {
    {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}},
    14};

std::string WideToUtf8(const wchar_t* wide) {
  if (!wide) return {};
  int len = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
  if (len <= 1) return {};
  std::string out(static_cast<size_t>(len - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), len, nullptr, nullptr);
  return out;
}

std::string ToLowerAscii(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

bool DeviceIdMatches(const std::string& wanted, const std::string& candidate) {
  if (wanted.empty() || candidate.empty()) return false;
  const std::string a = ToLowerAscii(wanted);
  const std::string b = ToLowerAscii(candidate);
  return a == b || a.find(b) != std::string::npos || b.find(a) != std::string::npos;
}

bool LooksLikeLoopbackOrMix(const std::string& label_utf8) {
  const std::string l = ToLowerAscii(label_utf8);
  return l.find("stereo mix") != std::string::npos ||
         l.find("what u hear") != std::string::npos ||
         l.find("wave out") != std::string::npos ||
         l.find("missaggio") != std::string::npos ||
         l.find("loopback") != std::string::npos ||
         l.find("cable output") != std::string::npos;
}

std::string DeviceFriendlyName(IMMDevice* device) {
  IPropertyStore* props = nullptr;
  if (FAILED(device->OpenPropertyStore(STGM_READ, &props)) || !props) return {};
  PROPVARIANT var;
  PropVariantInit(&var);
  std::string label;
  PROPERTYKEY key = kPkeyDeviceFriendlyName;
  if (SUCCEEDED(props->GetValue(key, &var)) && var.vt == VT_LPWSTR &&
      var.pwszVal) {
    label = WideToUtf8(var.pwszVal);
  }
  PropVariantClear(&var);
  props->Release();
  return label;
}

IMMDevice* DefaultCapture(IMMDeviceEnumerator* enumerator) {
  IMMDevice* device = nullptr;
  HRESULT hr =
      enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &device);
  if (FAILED(hr) || !device) {
    hr = enumerator->GetDefaultAudioEndpoint(eCapture, eCommunications, &device);
  }
  return SUCCEEDED(hr) ? device : nullptr;
}

IMMDevice* FindCaptureDevice(IMMDeviceEnumerator* enumerator,
                             const std::string& device_id) {
  if (!enumerator) return nullptr;
  if (device_id.empty()) return DefaultCapture(enumerator);

  IMMDeviceCollection* collection = nullptr;
  if (FAILED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE,
                                            &collection)) ||
      !collection) {
    return nullptr;
  }

  UINT count = 0;
  collection->GetCount(&count);
  IMMDevice* matched = nullptr;
  IMMDevice* first_real = nullptr;

  for (UINT i = 0; i < count; ++i) {
    IMMDevice* device = nullptr;
    if (FAILED(collection->Item(i, &device)) || !device) continue;

    LPWSTR id_w = nullptr;
    if (FAILED(device->GetId(&id_w)) || !id_w) {
      device->Release();
      continue;
    }
    const std::string id = WideToUtf8(id_w);
    CoTaskMemFree(id_w);
    const std::string label = DeviceFriendlyName(device);

    if (!LooksLikeLoopbackOrMix(label) && !first_real) {
      first_real = device;
      first_real->AddRef();
    }

    if (DeviceIdMatches(device_id, id) || DeviceIdMatches(device_id, label)) {
      matched = device;
      matched->AddRef();
      device->Release();
      break;
    }
    device->Release();
  }
  collection->Release();

  if (matched) {
    if (first_real) first_real->Release();
    return matched;
  }
  if (first_real) return first_real;
  return DefaultCapture(enumerator);
}

}  // namespace

MicrophoneCapturer::MicrophoneCapturer() = default;

MicrophoneCapturer::~MicrophoneCapturer() {
  Stop();
}

void MicrophoneCapturer::ReleaseCapture() {
  if (audio_client_) {
    audio_client_->Stop();
  }
  if (capture_client_) {
    capture_client_->Release();
    capture_client_ = nullptr;
  }
  if (audio_client_) {
    audio_client_->Release();
    audio_client_ = nullptr;
  }
  if (mix_format_) {
    CoTaskMemFree(mix_format_);
    mix_format_ = nullptr;
  }
  if (buffer_ready_event_) {
    CloseHandle(buffer_ready_event_);
    buffer_ready_event_ = nullptr;
  }
  source_ = nullptr;
}

bool MicrophoneCapturer::Start(const std::string& device_id,
                               scoped_refptr<RTCAudioSource> source) {
  if (running_) return true;
  if (!source) return false;

  source_ = source;
  device_id_ = device_id;

  audio_client_ = TryInitCapture(device_id_);
  if (!audio_client_) {
    source_ = nullptr;
    return false;
  }

  buffer_ready_event_ = CreateEvent(nullptr, FALSE, FALSE, nullptr);
  if (!buffer_ready_event_ ||
      FAILED(audio_client_->SetEventHandle(buffer_ready_event_)) ||
      FAILED(audio_client_->GetService(IID_PPV_ARGS(&capture_client_))) ||
      FAILED(audio_client_->Start())) {
    ReleaseCapture();
    return false;
  }

  capture_sample_rate_ = static_cast<int>(mix_format_->nSamplesPerSec);
  out_sample_rate_ = 48000;
  out_channels_ = 1;
  if (capture_sample_rate_ < 8000) {
    ReleaseCapture();
    return false;
  }

  const size_t frames_per_10ms =
      static_cast<size_t>(capture_sample_rate_) / 100;
  ring_capacity_frames_ = 50 * frames_per_10ms;  // 500 ms
  ring_buf_.assign(ring_capacity_frames_ * out_channels_, int16_t{0});
  ring_write_frame_ = ring_read_frame_ = ring_frames_avail_ = 0;

  running_ = true;
  capture_thread_ = std::thread(&MicrophoneCapturer::CaptureThread, this);
  feeder_thread_ = std::thread(&MicrophoneCapturer::FeederThread, this);
  return true;
}

bool MicrophoneCapturer::SwitchDevice(const std::string& device_id) {
  if (!source_) return false;
  auto source = source_;
  Stop();
  return Start(device_id, source);
}

void MicrophoneCapturer::Stop() {
  if (!running_) {
    ReleaseCapture();
    return;
  }

  running_ = false;
  if (buffer_ready_event_) SetEvent(buffer_ready_event_);
  if (capture_thread_.joinable()) capture_thread_.join();
  if (feeder_thread_.joinable()) feeder_thread_.join();
  ReleaseCapture();
}

IAudioClient* MicrophoneCapturer::TryInitCapture(const std::string& device_id) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);

  IMMDeviceEnumerator* enumerator = nullptr;
  HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&enumerator));
  if (FAILED(hr) || !enumerator) return nullptr;

  IMMDevice* device = FindCaptureDevice(enumerator, device_id);
  enumerator->Release();
  if (!device) return nullptr;

  if (LPWSTR id_w = nullptr; SUCCEEDED(device->GetId(&id_w)) && id_w) {
    device_id_ = WideToUtf8(id_w);
    CoTaskMemFree(id_w);
  }

  IAudioClient* client = nullptr;
  hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                        reinterpret_cast<void**>(&client));
  device->Release();
  if (FAILED(hr) || !client) return nullptr;

  // Other = no communications ducking. Must be set before Initialize.
  if (IAudioClient2* client2 = nullptr;
      SUCCEEDED(client->QueryInterface(IID_PPV_ARGS(&client2))) && client2) {
    AudioClientProperties props = {};
    props.cbSize = sizeof(props);
    props.bIsOffload = FALSE;
    props.eCategory = AudioCategory_Other;
    client2->SetClientProperties(&props);
    client2->Release();
  }

  WAVEFORMATEX* fmt = nullptr;
  hr = client->GetMixFormat(&fmt);
  if (FAILED(hr) || !fmt) {
    client->Release();
    return nullptr;
  }

  REFERENCE_TIME buffer_duration = 0;
  if (IAudioClient3* client3 = nullptr;
      SUCCEEDED(client->QueryInterface(IID_PPV_ARGS(&client3))) && client3) {
    UINT32 default_period = 0, fundamental = 0, min_period = 0, max_period = 0;
    if (SUCCEEDED(client3->GetSharedModeEnginePeriod(
            fmt, &default_period, &fundamental, &min_period, &max_period))) {
      buffer_duration =
          static_cast<REFERENCE_TIME>(10000000LL * min_period / fmt->nSamplesPerSec);
    }
    client3->Release();
  }

  hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                          AUDCLNT_STREAMFLAGS_EVENTCALLBACK, buffer_duration, 0,
                          fmt, nullptr);
  if (FAILED(hr)) {
    CoTaskMemFree(fmt);
    client->Release();
    return nullptr;
  }

  mix_format_ = fmt;
  return client;
}

void MicrophoneCapturer::CaptureThread() {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  DWORD task_index = 0;
  HANDLE task = AvSetMmThreadCharacteristicsW(L"Audio", &task_index);

  const size_t in_channels = mix_format_->nChannels;
  const int bits = mix_format_->wBitsPerSample;

  bool is_float = (mix_format_->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);
  if (mix_format_->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
    auto* ext = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix_format_);
    static const GUID kSubtypeFloat = {
        0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
    is_float = (ext->SubFormat == kSubtypeFloat);
  }

  SampleExtractor extractor = ExtractInt16;
  if (is_float && bits == 32) extractor = ExtractFloat32;
  else if (!is_float && bits == 32) extractor = ExtractInt32;
  else if (!is_float && bits == 24) extractor = ExtractInt24;

  const size_t bytes_per_sample = static_cast<size_t>(bits) / 8;
  std::vector<int16_t> conv;

  while (running_) {
    const DWORD wait = WaitForSingleObject(buffer_ready_event_, 200);
    if (!running_) break;
    if (wait == WAIT_TIMEOUT) continue;
    if (wait != WAIT_OBJECT_0) break;

    UINT32 packet_size = 0;
    while (SUCCEEDED(capture_client_->GetNextPacketSize(&packet_size)) &&
           packet_size > 0) {
      BYTE* data = nullptr;
      UINT32 num_frames = 0;
      DWORD flags = 0;
      if (FAILED(capture_client_->GetBuffer(&data, &num_frames, &flags, nullptr,
                                            nullptr))) {
        break;
      }

      if (num_frames > 0) {
        const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
        if (!silent) {
          conv.resize(num_frames);
          for (size_t f = 0; f < num_frames; ++f) {
            const BYTE* frame_ptr = data + (f * in_channels * bytes_per_sample);
            const int16_t left = extractor(frame_ptr);
            const int16_t right =
                (in_channels > 1) ? extractor(frame_ptr + bytes_per_sample) : left;
            conv[f] = static_cast<int16_t>((static_cast<int32_t>(left) + right) / 2);
          }
        }

        std::lock_guard<std::mutex> lock(ring_mutex_);
        for (size_t f = 0; f < num_frames; ++f) {
          if (ring_frames_avail_ >= ring_capacity_frames_) {
            ring_read_frame_ = (ring_read_frame_ + 1) % ring_capacity_frames_;
            --ring_frames_avail_;
          }
          const size_t write_pos = ring_write_frame_;
          ring_buf_[write_pos] = silent ? int16_t{0} : conv[f];
          ring_write_frame_ = (ring_write_frame_ + 1) % ring_capacity_frames_;
          ++ring_frames_avail_;
        }
      }
      capture_client_->ReleaseBuffer(num_frames);
    }
  }

  if (task) AvRevertMmThreadCharacteristics(task);
  CoUninitialize();
}

void MicrophoneCapturer::FeederThread() {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  DWORD task_index = 0;
  HANDLE task = AvSetMmThreadCharacteristicsW(L"Audio", &task_index);

  const int capture_rate = capture_sample_rate_;
  const int out_rate = out_sample_rate_;
  const size_t frames_per_10ms = static_cast<size_t>(out_rate) / 100;
  const size_t target_prebuf = 8 * frames_per_10ms;   // 80 ms
  const size_t max_buffered = 20 * frames_per_10ms;   // 200 ms
  const double step =
      capture_rate > 0 ? static_cast<double>(capture_rate) / out_rate : 1.0;

  std::vector<int16_t> feed(frames_per_10ms, int16_t{0});
  std::vector<float> float_feed(frames_per_10ms, 0.0f);
  bool prebuffering = true;
  double read_pos = 0.0;

  HANDLE timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
  LARGE_INTEGER due = {};
  due.QuadPart = -100000LL;  // 10 ms
  SetWaitableTimer(timer, &due, 10, nullptr, nullptr, FALSE);
  timeBeginPeriod(10);

  auto feeder_start = std::chrono::steady_clock::now();
  bool feeder_start_valid = false;
  int64_t total_frames_del = 0;

  while (running_) {
    if (WaitForSingleObject(timer, 40) == WAIT_FAILED) break;
    if (!running_) break;

    if (feeder_start_valid) {
      const double elapsed =
          std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                        feeder_start)
              .count();
      const int64_t expected = static_cast<int64_t>(elapsed * out_rate);
      if (total_frames_del > expected + static_cast<int64_t>(frames_per_10ms)) {
        continue;
      }
    }

    std::fill(feed.begin(), feed.end(), int16_t{0});
    {
      std::lock_guard<std::mutex> lock(ring_mutex_);

      if (ring_frames_avail_ > max_buffered) {
        const size_t drop = ring_frames_avail_ - max_buffered;
        ring_read_frame_ = (ring_read_frame_ + drop) % ring_capacity_frames_;
        ring_frames_avail_ -= drop;
        read_pos = 0.0;
      }

      if (prebuffering) {
        if (ring_frames_avail_ < target_prebuf) continue;
        prebuffering = false;
        feeder_start = std::chrono::steady_clock::now();
        feeder_start_valid = true;
        read_pos = 0.0;
      }

      if (ring_frames_avail_ == 0) {
        // silence tick
      } else if (capture_rate == out_rate) {
        const size_t to_copy = (ring_frames_avail_ < frames_per_10ms)
                                   ? ring_frames_avail_
                                   : frames_per_10ms;
        for (size_t f = 0; f < to_copy; ++f) {
          feed[f] = ring_buf_[ring_read_frame_];
          ring_read_frame_ = (ring_read_frame_ + 1) % ring_capacity_frames_;
        }
        ring_frames_avail_ -= to_copy;
      } else {
        for (size_t f = 0; f < frames_per_10ms; ++f) {
          if (ring_frames_avail_ < 2) break;
          const size_t i0 = static_cast<size_t>(read_pos);
          const double frac = read_pos - static_cast<double>(i0);
          if (i0 + 1 >= ring_frames_avail_) break;
          const size_t idx0 = (ring_read_frame_ + i0) % ring_capacity_frames_;
          const size_t idx1 = (ring_read_frame_ + i0 + 1) % ring_capacity_frames_;
          const int16_t s0 = ring_buf_[idx0];
          const int16_t s1 = ring_buf_[idx1];
          feed[f] = static_cast<int16_t>(s0 + (s1 - s0) * frac);
          read_pos += step;
        }
        const size_t consumed = static_cast<size_t>(read_pos);
        if (consumed > 0 && consumed <= ring_frames_avail_) {
          ring_read_frame_ = (ring_read_frame_ + consumed) % ring_capacity_frames_;
          ring_frames_avail_ -= consumed;
          read_pos -= static_cast<double>(consumed);
        }
      }
    }

    if (source_) {
      // Same float-S16 format as APM capture post-processing (Linux ADM path).
      for (size_t i = 0; i < frames_per_10ms; ++i) {
        float_feed[i] = static_cast<float>(feed[i]);
      }
      FlutterCaptureProcessorApplyFrame(float_feed.data(),
                                        static_cast<int32_t>(frames_per_10ms),
                                        out_rate);
      for (size_t i = 0; i < frames_per_10ms; ++i) {
        const float v = float_feed[i];
        feed[i] = static_cast<int16_t>(
            v < -32768.0f ? -32768.0f : (v > 32767.0f ? 32767.0f : v));
      }
      source_->CaptureFrame(feed.data(), 16, out_rate, /*channels=*/1,
                            frames_per_10ms);
      total_frames_del += static_cast<int64_t>(frames_per_10ms);
    }
  }

  CancelWaitableTimer(timer);
  CloseHandle(timer);
  timeEndPeriod(10);
  if (task) AvRevertMmThreadCharacteristics(task);
  CoUninitialize();
}

}  // namespace flutter_webrtc_plugin

#endif  // _WIN32
