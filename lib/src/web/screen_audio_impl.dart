import 'package:webrtc_interface/webrtc_interface.dart';

/// The browser captures screen audio itself, through getDisplayMedia: there is
/// no external source to feed here.
class ScreenAudioTrack {
  ScreenAudioTrack._(this.sessionId, this.streamId, this.stream, this.track);

  final int sessionId;
  final String streamId;
  final MediaStream stream;
  final MediaStreamTrack track;

  Future<void> release() async {}
}

Future<ScreenAudioTrack> createScreenAudioTrack() {
  throw UnsupportedError(
    'screen audio tracks are created by getDisplayMedia on the web',
  );
}
