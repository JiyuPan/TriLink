#include "NativeAudio.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <endpointvolume.h>
#include <emmintrin.h>
#include <wrl.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "mmdevapi.lib")
#pragma comment(lib, "uuid.lib")

namespace {
using namespace Microsoft::WRL;
using namespace std::chrono;
using Clock = steady_clock;
constexpr UINT32 frames = 480; // 10 ms, 48 kHz PCM16
constexpr size_t bytes = frames * 4;
constexpr WAVEFORMATEX format{WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0};
constexpr DWORD streamFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
    AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;

void check(HRESULT hr) { if (FAILED(hr)) throw hr; }
void require(bool valid) { if (!valid) throw E_FAIL; }

struct Apartment {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~Apartment() { if (SUCCEEDED(hr)) CoUninitialize(); }
};

struct Event {
    HANDLE h;
    std::atomic<bool> pending{false};
    explicit Event(bool manual = true) : h(CreateEventW(nullptr, manual, FALSE, nullptr)) {}
    Event(const Event&) = delete;
    Event& operator=(const Event&) = delete;
    ~Event() { if (h) CloseHandle(h); }
    void signal() { pending.store(true); SetEvent(h); }
    void reset() { ResetEvent(h); pending.store(false); }
    // Only for our manual-reset events. Avoid polling kernel handles per PCM packet.
    bool set() const { return pending.load(); }
};

ComPtr<IMMDeviceEnumerator> devices() {
    ComPtr<IMMDeviceEnumerator> e;
    check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&e)));
    return e;
}

ComPtr<IMMDevice> defaultOutput(IMMDeviceEnumerator* e) {
    ComPtr<IMMDevice> d;
    check(e->GetDefaultAudioEndpoint(eRender, eMultimedia, &d));
    return d;
}

std::wstring deviceId(IMMDevice* device) {
    LPWSTR raw = nullptr;
    check(device->GetId(&raw));
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> id(raw, CoTaskMemFree);
    require(raw != nullptr);
    return raw;
}

std::wstring displayName(IMMDevice* device) {
    ComPtr<IPropertyStore> props;
    if (FAILED(device->OpenPropertyStore(STGM_READ, &props))) return {};
    PROPVARIANT v{};
    std::wstring label;
    if (SUCCEEDED(props->GetValue(PKEY_Device_DeviceDesc, &v)) && v.vt == VT_LPWSTR && v.pwszVal) {
        auto n = wcsnlen_s(v.pwszVal, 65);
        if (n && n <= 64 && !wcspbrk(v.pwszVal, L"\r\n\t<>")) label.assign(v.pwszVal,n);
    }
    PropVariantClear(&v);
    return label;
}

// Mix format and localized display names do not distinguish VB-CABLE's two
// render pins. The mic may use only the original speaker pin.
enum class Cable { none, standard, multi, other };
constexpr bool playbackCable(Cable c) {
    return c == Cable::standard || c == Cable::multi;
}

constexpr bool sameName(const wchar_t* text, const wchar_t* lower) {
    while (*text) {
        wchar_t ch = *text++;
        if (ch == L' ' || ch == L'\t') continue;
        if (ch >= L'A' && ch <= L'Z') ch += L'a' - L'A';
        if (ch != *lower++) return false;
    }
    return !*lower;
}
static_assert(sameName(L"CABLE In 16 Ch", L"cablein16ch") &&
              sameName(L"CABLE In 16ch", L"cablein16ch") &&
              !sameName(L"CABLE In 16ch", L"cableinput"));

// Windows edits DeviceDesc when a user renames an endpoint. Driver identity
// and endpoint form remain stable, including with a translated display name.
constexpr Cable classifyCable(bool vb, bool driver, DWORD form, bool namedInput, bool namedMulti) {
    if (!vb) return Cable::none;
    if (form == LineLevel && (driver || namedMulti)) return Cable::multi;
    if (form == Speakers && namedMulti) return Cable::multi;
    if (form == Speakers && (driver || namedInput)) return Cable::standard;
    return Cable::other;
}
static_assert(classifyCable(true,true,Speakers,false,false)==Cable::standard &&
              classifyCable(true,true,LineLevel,false,false)==Cable::multi &&
              classifyCable(false,true,Speakers,true,false)==Cable::none &&
              classifyCable(true,false,Headphones,true,false)==Cable::other);

Cable cableType(IMMDevice* device) {
    ComPtr<IPropertyStore> props;
    check(device->OpenPropertyStore(STGM_READ, &props));
    auto matches = [&](REFPROPERTYKEY key, LPCWSTR name) {
        PROPVARIANT value{};
        const bool match = SUCCEEDED(props->GetValue(key, &value)) && value.vt == VT_LPWSTR &&
                           value.pwszVal && sameName(value.pwszVal, name);
        PropVariantClear(&value);
        return match;
    };
    if (!matches(PKEY_DeviceInterface_FriendlyName, L"vb-audiovirtualcable")) return Cable::none;
    PROPVARIANT value{};
    const DWORD form = SUCCEEDED(props->GetValue(PKEY_AudioEndpoint_FormFactor, &value)) &&
                       value.vt == VT_UI4 ? value.ulVal : UnknownFormFactor;
    PropVariantClear(&value);
    static constexpr PROPERTYKEY matchingId =
        {{0xa8b865dd,0x2e3d,0x4094,{0xad,0x97,0xe5,0x93,0xa7,0x0c,0x75,0xd6}},8};
    return classifyCable(true, matches(matchingId,L"vbaudiovacwdm"), form,
                         matches(PKEY_Device_DeviceDesc,L"cableinput"),
                         matches(PKEY_Device_DeviceDesc,L"cablein16ch"));
}

ComPtr<IMMDevice> findCable(IMMDeviceEnumerator* e, bool* playback=nullptr, Cable wanted=Cable::standard) {
    ComPtr<IMMDeviceCollection> list;
    ComPtr<IMMDevice> found;
    check(e->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &list));
    UINT count = 0;
    check(list->GetCount(&count));
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> d;
        if (FAILED(list->Item(i, &d))) continue;
        try {
            const auto type = cableType(d.Get());
            if (playback && playbackCable(type)) *playback = true;
            if (type == wanted) {
                if (found) return {}; // No arbitrary choice between duplicate drivers.
                found = d;
            }
        } catch (HRESULT) {
            // An endpoint disappeared during enumeration. Keep checking the others.
        }
    }
    return found;
}

constexpr std::array<ERole, 3> roles{eConsole, eMultimedia, eCommunications};

ComPtr<IMMDevice> roleOutput(IMMDeviceEnumerator* e, ERole role) {
    ComPtr<IMMDevice> result;
    HRESULT hr = e->GetDefaultAudioEndpoint(eRender, role, &result);
    if (hr != HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) check(hr);
    return result;
}

bool cableInUse(IMMDeviceEnumerator* e) {
    for (auto role : roles) {
        auto endpoint = roleOutput(e, role);
        if (endpoint && cableType(endpoint.Get()) != Cable::none) return true;
    }
    return false;
}

