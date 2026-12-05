#ifdef _WIN32

#include "windows_audio_role.h"

#include <mmdeviceapi.h>
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>

namespace flutter_webrtc_plugin {
namespace {

// PKEY_Device_FriendlyName (avoid functiondiscoverykeys_devpkey.h / INITGUID).
constexpr PROPERTYKEY kPkeyDeviceFriendlyName = {
    {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}},
    14};

// CPolicyConfigClient + IPolicyConfig; SetDefaultEndpoint = vtable[13].
constexpr CLSID kClsidPolicyConfigClient = {
    0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};
constexpr IID kIidPolicyConfig = {
    0xf8679f50, 0x850a, 0x41cf, {0x9c, 0x72, 0x43, 0x0f, 0x29, 0x02, 0x90, 0xc8}};
constexpr int kSetDefaultEndpointSlot = 13;

std::mutex g_mu;
WindowsAudioDeviceRole g_role = WindowsAudioDeviceRole::kCommunications;
std::wstring g_saved_comms_render;
std::wstring g_saved_comms_capture;
bool g_console_active = false;

std::string Narrow(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr,
                              nullptr);
  if (n <= 1) return {};
  std::string out(static_cast<size_t>(n - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, out.data(), n, nullptr,
                      nullptr);
  return out;
}

std::string ToLower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

bool ContainsToken(const std::string& lower_name, const char* token) {
  return lower_name.find(token) != std::string::npos;
}

bool LooksLikeChat(const std::string& lower_name) {
  return ContainsToken(lower_name, "chat");
}

bool LooksLikeGame(const std::string& lower_name) {
  return ContainsToken(lower_name, "game") ||
         ContainsToken(lower_name, "earphone");
}

struct EndpointInfo {
  std::wstring id;
  std::string name;
};

std::wstring GetDefaultEndpointId(EDataFlow flow, ERole role) {
  IMMDeviceEnumerator* enumerator = nullptr;
  HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&enumerator));
  if (FAILED(hr) || !enumerator) return {};

  IMMDevice* device = nullptr;
  hr = enumerator->GetDefaultAudioEndpoint(flow, role, &device);
  enumerator->Release();
  if (FAILED(hr) || !device) return {};

  LPWSTR id = nullptr;
  hr = device->GetId(&id);
  device->Release();
  if (FAILED(hr) || !id) return {};
  std::wstring out(id);
  CoTaskMemFree(id);
  return out;
}

std::string FriendlyName(IMMDevice* device) {
  if (!device) return {};
  IPropertyStore* props = nullptr;
  if (FAILED(device->OpenPropertyStore(STGM_READ, &props)) || !props) return {};
  PROPVARIANT var;
  PropVariantInit(&var);
  std::string name;
  PROPERTYKEY key = kPkeyDeviceFriendlyName;
  if (SUCCEEDED(props->GetValue(key, &var)) && var.vt == VT_LPWSTR &&
      var.pwszVal) {
    name = Narrow(var.pwszVal);
  }
  PropVariantClear(&var);
  props->Release();
  return name;
}

std::vector<EndpointInfo> ListEndpoints(EDataFlow flow) {
  std::vector<EndpointInfo> out;
  IMMDeviceEnumerator* enumerator = nullptr;
  HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&enumerator));
  if (FAILED(hr) || !enumerator) return out;

  IMMDeviceCollection* collection = nullptr;
  hr = enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &collection);
  enumerator->Release();
  if (FAILED(hr) || !collection) return out;

  UINT count = 0;
  collection->GetCount(&count);
  for (UINT i = 0; i < count; ++i) {
    IMMDevice* device = nullptr;
    if (FAILED(collection->Item(i, &device)) || !device) continue;
    LPWSTR id = nullptr;
    if (FAILED(device->GetId(&id)) || !id) {
      device->Release();
      continue;
    }
    out.push_back(EndpointInfo{std::wstring(id), FriendlyName(device)});
    CoTaskMemFree(id);
    device->Release();
  }
  collection->Release();
  return out;
}

std::string NameForId(const std::vector<EndpointInfo>& list,
                      const std::wstring& id) {
  for (const auto& e : list) {
    if (e.id == id) return e.name;
  }
  return {};
}

// Prefer Game/Earphone, never Chat, when console==comms already (remap would
// be a no-op on headsets that default both roles to Chat).
std::wstring PickConsoleLikeEndpoint(EDataFlow flow,
                                     const std::wstring& console_id,
                                     const std::wstring& comms_id) {
  const auto list = ListEndpoints(flow);

  std::wstring game_id;
  std::wstring non_chat_id;
  for (const auto& e : list) {
    const std::string lower = ToLower(e.name);
    if (LooksLikeChat(lower)) continue;
    if (non_chat_id.empty()) non_chat_id = e.id;
    if (LooksLikeGame(lower) && game_id.empty()) game_id = e.id;
  }

  if (!game_id.empty()) return game_id;
  if (!non_chat_id.empty()) return non_chat_id;
  if (!console_id.empty()) return console_id;
  return comms_id;
}

