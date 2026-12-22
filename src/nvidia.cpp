#include "nvidia.h"
#include <memory>

namespace vf::nv {

namespace {
using NvStatus = int;
constexpr NvStatus kOk = 0, kSettingNotFound = -160;
using Handle = void*;

#pragma pack(push, 8)
struct DrsSetting {
    uint32_t version;
    wchar_t name[2048];
    uint32_t id, type, location, isCurrentPredefined, isPredefinedValid;
    union { uint32_t u32; uint8_t raw[4100]; } predefined;
    union { uint32_t u32; uint8_t raw[4100]; } current;
};
struct ThermalSensors {
    uint32_t version, mask;
    int32_t reserved[8];
    int32_t temps[32];
};
#pragma pack(pop)
static_assert(sizeof(DrsSetting) == 0x3020);
static_assert(sizeof(ThermalSensors) == 168);
constexpr uint32_t kDrsVersion = sizeof(DrsSetting) | (1 << 16);
constexpr uint32_t kThermalVersion = sizeof(ThermalSensors) | (2 << 16);

struct Nvapi {
    bool ok = false;
    NvStatus(__cdecl* enumGpus)(Handle*, uint32_t*) = nullptr;
    NvStatus(__cdecl* thermal)(Handle, ThermalSensors*) = nullptr;
    NvStatus(__cdecl* createSession)(Handle*) = nullptr;
    NvStatus(__cdecl* destroySession)(Handle) = nullptr;
    NvStatus(__cdecl* load)(Handle) = nullptr;
    NvStatus(__cdecl* save)(Handle) = nullptr;
    NvStatus(__cdecl* baseProfile)(Handle, Handle*) = nullptr;
    NvStatus(__cdecl* get)(Handle, Handle, uint32_t, DrsSetting*) = nullptr;
    NvStatus(__cdecl* set)(Handle, Handle, DrsSetting*) = nullptr;
    NvStatus(__cdecl* del)(Handle, Handle, uint32_t) = nullptr;
    NvStatus(__cdecl* restore)(Handle, Handle, uint32_t) = nullptr;
    Handle gpu = nullptr;
    uint32_t mask = 0;

    Nvapi() {
        HMODULE m = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return;
        auto query = (void* (__cdecl*)(uint32_t))GetProcAddress(m, "nvapi_QueryInterface");
        if (!query) return;
        auto bind = [&](auto& f, uint32_t id) { f = (std::remove_reference_t<decltype(f)>)query(id); };
        NvStatus(__cdecl * init)() = nullptr;
        bind(init, 0x0150e828);
        bind(enumGpus, 0xe5ac921f);
        bind(thermal, 0x65fe3aad);
        bind(createSession, 0x0694d52e);
        bind(destroySession, 0xdad9cff8);
        bind(load, 0x375dbd6b);
        bind(save, 0xfcbc7e14);
        bind(baseProfile, 0xda8466a0);
        bind(get, 0x73bf8338);
        bind(set, 0x577dd202);
        bind(del, 0xe4a26362);
        bind(restore, 0x53f0381e);
        if (!init || init() != kOk) return;
        ok = true;
        Handle gpus[64]{};
        uint32_t n = 0;
        if (enumGpus && enumGpus(gpus, &n) == kOk && n) gpu = gpus[0];
        // A máscara válida varia por modelo: descobre o maior sensor aceito.
        if (gpu && thermal)
            for (int i = 0; i < 32; i++) {
                ThermalSensors t{kThermalVersion, 1u << i};
                if (thermal(gpu, &t) != kOk) break;
                mask |= 1u << i;
            }
    }
    bool drs() const {
        return ok && createSession && destroySession && load && save && baseProfile && get && set && del && restore;
    }
};
Nvapi& api() { static Nvapi a; return a; }

struct ClockOffset {
    unsigned version;
    int type, pstate, mhz, min, max;
};
constexpr unsigned kOffsetVersion = sizeof(ClockOffset) | (1u << 24);

struct Nvml {
    void* dev = nullptr;
    char name[96]{};
    int(__cdecl* temp)(void*, int, unsigned*) = nullptr;
    int(__cdecl* util)(void*, unsigned*) = nullptr;
    int(__cdecl* mem)(void*, unsigned long long*) = nullptr;
    int(__cdecl* bar1)(void*, unsigned long long*) = nullptr;
    int(__cdecl* clock)(void*, int, unsigned*) = nullptr;
    int(__cdecl* power)(void*, unsigned*) = nullptr;
    int(__cdecl* fan)(void*, unsigned*) = nullptr;
    int(__cdecl* reasons)(void*, unsigned long long*) = nullptr;
    int(__cdecl* width)(void*, unsigned*) = nullptr;
    int(__cdecl* maxWidth)(void*, unsigned*) = nullptr;
    int(__cdecl* gen)(void*, unsigned*) = nullptr;
    int(__cdecl* maxGen)(void*, unsigned*) = nullptr;
    int(__cdecl* getOffset)(void*, ClockOffset*) = nullptr;
    int(__cdecl* setOffset)(void*, ClockOffset*) = nullptr;
    const char*(__cdecl* errorText)(int) = nullptr;