// Never pick a virtual, remote or unclassified device for local playback.
// A speaker label alone is not evidence of a physical output.
bool physical(IMMDevice* device) {
    DWORD state = 0;
    if (!device || FAILED(device->GetState(&state)) || state != DEVICE_STATE_ACTIVE ||
        cableType(device) != Cable::none) return false;
    ComPtr<IPropertyStore> props;
    check(device->OpenPropertyStore(STGM_READ, &props));
    PROPVARIANT value{};
    const DWORD form = SUCCEEDED(props->GetValue(PKEY_AudioEndpoint_FormFactor, &value)) &&
                       value.vt == VT_UI4 ? value.ulVal : UnknownFormFactor;
    PropVariantClear(&value);
    if (form != Speakers && form != Headphones && form != Headset &&
        form != DigitalAudioDisplayDevice && form != SPDIF) return false;
    bool known = false;
    if (SUCCEEDED(props->GetValue(PKEY_Device_EnumeratorName, &value)) &&
        value.vt == VT_LPWSTR && value.pwszVal) {
        for (auto bus : {L"HDAUDIO", L"INTELAUDIO", L"USB", L"PCI", L"BTHENUM",
                         L"BTHHFENUM", L"BTHLEDEVICE"})
            if (!_wcsicmp(value.pwszVal, bus)) { known = true; break; }
    }
    PropVariantClear(&value);
    return known;
}

