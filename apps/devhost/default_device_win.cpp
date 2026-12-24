#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include "default_device.h"
#include "platform/files.h"

namespace react2ap {
namespace {

using Microsoft::WRL::ComPtr;

// Null when there is none.
ComPtr<IMMDevice> find(bool isInput) {
    ComPtr<IMMDeviceEnumerator> devices;
    ComPtr<IMMDevice> device;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices))))
        devices->GetDefaultAudioEndpoint(isInput ? eCapture : eRender, eConsole, &device);
    return device;
}

}  // namespace

std::string defaultDevice(bool isInput) {
    const auto device = find(isInput);
    LPWSTR id = nullptr;
    if (!device || FAILED(device->GetId(&id))) return {};
    auto result = toUtf8(id);
    CoTaskMemFree(id);
    return result;
}

uint32_t defaultOutputRate() {
    const auto device = find(false);
    ComPtr<IAudioClient> client;
    WAVEFORMATEX* format = nullptr;
    if (!device || FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client)) ||
        FAILED(client->GetMixFormat(&format)))
        return 0;
    const uint32_t rate = format->nSamplesPerSec;
    CoTaskMemFree(format);
    return rate;
}

}  // namespace react2ap
