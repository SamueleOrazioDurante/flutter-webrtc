#include "flutter_screen_audio.h"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include "flutter_webrtc_base.h"

namespace flutter_webrtc_plugin {
namespace {

struct Session {
  uint32_t id = 0;
  std::string stream_id;
  std::string track_id;
  scoped_refptr<RTCAudioSource> source;
};

// The capturer only knows its session id, so the lookup is global.
std::mutex g_mutex;
std::map<uint32_t, std::shared_ptr<Session>> g_sessions;
std::atomic<uint32_t> g_next_session{1};

std::shared_ptr<Session> Find(uint32_t session) {
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto it = g_sessions.find(session);
  return it == g_sessions.end() ? nullptr : it->second;
}

}  // namespace

FlutterScreenAudio::FlutterScreenAudio(FlutterWebRTCBase* base) : base_(base) {}

FlutterScreenAudio::~FlutterScreenAudio() {
  ReleaseAll();
}

void FlutterScreenAudio::CreateScreenAudioTrack(
    std::unique_ptr<MethodResultProxy> result) {
  if (base_ == nullptr || base_->factory_.get() == nullptr) {
    result->Error("screen_audio_unavailable", "webrtc not initialized");
    return;
  }
  base_->EnsureWebRTCInitialized();

  auto session = std::make_shared<Session>();
  session->id = g_next_session.fetch_add(1);
  session->stream_id = base_->GenerateUUID();
  session->track_id = base_->GenerateUUID();

  // Same shape getDisplayMedia returns, so Dart reuses the MediaStream path.
  scoped_refptr<RTCMediaStream> stream =
      base_->factory_->CreateStream(session->stream_id.c_str());
  if (stream.get() == nullptr) {
    result->Error("screen_audio_unavailable", "stream creation failed");
    return;
  }

  // Content, not a voice: microphone processing would destroy it.
  RTCAudioOptions options;
  options.echo_cancellation = false;
  options.auto_gain_control = false;
  options.noise_suppression = false;

  const std::string source_label =
      "screen_audio_input_" + std::to_string(session->id);
  session->source = base_->factory_->CreateAudioSource(
      source_label.c_str(), RTCAudioSource::SourceType::kCustom, options);
  if (session->source.get() == nullptr) {
    result->Error("screen_audio_unavailable", "audio source creation failed");
    return;
  }

  scoped_refptr<RTCAudioTrack> track = base_->factory_->CreateAudioTrack(
      session->source, session->track_id.c_str());
  if (track.get() == nullptr) {
    result->Error("screen_audio_unavailable", "audio track creation failed");
    return;
  }

  stream->AddTrack(track);
  base_->local_tracks_[session->track_id] = track;
  base_->local_streams_[session->stream_id] = stream;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_sessions[session->id] = session;
  }

  EncodableMap response;
  response[EncodableValue("sessionId")] =
      EncodableValue(static_cast<int32_t>(session->id));
  response[EncodableValue("streamId")] = EncodableValue(session->stream_id);
  response[EncodableValue("trackId")] = EncodableValue(session->track_id);
  result->Success(EncodableValue(response));
}

void FlutterScreenAudio::ReleaseScreenAudioTrack(
    int32_t session_id,
    std::unique_ptr<MethodResultProxy> result) {
  if (session_id <= 0) {
    result->Error("screen_audio_unknown_session", "no such session");
    return;
  }
  const uint32_t session = static_cast<uint32_t>(session_id);
  std::shared_ptr<Session> entry;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto it = g_sessions.find(session);
    if (it != g_sessions.end()) {
      entry = it->second;
      g_sessions.erase(it);
    }
  }
  if (!entry || base_ == nullptr) {
    result->Error("screen_audio_unknown_session", "no such session");
    return;
  }
  base_->RemoveTracksForId(entry->track_id);
  base_->RemoveStreamForId(entry->stream_id);
  result->Success();
}

void FlutterScreenAudio::ReleaseAll() {
  std::vector<uint32_t> ids;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    ids.reserve(g_sessions.size());
    for (const auto& entry : g_sessions) ids.push_back(entry.first);
  }
  for (const uint32_t id : ids) {
    std::shared_ptr<Session> entry;
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      const auto it = g_sessions.find(id);
      if (it == g_sessions.end()) continue;
      entry = it->second;
      g_sessions.erase(it);
    }
    if (base_ == nullptr || !entry) continue;
    base_->RemoveTracksForId(entry->track_id);
    base_->RemoveStreamForId(entry->stream_id);
  }
}

int32_t ScreenAudioPush(uint32_t session,
                        const float* samples,
                        int32_t frames,
                        int32_t sample_rate,
                        int32_t channels) {
  if (samples == nullptr || frames <= 0 || sample_rate <= 0 || channels <= 0) {
    return -2;
  }
  // The shared_ptr keeps the source alive while this frame is pushed.
  const std::shared_ptr<Session> entry = Find(session);
  if (!entry || entry->source.get() == nullptr) return -1;

  // WebRTC's send path takes int16 only, so the float samples the capture
  // hands out are converted here once per session. Thread-local: no allocation.
  thread_local std::vector<int16_t> pcm;
  const size_t total = static_cast<size_t>(frames) *
                       static_cast<size_t>(channels);
  pcm.resize(total);
  for (size_t i = 0; i < total; ++i) {
    const float value = samples[i];
    const float clamped = value > 1.0f ? 1.0f : (value < -1.0f ? -1.0f : value);
    pcm[i] = static_cast<int16_t>(clamped * 32767.0f);
  }

  entry->source->CaptureFrame(pcm.data(), 16, sample_rate,
                              static_cast<size_t>(channels),
                              static_cast<size_t>(frames));
  return 0;
}

}  // namespace flutter_webrtc_plugin

FLUTTER_SCREEN_AUDIO_EXPORT int32_t flutter_webrtc_screen_audio_push(
    uint32_t session,
    const float* samples,
    int32_t frames,
    int32_t sample_rate,
    int32_t channels) {
  return flutter_webrtc_plugin::ScreenAudioPush(session, samples, frames,
                                                sample_rate, channels);
}