// Windows has no public setter on IMMDeviceEnumerator. Use only the known
// policy IID/ABI; an unavailable interface leaves the original defaults intact.
struct __declspec(uuid("f8679f50-850a-41cf-9c72-430f290290c8")) OutputPolicy : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(LPCWSTR, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(LPCWSTR, INT, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(LPCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(LPCWSTR, WAVEFORMATEX*, WAVEFORMATEX*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(LPCWSTR, INT, INT64*, INT64*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(LPCWSTR, INT64*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(LPCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(LPCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(LPCWSTR, INT, const PROPERTYKEY*, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(LPCWSTR, INT, const PROPERTYKEY*, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(LPCWSTR, ERole) = 0;
};
struct __declspec(uuid("870af99c-171d-4f9e-af0d-e63df40c2bc9")) OutputPolicyClient;

struct DefaultRole {
    std::wstring original;
    bool cable = false, owned = false;
    std::atomic<bool> expectLocal{false}, userChanged{false};
};

class Defaults final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IMMNotificationClient> {
public:
    std::array<DefaultRole, 3> role{};
    std::wstring local;
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole r, LPCWSTR id) override {
        if (flow == eRender && unsigned(r) < role.size()) {
            auto& item = role[r];
            const auto& expected = item.expectLocal.load() ? local : item.original;
            if (!id || expected != id) item.userChanged.store(true);
        }
        return S_OK;
    }
};

constexpr bool mayBorrow(bool vb, bool changed, bool same, ERole role, bool mic) {
    return vb && !changed && same && (role != eCommunications || mic);
}
constexpr bool mayRestore(bool owned, bool changed, bool same) {
    return owned && !changed && same;
}
static_assert(mayBorrow(true, false, true, eCommunications, true) &&
              !mayBorrow(true, false, true, eCommunications, false) &&
              !mayBorrow(false, false, true, eMultimedia, true) &&
              !mayBorrow(true, true, true, eConsole, true) &&
              !mayBorrow(true, false, false, eConsole, true));
static_assert(mayRestore(true, false, true) && !mayRestore(true, true, true) &&
              !mayRestore(false, false, true) && !mayRestore(true, false, false));

// Session lifetime, including in-place channel changes. Callback data is immutable
// except for atomic flags. The callback never does COM work or takes our mutex.
class OutputLease {
    std::mutex lock;
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<Defaults> defaults;
    ComPtr<OutputPolicy> policy;
    bool registered = false;

    std::wstring preferred(const std::array<ComPtr<IMMDevice>, 3>& current) {
        for (auto role : {eMultimedia, eConsole, eCommunications})
            if (physical(current[role].Get())) return deviceId(current[role].Get());
        ComPtr<IMMDeviceCollection> list;
        check(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &list));
        UINT count = 0;
        check(list->GetCount(&count));
        std::wstring only;
        for (UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> device;
            check(list->Item(i, &device));
            if (!physical(device.Get())) continue;
            if (!only.empty()) return {};
            only = deviceId(device.Get());
        }
        return only;
    }
    bool selected(ERole role, const std::wstring& id) const {
        auto current = roleOutput(enumerator.Get(), role);
        return current && deviceId(current.Get()) == id;
    }
    void restoreLocked() noexcept {
        if (!registered) return;
        // Windows may notify console and multimedia together. Announce the
        // intended role set before changing the first default.
        for (auto& item : defaults->role)
            if (item.owned) item.expectLocal.store(false);
        for (auto r : roles) {
            auto& item = defaults->role[r];
            if (!item.owned) continue;
            try {
                if (selected(r, item.original)) {
                    item.owned = false;
                    continue;
                }
                if (!mayRestore(item.owned, item.userChanged.load(), selected(r, defaults->local))) {
                    item.userChanged.store(true);
                    item.owned = false;
                    continue;
                }
                ComPtr<IMMDevice> original;
                DWORD state = 0;
                check(enumerator->GetDevice(item.original.c_str(), &original));
                check(original->GetState(&state));
                if (state == DEVICE_STATE_ACTIVE && playbackCable(cableType(original.Get())) &&
                    selected(r, defaults->local) && !item.userChanged.load() &&
                    SUCCEEDED(policy->SetDefaultEndpoint(item.original.c_str(), r)))
                    item.owned = false;
                if (item.owned) item.expectLocal.store(true);
            } catch (...) { item.expectLocal.store(true); }
        }
    }
public:
    OutputLease() {
        enumerator = devices();
        defaults = Make<Defaults>();
        require(bool(defaults));
        std::array<ComPtr<IMMDevice>, 3> current{};
        bool any = false;
        for (auto role : roles) {
            auto& item = defaults->role[role];
            current[role] = roleOutput(enumerator.Get(), role);
            if (!current[role]) continue;
            item.original = deviceId(current[role].Get());
            item.cable = playbackCable(cableType(current[role].Get()));
            any |= item.cable;
        }
        if (!any) return;
        defaults->local = preferred(current);
        if (defaults->local.empty()) return;
        check(CoCreateInstance(__uuidof(OutputPolicyClient), nullptr, CLSCTX_INPROC_SERVER,
                               IID_PPV_ARGS(&policy)));
        check(enumerator->RegisterEndpointNotificationCallback(defaults.Get()));
        registered = true;
    }
    ~OutputLease() {
        restoreLocked();
        if (registered) enumerator->UnregisterEndpointNotificationCallback(defaults.Get());
    }
    void borrow(bool mic) {
        std::lock_guard<std::mutex> guard(lock);
        if (!registered) return;
        ComPtr<IMMDevice> target;
        check(enumerator->GetDevice(defaults->local.c_str(), &target));
        if (!physical(target.Get())) return;
        std::array<bool, 3> take{};
        for (auto role : roles) {
            auto& item = defaults->role[role];
            if (item.owned || !item.cable) continue;
            take[role] = mayBorrow(item.cable, item.userChanged.load(), selected(role, item.original), role, mic);
        }
        for (auto r : roles)
            if (take[r]) defaults->role[r].expectLocal.store(true);
        for (auto r : roles) {
            if (!take[r]) continue;
            auto& item = defaults->role[r];
            try {
                if (selected(r, item.original) && !item.userChanged.load()) {
                    item.owned = policy->SetDefaultEndpoint(defaults->local.c_str(), r) == S_OK;
                } else if (r == eMultimedia && take[eConsole] && defaults->role[eConsole].owned &&
                           defaults->role[eConsole].original == item.original &&
                           !item.userChanged.load() && selected(r, defaults->local)) {
                    // A linked multimedia role moved with the console in this transaction.
                    item.owned = true;
                }
            } catch (HRESULT) {
                // A disappearing endpoint must not authorize a different default.
            }
            if (!item.owned) item.expectLocal.store(false);
        }
    }
};

// Only the playback thread owns this temporary route. The endpoint ID comes
// from this computer, never from a client, a saved name or a translated label.
class PhoneOutput {
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<OutputPolicy> policy;
    std::wstring target;
    std::array<std::wstring,2> original{};
    bool selected(ERole role, const std::wstring& id) const {
        auto d = roleOutput(enumerator.Get(), role);
        return d && deviceId(d.Get()) == id;
    }
    // A loopback stream can open even when the shared driver is pinned to
    // its other render endpoint. Probe the actual render direction, no Start().
    static bool playable(IMMDevice* d) {
        ComPtr<IAudioClient> client;
        if (!d || FAILED(d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client))) return false;
        WAVEFORMATEX* fmt = nullptr;
        if (FAILED(client->GetMixFormat(&fmt))) return false;
        HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,0,300000,0,fmt,nullptr);
        CoTaskMemFree(fmt);
        return SUCCEEDED(hr);
    }
public:
    PhoneOutput() = default;
    PhoneOutput(const PhoneOutput&) = delete;
    PhoneOutput& operator=(const PhoneOutput&) = delete;
    // A physical device selected in Windows is the new return destination.
    // Only restore roles that actually moved onto the phone's virtual cable.
    void observe(IMMDeviceEnumerator* e, IMMDevice* d, Cable kind) {
        if (playbackCable(kind)) {
            if (policy) target = deviceId(d);
            return;
        }
        if (!physical(d)) return;
        std::array<std::wstring,2> prior;
        for (auto r : {eConsole,eMultimedia}) {
            auto current = roleOutput(e,r);
            if (current && physical(current.Get())) prior[r] = deviceId(current.Get());
        }
        if (prior[eMultimedia] != deviceId(d)) return;
        if (!policy && FAILED(CoCreateInstance(__uuidof(OutputPolicyClient),nullptr,CLSCTX_INPROC_SERVER,
                                               IID_PPV_ARGS(&policy)))) return;
        enumerator = e;
        original = std::move(prior);
        target.clear();
    }
    bool select() {
        enumerator = devices();
        auto current = defaultOutput(enumerator.Get());
        const bool onCable = playbackCable(cableType(current.Get()));
        auto cable = findCable(enumerator.Get());
        if (!playable(cable.Get())) {
            if (onCable && playable(current.Get())) return true;
            cable = findCable(enumerator.Get(), nullptr, Cable::multi);
            if (!playable(cable.Get())) return false;
        }
        target = deviceId(cable.Get());
        if (target == deviceId(current.Get())) return true;
        std::array<std::wstring,2> prior;
        for (auto r : {eConsole, eMultimedia}) {
            auto d = roleOutput(enumerator.Get(), r);
            if (!d || (!physical(d.Get()) && !playbackCable(cableType(d.Get())))) return false;
            prior[r] = deviceId(d.Get());
        }
        if (prior[eMultimedia] != deviceId(current.Get())) return false;
        check(CoCreateInstance(__uuidof(OutputPolicyClient), nullptr, CLSCTX_INPROC_SERVER,
                               IID_PPV_ARGS(&policy)));
        for (auto r : {eConsole, eMultimedia}) {
            if (r == eMultimedia && selected(r, target) && prior[r] != target) {
                original[r] = prior[r]; // Windows changed both roles together.
                continue;
            }
            if (prior[r] == target && selected(r,target)) continue;
            if (!selected(r, prior[r])) return false;
            if (policy->SetDefaultEndpoint(target.c_str(), r) != S_OK) return false;
            original[r] = prior[r];
        }
        return selected(eMultimedia, target) && selected(eConsole, target);
    }
    ~PhoneOutput() {
        if (target.empty() || !policy) return;
        const bool restoreBoth = !original[eConsole].empty() && !original[eMultimedia].empty() &&
                                 original[eConsole]!=original[eMultimedia];
        bool movedTogether = false;
        for (auto r : {eConsole, eMultimedia}) {
            try {
                // Never replace a different output selected by the user.
                const auto& expected = r==eMultimedia && movedTogether ? original[eConsole] : target;
                if (original[r].empty() || !selected(r, expected)) continue;
                ComPtr<IMMDevice> d;
                check(enumerator->GetDevice(original[r].c_str(), &d));
                DWORD state=0;
                check(d->GetState(&state));
                if (state==DEVICE_STATE_ACTIVE && (physical(d.Get()) || playbackCable(cableType(d.Get()))) &&
                    selected(r, expected)) {
                    const bool paired = r==eConsole && restoreBoth && selected(eMultimedia,target);
                    if (SUCCEEDED(policy->SetDefaultEndpoint(original[r].c_str(), r)) && paired)
                        movedTogether = selected(eMultimedia, original[r]);
                }
            } catch (...) {} // Endpoint disconnected, retain the Windows fallback.
        }
    }
};

// Completion can arrive after timeout. The callback owns the event and activation
// blob and never refers to a stack frame or to the lifetime of NativeAudio.
class Activation final : public RuntimeClass<RuntimeClassFlags<ClassicCom>,
                                            IActivateAudioInterfaceCompletionHandler, FtmBase> {
public:
    Event done;
    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    PROPVARIANT blob{};
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) override {
        done.signal();
        return S_OK;
    }
};

ComPtr<IAudioClient> processCapture(const Event& cancel) {
    auto callback = Make<Activation>();
    require(callback && callback->done.h);
    callback->params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    callback->params.ProcessLoopbackParams = {
        GetCurrentProcessId(), PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE};
    callback->blob.vt = VT_BLOB;
    callback->blob.blob = {sizeof(callback->params), reinterpret_cast<BYTE*>(&callback->params)};
    ComPtr<IActivateAudioInterfaceAsyncOperation> async;
    check(ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
          __uuidof(IAudioClient), &callback->blob, callback.Get(), &async));
    HANDLE waits[]{cancel.h, callback->done.h};
    require(WaitForMultipleObjects(2, waits, FALSE, 2000) == WAIT_OBJECT_0 + 1);
    HRESULT result = E_FAIL;
    ComPtr<IUnknown> unknown;
    check(async->GetActivateResult(&result, &unknown));
    check(result);
    ComPtr<IAudioClient> client;
    check(unknown.As(&client));
    return client;
}

// Notification handlers only signal. All registration, recovery and volume
// operations run on the owning MTA, including unregister on error or shutdown.
class Changes final : public RuntimeClass<RuntimeClassFlags<ClassicCom>,
                                           IMMNotificationClient, IAudioEndpointVolumeCallback> {
public:
    Event changed;
    Event levelChanged{false};
    std::wstring id;
    GUID owner{};
    bool process = false, allDefaults = false, followLevel = false;
    std::atomic<bool> overridden{false};
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR dev, DWORD state) override {
        if (dev && id == dev && state != DEVICE_STATE_ACTIVE) changed.signal();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR dev) override {
        if (dev && id == dev) changed.signal();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR dev) override {
        if (flow == eRender && (allDefaults || (role == eMultimedia && (!dev || id != dev))))
            changed.signal();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR dev, const PROPERTYKEY key) override {
        if (!process && dev && id == dev && key.fmtid == PKEY_AudioEngine_DeviceFormat.fmtid &&
            (key.pid == 0 || key.pid == 3)) changed.signal();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA n) override {
        if (!n || n->guidEventContext == owner) return S_OK;
        if (followLevel) levelChanged.signal();
        else if (!n->bMuted) {
            overridden.store(true);
            changed.signal();
        }
        return S_OK;
    }
};

struct DeviceWatch {
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<Changes> watch;

    DeviceWatch(IMMDeviceEnumerator* e, IMMDevice* d, bool process, bool allDefaults = false)
        : enumerator(e), watch(Make<Changes>()) {
        require(watch && watch->changed.h && watch->levelChanged.h);
        watch->process = process;
        watch->allDefaults = allDefaults;
        watch->id = deviceId(d);
        check(CoCreateGuid(&watch->owner));
        check(e->RegisterEndpointNotificationCallback(watch.Get()));
    }
    ~DeviceWatch() { enumerator->UnregisterEndpointNotificationCallback(watch.Get()); }
};

// One integer for each atomic handoff. The logical phone mute is independent
// of the temporary Windows mute which keeps the headphones quiet.
struct VolumeRoute {
    static constexpr int muteBit = 128;
    static int encode(int percent, bool muted) {
        return std::clamp(percent, 0, 100) | (muted ? muteBit : 0);
    }
    static int percent(int value) { return value & (muteBit - 1); }
    static bool muted(int value) { return (value & muteBit) != 0; }
    static int rounded(float scalar) { return int(scalar * 100.f + .5f); }

    ComPtr<IAudioEndpointVolume> volume;
    GUID owner{};
    int current = -1;
    float original = 0;
    BOOL originalMute = FALSE;
    bool phoneOnly = false;

    void apply(int value) {
        if (value == current) return;
        const bool silence = phoneOnly || muted(value);
        if (silence) check(volume->SetMute(TRUE, &owner));
        if (percent(value) != percent(current))
            check(volume->SetMasterVolumeLevelScalar(percent(value) / 100.f, &owner));
        if (!silence) check(volume->SetMute(FALSE, &owner));
        current = value;
    }
    void begin(int initial, bool phone) {
        check(volume->GetMasterVolumeLevelScalar(&original));
        check(volume->GetMute(&originalMute));
        phoneOnly = phone;
        current = encode(rounded(original), originalMute != FALSE);
        if (phoneOnly && !originalMute) check(volume->SetMute(TRUE, &owner));
        apply(encode(std::min(percent(initial), percent(current)),
                     originalMute || (phoneOnly && muted(initial))));
    }
    bool external() {
        BOOL mute = FALSE;
        check(volume->GetMute(&mute));
        if (phoneOnly && !mute) check(volume->SetMute(TRUE, &owner));
        float scalar = 0;
        check(volume->GetMasterVolumeLevelScalar(&scalar));
        const int level = rounded(scalar);
        // A system slider may unmute as part of changing the level. An unmute
        // at unchanged volume instead represents the keyboard mute toggle.
        bool logical = mute != FALSE;
        if (phoneOnly) logical = mute ? muted(current) : level == percent(current) && !muted(current);
        const int next = encode(level, logical);
        return std::exchange(current, next) != next;
    }
    bool restore(IAudioEndpointVolume* target) const noexcept {
        if (FAILED(target->SetMasterVolumeLevelScalar(original, &owner))) return false;
        return SUCCEEDED(target->SetMute(originalMute, &owner));
    }
};

struct RouteGuard : DeviceWatch {
    VolumeRoute level;
    bool registered = false, ownsMute = false;
    bool& manual;
    std::atomic<bool>& linked;

    RouteGuard(IMMDeviceEnumerator* e, IMMDevice* d, bool process, bool& userOverride,
               std::atomic<bool>& active)
        : DeviceWatch(e, d, process), manual(userOverride), linked(active) {}

    void listen(IMMDevice* endpoint, bool follow) {
        watch->followLevel = follow;
        level.owner = watch->owner;
        check(endpoint->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, &level.volume));
        check(level.volume->RegisterControlChangeNotify(watch.Get()));
        registered = true;
    }
    void silence(IMMDevice* endpoint, const Event& cancel) {
        listen(endpoint, false);
        BOOL muted = FALSE;
        check(level.volume->GetMute(&muted));
        if (!muted && !cancel.set() && !watch->changed.set()) {
            const HRESULT hr = level.volume->SetMute(TRUE, &watch->owner);
            check(hr);
            ownsMute = hr == S_OK; // S_FALSE means the endpoint was already muted.
        }
    }
    bool restore(IAudioEndpointVolume* target) noexcept {
        if (level.phoneOnly) return level.restore(target);
        BOOL muted = FALSE;
        if (FAILED(target->GetMute(&muted))) return false;
        return !muted || watch->overridden.load() || SUCCEEDED(target->SetMute(FALSE, &watch->owner));
    }
    ~RouteGuard() {
        linked.store(false);
        if ((level.phoneOnly || (ownsMute && !watch->overridden.load())) && !restore(level.volume.Get())) {
            // A format change may invalidate the volume interface. Retry only on
            // the original endpoint. Never unmute the newly selected default.
            ComPtr<IMMDevice> device;
            ComPtr<IAudioEndpointVolume> replacement;
            if (SUCCEEDED(enumerator->GetDevice(watch->id.c_str(), &device)) &&
                SUCCEEDED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL,
                                           nullptr, &replacement))) restore(replacement.Get());
        }
        if (registered) level.volume->UnregisterControlChangeNotify(watch.Get());
        if (watch->overridden.load()) manual = true;
    }
};

