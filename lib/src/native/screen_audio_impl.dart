import 'package:webrtc_interface/webrtc_interface.dart';

import 'media_stream_impl.dart';
import 'media_stream_track_impl.dart';
import 'utils.dart';

/// A screen-share audio track whose samples come from outside WebRTC: the
/// novyse_audio plugin pushes 10 ms blocks into [sessionId].
class ScreenAudioTrack {
  ScreenAudioTrack._(this.sessionId, this.streamId, this.stream, this.track);

  /// What the capturer pushes with.
  final int sessionId;

  /// The stream the track belongs to, as WebRTC knows it.
  final String streamId;

  final MediaStream stream;

  final MediaStreamTrack track;

  /// Drops the track and the stream; a late push then only returns -1.
  Future<void> release() async {
    try {
      await WebRTC.invokeMethod('releaseScreenAudioTrack', <String, dynamic>{
        'sessionId': sessionId,
      });
    } catch (_) {
      // Already released, or the plugin is shutting down.
    }
  }
}

/// Creates the source, the track and the stream on the native side.
Future<ScreenAudioTrack> createScreenAudioTrack() async {
  final response = await WebRTC.invokeMethod<Map<dynamic, dynamic>, dynamic>(
    'createScreenAudioTrack',
  );
  if (response == null) {
    throw StateError('screen audio track was not created');
  }
  final sessionId = response['sessionId'] as int;
  final streamId = response['streamId'] as String;
  final trackId = response['trackId'] as String;
  final track = MediaStreamTrackNative(
    trackId,
    'screen_audio',
    'audio',
    true,
    '',
    const {},
  );
  final stream = MediaStreamNative.fromMap(<dynamic, dynamic>{
    'streamId': streamId,
    'ownerTag': '',
    'audioTracks': [
      <dynamic, dynamic>{
        'id': trackId,
        'label': 'screen_audio',
        'kind': 'audio',
        'enabled': true,
        'settings': const <dynamic, dynamic>{},
      },
    ],
    'videoTracks': const <dynamic>[],
  });
  return ScreenAudioTrack._(sessionId, streamId, stream, track);
}