    Nvml() {
        HMODULE m = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return;
        auto bind = [&](auto& f, const char* n) { f = (std::remove_reference_t<decltype(f)>)GetProcAddress(m, n); };
        int(__cdecl * init)() = nullptr;
        int(__cdecl * byIndex)(unsigned, void**) = nullptr;
        int(__cdecl * getName)(void*, char*, unsigned) = nullptr;
        bind(init, "nvmlInit_v2");
        bind(byIndex, "nvmlDeviceGetHandleByIndex_v2");
        bind(getName, "nvmlDeviceGetName");
        bind(temp, "nvmlDeviceGetTemperature");
        bind(util, "nvmlDeviceGetUtilizationRates");
        bind(mem, "nvmlDeviceGetMemoryInfo");
        bind(bar1, "nvmlDeviceGetBAR1MemoryInfo");
        bind(clock, "nvmlDeviceGetClockInfo");
        bind(power, "nvmlDeviceGetPowerUsage");
        bind(fan, "nvmlDeviceGetFanSpeed");
        bind(reasons, "nvmlDeviceGetCurrentClocksThrottleReasons");
        bind(width, "nvmlDeviceGetCurrPcieLinkWidth");
        bind(maxWidth, "nvmlDeviceGetMaxPcieLinkWidth");
        bind(gen, "nvmlDeviceGetCurrPcieLinkGeneration");
        bind(maxGen, "nvmlDeviceGetMaxPcieLinkGeneration");
        bind(getOffset, "nvmlDeviceGetClockOffsets");
        bind(setOffset, "nvmlDeviceSetClockOffsets");
        bind(errorText, "nvmlErrorString");
        if (!init || !byIndex || init() != 0 || byIndex(0, &dev) != 0) { dev = nullptr; return; }
        if (getName) getName(dev, name, sizeof name);
    }
};
Nvml& nvml() { static Nvml n; return n; }

struct Session {
    Handle s = nullptr, profile = nullptr;
    Session() {
        auto& a = api();
        if (!a.drs() || a.createSession(&s) != kOk) { s = nullptr; return; }
        if (a.load(s) != kOk || a.baseProfile(s, &profile) != kOk) profile = nullptr;
    }
    ~Session() { if (s) api().destroySession(s); }
    explicit operator bool() const { return profile != nullptr; }
    bool read(uint32_t id, Setting& out) {
        auto d = std::make_unique<DrsSetting>();
        d->version = kDrsVersion;
        NvStatus r = api().get(s, profile, id, d.get());
        if (r == kSettingNotFound) { out = {}; return true; }
        if (r != kOk || d->type != 0) return false;
        // location != 0: valor herdado de outro perfil, portanto ausente neste.
        out.origin = d->location != 0 ? Origin::Absent : d->isCurrentPredefined ? Origin::Default : Origin::User;
        out.value = d->current.u32;
        return true;
    }
    bool write(uint32_t id, uint32_t value) {
        auto d = std::make_unique<DrsSetting>();
        d->version = kDrsVersion;
        d->id = id;
        d->current.u32 = value;
        return api().set(s, profile, d.get()) == kOk;
    }
    bool undo(uint32_t id, const Setting& p) {
        if (p.origin == Origin::User) return write(id, p.value);
        NvStatus r = p.origin == Origin::Default ? api().restore(s, profile, id) : api().del(s, profile, id);
        return r == kOk || r == kSettingNotFound;
    }
};
}  // namespace

bool available() { return nvml().dev != nullptr; }

Status readStatus() {
    Status st;
    auto& n = nvml();
    if (!n.dev) return st;
    unsigned v = 0, u[2]{};
    unsigned long long m[3]{};
    if (n.temp && !n.temp(n.dev, 0, &v)) { st.temp = (int)v; st.ok = true; }
    if (n.util && !n.util(n.dev, u)) st.load = (int)u[0];
    if (n.mem && !n.mem(n.dev, m)) { st.vramTotal = m[0]; st.vramUsed = m[2]; }
    if (n.clock && !n.clock(n.dev, 0, &v)) st.clockMhz = (int)v;
    if (n.power && !n.power(n.dev, &v)) st.powerW = (int)(v / 1000);
    if (n.fan && !n.fan(n.dev, &v)) st.fan = (int)v;
    if (unsigned long long r = 0; n.reasons && !n.reasons(n.dev, &r)) st.limit = r & 0x60 ? 2 : r & 0x84 ? 1 : 0;
    auto& a = api();
    if (a.gpu && a.mask) {
        ThermalSensors t{kThermalVersion, a.mask};
        if (a.thermal(a.gpu, &t) == kOk) {
            auto pick = [&](int i) {
                int c = t.temps[i] / 256;
                return (a.mask >> i & 1) && c > 0 && c < 150 ? c : -1;
            };
            // Índices conforme a geração (referência: LibreHardwareMonitor).
            std::string name = n.name;
            if (name.find("RTX 50") != std::string::npos) st.vram = pick(2);
            else {
                st.hotspot = pick(1);
                st.vram = pick(name.find("RTX 40") != std::string::npos ? 7 : 9);
            }
        }
    }
    return st;
}

bool readLink(Link& o) {
    auto& n = nvml();
    if (!n.dev) return false;
    unsigned long long b[3]{}, m[3]{};
    if (n.bar1 && !n.bar1(n.dev, b)) o.bar1 = b[0];
    if (n.mem && !n.mem(n.dev, m)) o.vram = m[0];
    if (n.width) n.width(n.dev, &o.width);
    if (n.maxWidth) n.maxWidth(n.dev, &o.maxWidth);
    if (n.gen) n.gen(n.dev, &o.gen);
    if (n.maxGen) n.maxGen(n.dev, &o.maxGen);
    return true;
}

bool drsAvailable() { return api().drs() && api().gpu; }

bool drsGet(uint32_t id, Setting& out) {
    Session s;
    return s && s.read(id, out);
}

bool drsSet(uint32_t id, uint32_t value) {
    Session s;
    return s && s.write(id, value) && api().save(s.s) == kOk;
}

bool drsRestore(uint32_t id, const Setting& p) {
    Session s;
    return s && s.undo(id, p) && api().save(s.s) == kOk;
}

bool drsDryRun(uint32_t id, uint32_t value) {
    Session s;
    Setting before, mid, after;
    return s && s.read(id, before) && s.write(id, value) && s.read(id, mid) && mid.value == value && s.undo(id, before) &&
           s.read(id, after) && after.origin == before.origin && after.value == before.value;
}

bool getOffset(Clock c, Offset& out) {
    auto& n = nvml();
    if (!n.dev || !n.getOffset) return false;
    ClockOffset o{kOffsetVersion, (int)c, 0};
    if (n.getOffset(n.dev, &o)) return false;
    out = {o.mhz, o.min, o.max};
    return true;
}

bool setOffset(Clock c, int mhz, std::wstring* error) {
    auto& n = nvml();
    if (!n.dev || !n.setOffset) {
        if (error) *error = L"driver sem suporte a ajuste de clock";
        return false;
    }
    ClockOffset o{kOffsetVersion, (int)c, 0, mhz};
    int r = n.setOffset(n.dev, &o);
    if (r && error) *error = n.errorText ? fromUtf8(n.errorText(r)) : fmt(L"erro %d", r);
    return r == 0;
}

}  // namespace vf::nv