struct Stream {
    Event event{false};
    ComPtr<IAudioClient> client;
    bool running = false;
    bool floating = false;
    void open(IMMDevice* device, bool capture, const Event* cancel = nullptr, bool preferFloat = false) {
        require(event.h != nullptr);
        if (cancel) client = processCapture(*cancel);
        else check(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client));
        if (capture && !cancel && preferFloat) {
            // Windows' 16-bit converter dithers digital silence. Read the engine
            // mix before that conversion and quantize exactly once for the wire.
            constexpr WAVEFORMATEX fp{WAVE_FORMAT_IEEE_FLOAT, 2, 48000, 384000, 8, 32, 0};
            HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                streamFlags | AUDCLNT_STREAMFLAGS_LOOPBACK, 0, 0, &fp, nullptr);
            if (SUCCEEDED(hr)) floating = true;
            else {
                client.Reset();
                check(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client));
            }
        }
        if (!floating) check(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
              streamFlags | (capture ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0),
              capture ? 0 : 300000, 0, &format, nullptr));
        check(client->SetEventHandle(event.h));
    }
    void start() { check(client->Start()); running = true; }
    void reset() {
        if (running) {
            check(client->Stop());
            running = false;
            check(client->Reset());
        }
    }
    ~Stream() { if (running) client->Stop(); }
};