bool SetDefaultEndpoint(const std::wstring& device_id, ERole role) {
  if (device_id.empty()) return false;

  IUnknown* unk = nullptr;
  HRESULT hr = CoCreateInstance(kClsidPolicyConfigClient, nullptr, CLSCTX_ALL,
                                kIidPolicyConfig, reinterpret_cast<void**>(&unk));
  if (FAILED(hr) || !unk) return false;

  void** vtable = *reinterpret_cast<void***>(unk);
  using Fn = HRESULT(STDMETHODCALLTYPE*)(IUnknown*, LPCWSTR, ERole);
  auto fn = reinterpret_cast<Fn>(vtable[kSetDefaultEndpointSlot]);
  hr = fn(unk, device_id.c_str(), role);
  unk->Release();
  return SUCCEEDED(hr);
}

bool ApplyConsoleRole(std::string* error_out) {
  const auto renders = ListEndpoints(eRender);
  const auto captures = ListEndpoints(eCapture);

  const std::wstring console_render = GetDefaultEndpointId(eRender, eConsole);
  const std::wstring console_capture = GetDefaultEndpointId(eCapture, eConsole);
  const std::wstring comms_render =
      GetDefaultEndpointId(eRender, eCommunications);
  const std::wstring comms_capture =
      GetDefaultEndpointId(eCapture, eCommunications);

  const std::wstring target_render =
      PickConsoleLikeEndpoint(eRender, console_render, comms_render);
  const std::wstring target_capture =
      PickConsoleLikeEndpoint(eCapture, console_capture, comms_capture);

  std::cerr << "[WindowsAudioRole] console render=\""
            << NameForId(renders, console_render) << "\" comms=\""
            << NameForId(renders, comms_render) << "\" → target=\""
            << NameForId(renders, target_render) << "\"\n";
  std::cerr << "[WindowsAudioRole] console capture=\""
            << NameForId(captures, console_capture) << "\" comms=\""
            << NameForId(captures, comms_capture) << "\" → target=\""
            << NameForId(captures, target_capture) << "\"\n";

  if (target_render.empty() && target_capture.empty()) {
    if (error_out) *error_out = "No console-like audio endpoints";
    return false;
  }

  if (!g_console_active) {
    g_saved_comms_render = comms_render;
    g_saved_comms_capture = comms_capture;
  }

  bool ok = true;
  int remapped = 0;
  if (!target_render.empty() && target_render != comms_render) {
    if (!SetDefaultEndpoint(target_render, eCommunications))
      ok = false;
    else
      ++remapped;
  }
  if (!target_capture.empty() && target_capture != comms_capture) {
    if (!SetDefaultEndpoint(target_capture, eCommunications))
      ok = false;
    else
      ++remapped;
  }

  if (!ok) {
    if (error_out) *error_out = "IPolicyConfig SetDefaultEndpoint failed";
    return false;
  }

  g_console_active = true;
  std::cerr << "[WindowsAudioRole] role=console remapped=" << remapped << "\n";
  return true;
}

bool ApplyCommunicationsRole() {
  if (!g_console_active) return true;

  if (!g_saved_comms_render.empty()) {
    SetDefaultEndpoint(g_saved_comms_render, eCommunications);
  }
  if (!g_saved_comms_capture.empty()) {
    SetDefaultEndpoint(g_saved_comms_capture, eCommunications);
  }
  g_saved_comms_render.clear();
  g_saved_comms_capture.clear();
  g_console_active = false;
  std::cerr << "[WindowsAudioRole] role=communications (restored)\n";
  return true;
}

}  // namespace

bool SetWindowsAudioDeviceRole(WindowsAudioDeviceRole role,
                               std::string* error_out) {
  std::lock_guard<std::mutex> lock(g_mu);

  HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  const bool need_uninit = (init == S_OK || init == S_FALSE);

  bool ok = true;
  if (role == WindowsAudioDeviceRole::kConsole) {
    ok = ApplyConsoleRole(error_out);
  } else {
    ok = ApplyCommunicationsRole();
  }
  if (ok) g_role = role;

  if (need_uninit) CoUninitialize();
  return ok;
}

WindowsAudioDeviceRole GetWindowsAudioDeviceRole() {
  std::lock_guard<std::mutex> lock(g_mu);
  return g_role;
}

}  // namespace flutter_webrtc_plugin

#endif  // _WIN32
