#ifndef WINDOWS_AUDIO_ROLE_H_
#define WINDOWS_AUDIO_ROLE_H_

#ifdef _WIN32

#include <string>

namespace flutter_webrtc_plugin {

// Which Windows endpoint *role* WebRTC/ADM should effectively use.
//
// Console (initialize default) points Communications at a Game/non-Chat
// endpoint (by name when console==comms already). Communications leaves OS
// defaults alone. Set only from WebRTC.initialize(options.windowsAudioDeviceRole).
enum class WindowsAudioDeviceRole {
  kCommunications,  // leave OS defaults alone
  kConsole,         // prefer Game / non-Chat for Communications
};

// Applies [role]. Returns false only on hard failure (e.g. PolicyConfig
// missing when switching to Console). Communications always succeeds.
bool SetWindowsAudioDeviceRole(WindowsAudioDeviceRole role,
                               std::string* error_out = nullptr);

WindowsAudioDeviceRole GetWindowsAudioDeviceRole();

}  // namespace flutter_webrtc_plugin

#endif  // _WIN32
#endif  // WINDOWS_AUDIO_ROLE_H_