// x64 SSE2, two stereo frames per load. Preserve even a single PCM16 unit.
void quantizeStereo(BYTE* dst, const BYTE* src, UINT32 count) {
    const auto unit = _mm_set1_ps(32768.f);
    const auto lo = _mm_set1_ps(-1.f), hi = _mm_set1_ps(1.f);
    auto convert = [&](const float* ptr) {
        auto v = _mm_loadu_ps(ptr);
        v = _mm_and_ps(_mm_cmpord_ps(v, v), v);
        return _mm_cvtps_epi32(_mm_mul_ps(_mm_min_ps(hi, _mm_max_ps(lo, v)), unit));
    };
    auto p = reinterpret_cast<const float*>(src);
    for (; count >= 4; count -= 4, p += 8, dst += 16) {
        auto s = _mm_packs_epi32(convert(p), convert(p + 4));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), s);
    }
    if (count) {
        float tail[8]{};
        std::memcpy(tail, p, count * 8);
        auto s = _mm_packs_epi32(convert(tail), convert(tail + 4));
        std::memcpy(dst, &s, count * 4);
    }
}

// Always return the borrowed packet to WASAPI before calling the transport.
struct Packet {
    std::vector<BYTE> data;
    bool discontinuity = false;
    bool read(IAudioCaptureClient* capture, bool floating = false) {
        BYTE* src = nullptr;
        UINT32 count = 0;
        DWORD flags = 0;
        const HRESULT hr = capture->GetBuffer(&src, &count, &flags, nullptr, nullptr);
        check(hr);
        if (hr == AUDCLNT_S_BUFFER_EMPTY || !count) return false;
        try {
            require(count <= 48000);
            data.resize(count * 4);
            discontinuity = (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0;
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) std::memset(data.data(), 0, data.size());
            else {
                require(src != nullptr);
                if (floating) quantizeStereo(data.data(), src, count);
                else std::memcpy(data.data(), src, data.size());
            }
        } catch (...) {
            capture->ReleaseBuffer(count);
            throw;
        }
        check(capture->ReleaseBuffer(count));
        return true;
    }
};

struct Framer {
    const NativeAudio::Send& send;
    bool quiet;
    const NativeAudio::EndBurst* finish = nullptr;
    unsigned silent = 15;
    size_t used = 0;
    std::array<BYTE, bytes> pending{};
    Clock::time_point due = Clock::now() + 30ms;

    bool emit(const BYTE* data) {
        static constexpr BYTE zero[bytes]{};
        if (quiet) {
            if (std::memcmp(data, zero, bytes)) silent = 0;
            else if (silent == 15) return true;
            else ++silent;
        }
        if (!send(data, bytes)) return false;
        return !quiet || silent != 15 || !finish || !*finish || (*finish)();
    }
    bool feed(const Packet& packet) {
        if (packet.discontinuity) used = 0;
        size_t left = packet.data.size();
        const BYTE* src = packet.data.data();
        while (left) {
            if (!used && left >= bytes) {
                if (!emit(src)) return false;
                src += bytes;
                left -= bytes;
            } else {
                const size_t n = std::min(bytes - used, left);
                std::memcpy(pending.data() + used, src, n);
                src += n;
                left -= n;
                used += n;
                if (used == bytes) {
                    used = 0;
                    if (!emit(pending.data())) return false;
                }
            }
        }
        due = Clock::now() + 30ms;
        return true;
    }
    DWORD waitTime() const {
        if (quiet && silent == 15 && !used) return INFINITE;
        return DWORD(std::max<long long>(1, ceil<milliseconds>(due - Clock::now()).count()));
    }
    bool pad() {
        const auto now = Clock::now();
        due = std::max(due, now - 20ms);
        while (now >= due) {
            std::memset(pending.data() + used, 0, bytes - used);
            used = 0;
            if (!emit(pending.data())) return false;
            due += 10ms;
        }
        return true;
    }
};
} // namespace

struct NativeAudio::Impl {
    std::mutex lifecycle, state, input;
    std::unique_ptr<OutputLease> outputLease;
    std::thread captureThread, renderThread;
    Event configure, endMic, micReady, micWake{false}, volumeWake{false};
    bool stopped = true, speaker = false, microphone = false, native = false, ready = false;
    bool chooseOutput = false;
    std::string requested = "phone", actual = "pc";
    std::wstring playbackError, micError;
    bool manualOutput = false;
    Send send;
    VolumeChanged volumeChanged;
    EndBurst endBurst;
    OutputChanged outputChanged;
    std::wstring deviceName;
    std::atomic<int> requestedLevel{-1};
    std::atomic<bool> linked{false};
    std::atomic<bool> meter{false};
    std::array<int16_t, frames * 16> samples{};
    size_t head = 0, queued = 0;
    bool muted = false, resetMic = false, acceptsMic = false;

    void status(const std::string& route, const wchar_t* message = L"", bool overridden = false) {
        std::lock_guard<std::mutex> lock(state);
        actual = route;
        manualOutput = overridden;
        playbackError = message;
    }

    // False means the transport rejected a packet. Do not reopen and mute the
    // endpoint again until the host explicitly changes the route or readiness.
    bool capture(const std::string& key, bool& manual, bool& endpointOnly, PhoneOutput* session,
                 bool pauseCable) {
        auto e = devices();
        auto device = defaultOutput(e.Get());
        const auto cable = cableType(device.Get());
        const bool system = key == "system";
        // Both phone modes use one Windows mix, before endpoint volume. Exclude
        // our own process tree (including virtual mic rendering) in either mode.
        // Following Windows is intentionally restricted to the selected VB pin.
        const bool process = !system && !endpointOnly;
        const bool canLink = volumeChanged && ((process && (key == "phone" || key == "both")) ||
                                               (system && playbackCable(cable) && !microphone));
        const int initial = requestedLevel.load();
        const bool follow = canLink && initial >= 0;
        if (follow) manual = false;
        const bool phone = key == "phone" && !manual;
        Stream stream;
        RouteGuard guard(e.Get(), device.Get(), process, manual, linked);
        auto& changed = guard.watch->changed;
        if (deviceId(defaultOutput(e.Get()).Get()) != guard.watch->id) return true;
        if (system && session) {
            try { session->observe(e.Get(),device.Get(),cable); } catch (HRESULT) {}
        }
        const auto label = displayName(device.Get());
        {
            std::lock_guard<std::mutex> lock(state);
            deviceName = label;
        }
        HANDLE waits[]{configure.h, changed.h, volumeWake.h, guard.watch->levelChanged.h, stream.event.h};
        // In process-loopback mode the virtual microphone is excluded and
        // render() suppresses it while this cable belongs to Windows playback.
        if ((microphone && (system || (!process && cable != Cable::none))) ||
            (system && (!playbackCable(cable) || pauseCable))) {
            if (microphone && system)
                status("pc", L"VB-CABLE 正用于麦克风，不能同时作为手机播放设备。");
            else if (microphone)
                status("pc", L"VB-CABLE 正用于麦克风。请将 Windows 声音输出切回显示器或耳机。");
            else if (pauseCable && playbackCable(cable))
                status("pc", L"未找到可用的电脑输出。手机已暂停，请在 Windows 选择耳机。");
            else status("pc");
            if (outputChanged) outputChanged();
            require(WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_FAILED);
            return true;
        }
        ComPtr<IAudioCaptureClient> client;
        try {
            stream.open(device.Get(), true, process ? &configure : nullptr, native && system);
            check(stream.client->GetService(IID_PPV_ARGS(&client)));
            if (!follow) {
                stream.start();
                UINT32 available = 0;
                check(client->GetNextPacketSize(&available));
            }
        } catch (HRESULT hr) {
            if (configure.set() || changed.set()) return true;
            if (!process || hr == AUDCLNT_E_DEVICE_INVALIDATED ||
                hr == AUDCLNT_E_SERVICE_NOT_RUNNING) throw;
            // Older Windows builds may only support endpoint loopback. Muting
            // that endpoint can also silence the recording, so leave it alone.
            endpointOnly = true;
            return true;
        }
        if (configure.set() || changed.set()) return true;
        bool silenceFailed = false;
        auto& level = guard.level;
        const auto publish = [&](int previous, bool opening) {
            // Do not overwrite a phone/host command which arrived during COM I/O.
            if (requestedLevel.compare_exchange_strong(previous, level.current))
                volumeChanged(VolumeRoute::percent(level.current), VolumeRoute::muted(level.current), opening);
        };
        if (follow) {
            guard.listen(device.Get(), true);
            if (configure.set() || changed.set()) return true;
            level.begin(initial, phone);
            if (configure.set() || changed.set()) return true;
            // Do not build a capture backlog during endpoint registration or muting.
            stream.start();
            UINT32 available = 0;
            check(client->GetNextPacketSize(&available));
            linked.store(true);
        } else if (phone && process) {
            try { guard.silence(device.Get(), configure); }
            catch (HRESULT) { silenceFailed = true; }
        }
        if (configure.set() || changed.set()) return true;
        if (manual && key == "phone") status("both", L"检测到手动取消静音，已保留电脑播放。", true);
        else if (key == "both" && cable != Cable::none)
            status("phone", L"手机可播放。Windows 仍在使用 VB-CABLE，请选择要同时播放的耳机或扬声器。");
        else if (phone && !process) status("both", L"当前系统无法单独转发手机声音，已改用电脑和手机同时播放。");
        else if (silenceFailed) status("both", L"无法临时静音，电脑和手机将同时播放。");
        else if (system) status("system");
        else status(key);
        if (follow) publish(initial, true);
        if (outputChanged) outputChanged();

        Packet packet;
        const Send forward = [&](const uint8_t* data, size_t n) {
            if (configure.set() || changed.set()) return true;
            try { return send(data, n); } catch (...) { return false; }
        };
        Framer output{forward, native, &endBurst};
        struct EndOnSwitch {
            EndBurst& finish;
            ~EndOnSwitch() { if (finish) try { finish(); } catch (...) {} }
        } endOnSwitch{endBurst};
        while (true) {
            const DWORD signalled = WaitForMultipleObjects(5, waits, FALSE, output.waitTime());
            if (signalled == WAIT_OBJECT_0 || signalled == WAIT_OBJECT_0 + 1) return true;
            if (signalled == WAIT_OBJECT_0 + 2) {
                if (follow) level.apply(requestedLevel.load());
                else if (canLink) return true; // First phone report arrived after capture started.
                continue;
            }
            if (signalled == WAIT_OBJECT_0 + 3) {
                const int previous = level.current;
                if (follow && level.external()) publish(previous, false);
                continue;
            }
            require(signalled == WAIT_OBJECT_0 + 4 || signalled == WAIT_TIMEOUT);
            while (packet.read(client.Get(), stream.floating)) {
                if (!output.feed(packet)) return false;
                if (configure.set() || changed.set()) return true;
            }
            if (signalled == WAIT_TIMEOUT && !output.pad()) return false;
        }
    }

    void playback() {
        Apartment apartment;
        if (FAILED(apartment.hr)) {
            status("pc", L"Windows 音频服务初始化失败。");
            return;
        }
        DWORD retry = 200;
        bool manual = false, endpointOnly = false;
        std::unique_ptr<PhoneOutput> phoneOutput;
        std::unique_ptr<OutputLease> computerOutput;
        bool followSelection = false;
        while (true) {
            std::string key;
            bool switchOutput = false, choose = false, followPC = false;
            {
                std::lock_guard<std::mutex> lock(state);
                if (stopped) return;
                if (configure.set()) {
                    switchOutput = ready;
                    choose = std::exchange(chooseOutput,false);
                    configure.reset();
                    retry = 200;
                    manual = false;
                }
                key = ready ? requested : "pc";
                followPC = ready && key == "pc" && native && !microphone && requestedLevel.load() >= 0;
            }
            // Pin the default once per explicit request. Once Windows selects
            // another device, wait for the next device event without recording it.
            if (key != "phone" && key != "system" && (!followPC || switchOutput)) {
                bool pausedByUser = false;
                if (followSelection && !choose && !switchOutput) {
                    try {
                        auto d = defaultOutput(devices().Get());
                        pausedByUser = !playbackCable(cableType(d.Get()));
                    } catch (...) { pausedByUser = true; }
                }
                phoneOutput.reset();
                followSelection = pausedByUser;
            }
            if (switchOutput && (key == "phone" || key == "system")) computerOutput.reset();
            if (switchOutput && key == "phone" && !microphone && native && requestedLevel.load() >= 0 &&
                (choose || !followSelection)) {
                try {
                    phoneOutput.reset();
                    auto candidate = std::make_unique<PhoneOutput>();
                    if (candidate->select()) {
                        phoneOutput = std::move(candidate);
                        followSelection = true;
                    } else followSelection = false;
                } catch (...) { followSelection = false; }
            }
            if (key == "phone" && followSelection) key = "system";
            // Never force a new selection in response to a device notification.
            // The PC-only mode also needs a real endpoint, even without capture.
            if (switchOutput && !microphone && (key == "both" || key == "pc")) {
                try {
                    if (!computerOutput) computerOutput=std::make_unique<OutputLease>();
                    computerOutput->borrow(false);
                } catch (...) {
                    // Verify the actual endpoint below and report an actionable fallback.
                }
            }
            if (followPC) key = "system";
            if (key == "pc") {
                bool cable = false;
                if (switchOutput) {
                    try { cable = cableType(defaultOutput(devices().Get()).Get()) != Cable::none; }
                    catch (...) { cable = true; }
                }
                status("pc", cable ? L"无法安全选择电脑输出，请在 Windows 选择耳机或扬声器。" : L"");
                WaitForSingleObject(configure.h, INFINITE);
                continue;
            }
            const auto began = Clock::now();
            try {
                if (key == "system" && !phoneOutput) phoneOutput = std::make_unique<PhoneOutput>();
                if (!capture(key, manual, endpointOnly, phoneOutput.get(), followPC && switchOutput)) {
                    phoneOutput.reset();
                    status("pc", L"手机音频发送中断，已恢复电脑声音。");
                    WaitForSingleObject(configure.h, INFINITE);
                    continue;
                }
                status("pc");
                retry = 200;
                WaitForSingleObject(configure.h, 100); // Coalesce format/device notifications.
            } catch (...) {
                if (configure.set()) continue;
                if (phoneOutput && key == "system" && followSelection) {
                    phoneOutput.reset();
                    followSelection = false;
                    status("pc", L"手机独立输出不可用，正在恢复电脑输出。");
                    continue;
                }
                if (key == "system")
                    status("pc", L"无法读取 VB-CABLE，正在重试。请将其格式设为双声道 48 kHz，或选择 VB-Audio 扬声器。");
                else status("pc", L"播放设备不可用，正在自动恢复。");
                if (Clock::now() - began >= 5s) retry = 200;
                WaitForSingleObject(configure.h, retry);
                retry = std::min<DWORD>(4000, retry * 2);
            }
        }
    }

    // The mic has a single permitted sink. Never substitute the Windows default.
    void render() {
        Apartment apartment;
        check(apartment.hr);
        auto e = devices();
        auto cable = findCable(e.Get());
        if (!cable) {
            std::lock_guard<std::mutex> lock(state);
            micError = L"未找到标准 VB-CABLE 扬声器，麦克风仅显示电平。16 声道端口不能用于麦克风。";
            return;
        }
        // VB-CABLE's 16-channel pin can hold the standard render pin busy.
        // Verify a standard sink exists, then release the default playback route
        // before opening that sink. Never substitute a physical mic destination.
        if (endMic.set()) return;
        if (outputLease) {
            try { outputLease->borrow(true); } catch (...) {}
        }
        Stream stream;
        for (unsigned attempt = 0;; ++attempt) {
            try {
                stream.open(cable.Get(), false);
                break;
            } catch (HRESULT hr) {
                if (hr != AUDCLNT_E_DEVICE_IN_USE || attempt >= 3) throw;
                stream.client.Reset();
                if (WaitForSingleObject(endMic.h, 70u << attempt) != WAIT_TIMEOUT) return;
            }
        }
        ComPtr<IAudioRenderClient> client;
        check(stream.client->GetService(IID_PPV_ARGS(&client)));
        UINT32 capacity = 0;
        check(stream.client->GetBufferSize(&capacity));
        require(capacity != 0);
        if (endMic.set()) return;
        DeviceWatch watch(e.Get(), cable.Get(), false, true);
        auto& changed = watch.watch->changed;
        bool conflict = cableInUse(e.Get());
        {
            std::lock_guard<std::mutex> lock(state);
            if (endMic.set()) return;
            std::lock_guard<std::mutex> sink(input);
            acceptsMic = !conflict;
            if (conflict) micError = L"无法安全切换默认输出。麦克风已暂停，请将 Windows 播放和通信输出切回耳机或扬声器。";
            meter.store(false);
            micReady.signal();
        }
        HANDLE waits[]{endMic.h, changed.h, micWake.h, stream.event.h};
        while (true) {
            const DWORD count = conflict ? 2 : stream.running ? 4 : 3;
            const DWORD signalled = WaitForMultipleObjects(count, waits, FALSE, INFINITE);
            if (signalled == WAIT_OBJECT_0) return;
            require(signalled != WAIT_FAILED);
            if (signalled == WAIT_OBJECT_0 + 1) {
                // A user may switch Windows to a cable mid-call, even when PC
                // playback is off. Stop mixing into it and discard queued speech.
                stream.reset();
                changed.reset();
                DWORD deviceState = 0;
                check(cable->GetState(&deviceState));
                require(deviceState == DEVICE_STATE_ACTIVE && cableType(cable.Get()) == Cable::standard);
                conflict = cableInUse(e.Get());
                std::lock_guard<std::mutex> lock(state);
                std::lock_guard<std::mutex> sink(input);
                acceptsMic = !conflict && !endMic.set();
                head = queued = 0;
                samples.fill(0);
                micError = conflict ? L"VB-CABLE 正用于播放或通信。麦克风已暂停，切回实体输出后自动恢复。" : L"";
                continue;
            }
            bool reset, enough;
            {
                std::lock_guard<std::mutex> lock(input);
                reset = std::exchange(resetMic, false) || muted;
                enough = !muted && queued >= 4 * frames;
            }
            if (reset) stream.reset();
            if (!stream.running && !enough) continue;
            UINT32 padding = 0;
            check(stream.client->GetCurrentPadding(&padding));
            if (padding >= capacity) continue;
            UINT32 n;
            {
                std::lock_guard<std::mutex> lock(input);
                n = std::min<UINT32>(capacity - padding, UINT32(queued));
            }
            if (!n) {
                // Let queued audio drain before pausing for a new pre-roll.
                if (!padding) stream.reset();
                continue;
            }
            BYTE* dst = nullptr;
            check(client->GetBuffer(n, &dst));
            bool silence;
            {
                std::lock_guard<std::mutex> lock(input);
                silence = muted || queued < n || resetMic || changed.set() || endMic.set();
                if (!silence) {
                    auto* out = reinterpret_cast<int16_t*>(dst);
                    for (UINT32 i = 0; i < n; ++i) {
                        const int16_t value = samples[head];
                        head = (head + 1) % samples.size();
                        *out++ = value;
                        *out++ = value;
                    }
                    queued -= n;
                }
            }
            check(client->ReleaseBuffer(n, silence ? AUDCLNT_BUFFERFLAGS_SILENT : 0));
            if (!stream.running && !silence) stream.start();
        }
    }

    void shutdown(bool keepOutput = false) {
        {
            std::lock_guard<std::mutex> lock(state);
            stopped = true;
            configure.signal();
            endMic.signal();
        }
        if (captureThread.joinable()) captureThread.join();
        if (renderThread.joinable()) renderThread.join();
        // All owned mute guards and all mic buffers are gone before any role
        // is put back on the virtual cable.
        if (!keepOutput && outputLease) {
            Apartment apartment;
            outputLease.reset();
        }
        send = {};
        volumeChanged = {};
        endBurst = {};
        outputChanged = {};
        {
            std::lock_guard<std::mutex> lock(input);
            queued = head = 0;
            acceptsMic = muted = resetMic = false;
            samples.fill(0);
        }
        std::lock_guard<std::mutex> lock(state);
        meter.store(false);
        actual = "pc";
        deviceName.clear();
        manualOutput = false;
        micError.clear();
        playbackError.clear();
    }
};

NativeAudio::NativeAudio() : p(std::make_unique<Impl>()) {
    require(p->configure.h && p->endMic.h && p->micReady.h && p->micWake.h && p->volumeWake.h);
}

NativeAudio::~NativeAudio() { stop(); }

void NativeAudio::start(bool speaker, bool mic, bool native, Send send,
                        VolumeChanged changed, int initialPercent, bool initialMuted,
                        EndBurst endBurst, OutputChanged outputChanged) {
    std::lock_guard<std::mutex> lifecycle(p->lifecycle);
    p->shutdown(p->stopped && mic);
    if (!p->outputLease && mic) {
        try {
            Apartment apartment;
            check(apartment.hr);
            p->outputLease = std::make_unique<OutputLease>();
        } catch (...) {
            // Unsupported policy interfaces must never prevent ordinary playback.
        }
    }
    {
        std::lock_guard<std::mutex> lock(p->state);
        p->configure.reset();
        p->micReady.reset();
        p->micWake.reset();
        p->volumeWake.reset();
        p->endMic.reset();
        p->speaker = speaker && bool(send);
        p->microphone = mic;
        p->native = native;
        p->send = std::move(send);
        p->volumeChanged = std::move(changed);
        p->endBurst = std::move(endBurst);
        p->outputChanged = std::move(outputChanged);
        p->requestedLevel.store(initialPercent < 0 ? -1 : VolumeRoute::encode(initialPercent, initialMuted));
        p->requested = "phone";
        p->ready = false;
        p->chooseOutput = false;
        p->meter.store(mic);
        p->stopped = false;
    }
    try {
        if (mic) {
            p->renderThread = std::thread([impl = p.get()] {
                try { impl->render(); }
                catch (...) {
                    std::lock_guard<std::mutex> lock(impl->state);
                    std::lock_guard<std::mutex> sink(impl->input);
                    impl->acceptsMic = false;
                    impl->meter.store(true);
                    impl->micError = L"VB-CABLE 无法接收麦克风，请检查播放设备后重连。";
                }
                impl->micReady.signal();
            });
            if (WaitForSingleObject(p->micReady.h, 2000) != WAIT_OBJECT_0) {
                std::lock_guard<std::mutex> lock(p->state);
                p->endMic.signal();
                std::lock_guard<std::mutex> sink(p->input);
                p->acceptsMic = false;
                p->meter.store(true);
                p->micError = L"麦克风输出初始化超时。";
            }
        }
        if (p->speaker) p->captureThread = std::thread(&Impl::playback, p.get());
    } catch (...) {
        p->shutdown();
        throw;
    }
}

void NativeAudio::route(std::string key, bool ready, bool explicitChoice) {
    if (key != "phone" && key != "both" && key != "pc" && key != "system") key = "pc";
    std::lock_guard<std::mutex> lock(p->state);
    if (p->stopped || !p->speaker || (!explicitChoice && p->requested == key && p->ready == ready)) return;
    p->chooseOutput = p->chooseOutput || explicitChoice || p->requested != key;
    p->requested = std::move(key);
    p->ready = ready;
    p->configure.signal();
}

void NativeAudio::volume(int percent, bool muted) {
    if (percent < 0) return;
    const int value = VolumeRoute::encode(percent, muted);
    if (p->requestedLevel.exchange(value) != value) p->volumeWake.signal();
}

bool NativeAudio::volumeLinked() const { return p->linked.load(); }

void NativeAudio::receive(const uint8_t* data, size_t size) {
    if (!data || size != 2 * frames || p->meter.load()) return;
    std::lock_guard<std::mutex> lock(p->input);
    if (!p->acceptsMic || p->muted || p->endMic.set()) return;
    auto& ring = p->samples;
    if (p->queued + frames > ring.size()) {
        p->head = (p->head + p->queued - 6 * frames) % ring.size();
        p->queued = 6 * frames;
    }
    const size_t pos = (p->head + p->queued) % ring.size();
    const size_t n = std::min<size_t>(frames, ring.size() - pos);
    std::memcpy(ring.data() + pos, data, 2 * n);
    if (n < frames) std::memcpy(ring.data(), data + 2 * n, 2 * (frames - n));
    const bool wake = p->queued < 4 * frames;
    p->queued += frames;
    if (wake && p->queued >= 4 * frames) p->micWake.signal();
}

void NativeAudio::mute(bool muted) {
    std::lock_guard<std::mutex> lock(p->input);
    if (p->muted == muted) return;
    p->muted = muted;
    p->queued = p->head = 0;
    p->resetMic = true;
    p->micWake.signal();
}

void NativeAudio::stop(bool keepOutputLease) {
    std::lock_guard<std::mutex> lifecycle(p->lifecycle);
    p->shutdown(keepOutputLease);
}

bool NativeAudio::manualOverride() const {
    std::lock_guard<std::mutex> lock(p->state);
    return p->manualOutput;
}
bool NativeAudio::meterOnly() const { return p->meter.load(); }

std::wstring NativeAudio::error() const {
    std::lock_guard<std::mutex> lock(p->state);
    if (p->micError.empty()) return p->playbackError;
    if (p->playbackError.empty()) return p->micError;
    return p->playbackError + L" " + p->micError;
}

std::string NativeAudio::current() const {
    std::lock_guard<std::mutex> lock(p->state);
    return p->actual;
}

std::wstring NativeAudio::outputName() const {
    std::lock_guard<std::mutex> lock(p->state);
    return p->deviceName;
}

bool NativeAudio::cable(bool& micAvailable, std::wstring* label) {
    micAvailable = false;
    if (label) label->clear();
    try {
        Apartment apartment;
        if (apartment.hr != RPC_E_CHANGED_MODE) check(apartment.hr);
        bool playback = false;
        auto cable = findCable(devices().Get(), &playback);
        micAvailable = bool(cable);
        if (label && cable) {
            ComPtr<IPropertyStore> properties;
            PROPVARIANT v{};
            if (SUCCEEDED(cable->OpenPropertyStore(STGM_READ,&properties)) &&
                SUCCEEDED(properties->GetValue(PKEY_Device_DeviceDesc,&v)) && v.vt==VT_LPWSTR && v.pwszVal) {
                size_t length = wcsnlen_s(v.pwszVal,41);
                if (length && length<=40 && !wcspbrk(v.pwszVal,L"\n\r\t<>"))
                    label->assign(v.pwszVal,length);
            }
            PropVariantClear(&v);
        }
        return playback;
    } catch (...) {
        return false;
    }
}
