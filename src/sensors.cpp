#include "sensors.h"
#include "nvidia.h"
#include "system.h"
#include <winternl.h>
#include <d3dkmthk.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <map>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>

namespace vf {
namespace {

int sane(double t) { return std::isfinite(t) && t > 5 && t < 130 ? (int)std::lround(t) : -1; }

// ---------- memória compartilhada de monitores já em execução ----------
struct View {
    HANDLE h = nullptr;
    const uint8_t* p = nullptr;
    size_t size = 0;
    explicit View(const wchar_t* name) {
        h = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
        if (h) p = (const uint8_t*)MapViewOfFile(h, FILE_MAP_READ, 0, 0, 0);
        MEMORY_BASIC_INFORMATION m;
        if (p && VirtualQuery(p, &m, sizeof m)) size = m.RegionSize;
    }
    ~View() { if (p) UnmapViewOfFile(p); if (h) CloseHandle(h); }
    template <class T> T get(size_t o) const { T v{}; if (o + sizeof v <= size) memcpy(&v, p + o, sizeof v); return v; }
    std::string text(size_t o, size_t n) const { return o + n <= size ? std::string((const char*)p + o, strnlen((const char*)p + o, n)) : ""; }
};

int fromAfterburner() {
    View v(L"MAHMSharedMemory");
    if (!v.p || v.get<uint32_t>(0) != 0x4D41484D) return -1;
    uint32_t head = v.get<uint32_t>(8), n = v.get<uint32_t>(12), sz = v.get<uint32_t>(16);
    for (uint32_t i = 0; i < n && i < 512; i++) {
        size_t o = head + (size_t)i * sz;
        if (v.get<uint32_t>(o + 1320) == 0x80) return sane(v.get<float>(o + 1300));
    }
    return -1;
}

int fromHwinfo() {
    View v(L"Global\\HWiNFO_SENS_SM2");
    if (!v.p) return -1;
    uint32_t off = v.get<uint32_t>(32), sz = v.get<uint32_t>(36), n = v.get<uint32_t>(40);
    int best = -1;
    for (uint32_t i = 0; i < n && i < 4096; i++) {
        size_t o = off + (size_t)i * sz;
        if (v.get<uint32_t>(o) != 1) continue;
        std::string l = v.text(o + 12, 128);
        int t = sane(v.get<double>(o + 284));
        if (l.find("Tctl/Tdie") != std::string::npos || l == "CPU Package") return t;
        if (best < 0 && l.rfind("CPU", 0) == 0) best = t;
    }
    return best;
}

int fromCoreTemp() {
    View v(L"CoreTempMappingObjectEx");
    if (!v.p) return -1;
    size_t o = 256 * 4 + 128 * 4;
    uint32_t cores = std::min(v.get<uint32_t>(o), 256u);
    size_t temps = o + 8, tail = temps + 256 * 4 + 16 + 100;
    bool f = v.get<uint8_t>(tail), delta = v.get<uint8_t>(tail + 1);
    float m = -1000;
    for (uint32_t i = 0; i < cores; i++) {
        float t = v.get<float>(temps + i * 4);
        if (delta) t = v.get<uint32_t>(256 * 4) - t;
        m = std::max(m, f ? (t - 32) / 1.8f : t);
    }
    return sane(m);
}

// ---------- PawnIO: driver assinado, com módulos verificados por ele próprio ----------
struct PawnIo {
    HANDLE h = nullptr;
    bool amd = false;
    HRESULT(__stdcall* exec)(HANDLE, PCSTR, const ULONG64*, SIZE_T, PULONG64, SIZE_T, PSIZE_T) = nullptr;
    PawnIo() {
        std::wstring vendor = regGetString(L"HKLM\\HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"VendorIdentifier");
        amd = vendor == L"AuthenticAMD";
        std::string blob;
        if (!readFile(exeDir() + (amd ? L"\\modules\\AMDFamily17.bin" : L"\\modules\\IntelMSR.bin"), blob)) return;
        wchar_t pf[MAX_PATH];
        if (!GetEnvironmentVariableW(L"ProgramW6432", pf, MAX_PATH)) return;
        HMODULE m = LoadLibraryExW((std::wstring(pf) + L"\\PawnIO\\PawnIOLib.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!m) return;
        auto open = (HRESULT(__stdcall*)(PHANDLE))GetProcAddress(m, "pawnio_open");
        auto load = (HRESULT(__stdcall*)(HANDLE, const UCHAR*, SIZE_T))GetProcAddress(m, "pawnio_load");
        exec = (decltype(exec))GetProcAddress(m, "pawnio_execute");
        if (!open || !load || !exec || FAILED(open(&h))) { h = nullptr; return; }
        if (FAILED(load(h, (const UCHAR*)blob.data(), blob.size()))) h = nullptr;
    }
    bool call(const char* fn, ULONG64 in, ULONG64& out) {
        SIZE_T n = 0;
        return SUCCEEDED(exec(h, fn, &in, 1, &out, 1, &n)) && n == 1;
    }
    int read() {
        if (!h) return -1;
        ULONG64 v = 0;
        if (amd) {
            // Mutex convencionado entre monitores para acesso ao espaço PCI/SMN.
            HANDLE mx = CreateMutexW(nullptr, FALSE, L"Global\\Access_PCI");
            if (mx && WaitForSingleObject(mx, 50) == WAIT_TIMEOUT) { CloseHandle(mx); return -1; }
            bool ok = call("ioctl_read_smn", 0x59800, v);
            if (mx) { ReleaseMutex(mx); CloseHandle(mx); }
            return ok ? sane((v >> 21 & 0x7FF) * 0.125 - (v & 0x80000 ? 49 : 0)) : -1;
        }
        ULONG64 tj = 0;
        if (!call("ioctl_read_msr", 0x1A2, tj) || !call("ioctl_read_msr", 0x1B1, v)) return -1;
        return sane((double)(tj >> 16 & 0xFF) - (double)(v >> 16 & 0x7F));
    }
};

// ---------- AMD Radeon (ADL) ----------
struct Adl {
    struct Log { int size; struct { int supported, value; } s[256]; };
    struct Info { int size, index; char udid[256]; int bus, device, function, vendor; char name[256], display[256]; int present, exist; char driver[256], driverExt[256], pnp[256]; int osDisplay; };
    void* ctx = nullptr;
    int adapter = -1;
    int(__cdecl* query)(void*, int, Log*) = nullptr;
    static void* __stdcall alloc(int n) { return malloc(n); }
    Adl() {
        HMODULE m = LoadLibraryExW(L"atiadlxx.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return;
        auto create = (int(__cdecl*)(void*(__stdcall*)(int), int, void**))GetProcAddress(m, "ADL2_Main_Control_Create");
        auto count = (int(__cdecl*)(void*, int*))GetProcAddress(m, "ADL2_Adapter_NumberOfAdapters_Get");
        query = (decltype(query))GetProcAddress(m, "ADL2_New_QueryPMLogData_Get");
        int n = 0;
        if (!create || !count || !query || create(alloc, 1, &ctx) || count(ctx, &n)) return;
        // Com vídeo integrado e placa dedicada, os dois AMD, vale a que os testes usam.
        auto& g = systemInfo().gpus;
        const std::string want = g.empty() ? "" : toUtf8(g[0].name);
        auto info = (int(__cdecl*)(void*, Info*, int))GetProcAddress(m, "ADL2_Adapter_AdapterInfo_Get");
        std::vector<Info> names(std::max(n, 0));
        if (!info || info(ctx, names.data(), (int)(names.size() * sizeof(Info)))) names.clear();
        auto l = std::make_unique<Log>();
        for (int i = 0; i < n; i++) {
            const int id = names.empty() ? i : names[i].index;
            *l = {sizeof(Log)};
            if (query(ctx, id, l.get()) || !l->s[8].supported) continue;
            if (adapter < 0) adapter = id;
            if (!names.empty() && want == names[i].name) { adapter = id; break; }
        }
    }
    bool read(Sensors& o) {
        if (adapter < 0) return false;
        auto l = std::make_unique<Log>();
        *l = {sizeof(Log)};
        if (query(ctx, adapter, l.get())) return false;
        auto v = [&](int i) { return l->s[i].supported ? l->s[i].value : -1; };
        o.gpuTemp = v(8); o.vramTemp = v(9); o.gpuHotspot = v(27); o.gpuLoad = v(19); o.gpuClock = v(1); o.gpuPower = v(23); o.gpuFan = v(15);
        return true;
    }
};

// Contador do próprio Windows, disponível para qualquer placa com driver WDDM 2.4 ou mais novo.
int windowsGpuTemp() {
    auto& g = systemInfo().gpus;
    if (g.empty()) return -1;
    D3DKMT_OPENADAPTERFROMLUID o{g[0].luid};
    if (D3DKMTOpenAdapterFromLuid(&o) < 0) return -1;
    D3DKMT_ADAPTER_PERFDATA d{};
    D3DKMT_QUERYADAPTERINFO q{o.hAdapter, KMTQAITYPE_ADAPTERPERFDATA, &d, sizeof d};
    int t = D3DKMTQueryAdapterInfo(&q) >= 0 ? sane(d.Temperature / 10.0) : -1;
    D3DKMT_CLOSEADAPTER c{o.hAdapter};
    D3DKMTCloseAdapter(&c);
    return t;
}

// Uso da placa segundo o Gerenciador de Tarefas: o mecanismo mais ocupado, somando todos os processos.
struct WindowsGpuLoad {
    PDH_HQUERY q = nullptr;
    PDH_HCOUNTER c = nullptr;
    std::wstring luid;
    explicit WindowsGpuLoad(const LUID& l) : luid(fmt(L"luid_0x%08X_0x%08X_", (unsigned)l.HighPart, (unsigned)l.LowPart)) {
        if (PdhOpenQueryW(nullptr, 0, &q) != ERROR_SUCCESS) { q = nullptr; return; }
        if (PdhAddEnglishCounterW(q, L"\\GPU Engine(*)\\Utilization Percentage", 0, &c) != ERROR_SUCCESS) c = nullptr;
        else PdhCollectQueryData(q);
    }
    WindowsGpuLoad(const WindowsGpuLoad&) = delete;
    ~WindowsGpuLoad() { if (q) PdhCloseQuery(q); }
    int read() {
        DWORD bytes = 0, n = 0;
        if (!c || PdhCollectQueryData(q) != ERROR_SUCCESS || PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &bytes, &n, nullptr) != (PDH_STATUS)PDH_MORE_DATA) return -1;
        std::vector<uint8_t> b(bytes);
        auto* v = (PDH_FMT_COUNTERVALUE_ITEM_W*)b.data();
        if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &bytes, &n, v) != ERROR_SUCCESS) return -1;
        // Nome: pid_N_luid_0x..._0x..._phys_0_eng_N_engtype_3D
        std::map<std::wstring, double> engine;
        for (DWORD i = 0; i < n; i++) {
            const wchar_t* at = wcsstr(v[i].szName, L"luid_");
            if (at && !_wcsnicmp(at, luid.c_str(), luid.size()) && (v[i].FmtValue.CStatus == PDH_CSTATUS_VALID_DATA || v[i].FmtValue.CStatus == PDH_CSTATUS_NEW_DATA)) engine[at] += v[i].FmtValue.doubleValue;
        }
        double top = -1;
        for (auto& e : engine) top = std::max(top, e.second);
        return top < 0 ? -1 : (int)std::lround(std::min(top, 100.0));
    }
};

// Leituras do Windows que servem a qualquer fabricante: memória de vídeo e núcleos da CPU.
struct WindowsCounters {
    PDH_HQUERY q = nullptr;
    PDH_HCOUNTER vram = nullptr, perf = nullptr, core = nullptr;
    std::wstring luid;
    DWORD baseMhz = 0;
    explicit WindowsCounters(const LUID& l) : luid(fmt(L"luid_0x%08X_0x%08X_", (unsigned)l.HighPart, (unsigned)l.LowPart)) {
        regGetDword(L"HKLM\\HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"~MHz", baseMhz);
        if (PdhOpenQueryW(nullptr, 0, &q) != ERROR_SUCCESS) { q = nullptr; return; }
        auto add = [&](const wchar_t* p, PDH_HCOUNTER& c) { if (PdhAddEnglishCounterW(q, p, 0, &c) != ERROR_SUCCESS) c = nullptr; };
        add(L"\\GPU Adapter Memory(*)\\Dedicated Usage", vram);
        add(L"\\Processor Information(_Total)\\% Processor Performance", perf);
        add(L"\\Processor Information(*)\\% Processor Time", core);
        PdhCollectQueryData(q);
    }
    WindowsCounters(const WindowsCounters&) = delete;
    ~WindowsCounters() { if (q) PdhCloseQuery(q); }
    // Maior valor entre as instâncias aceitas; -1 se não houver.
    static double top(PDH_HCOUNTER c, DWORD format, const std::function<bool(const wchar_t*)>& accept) {
        DWORD bytes = 0, n = 0;
        if (!c || PdhGetFormattedCounterArrayW(c, format, &bytes, &n, nullptr) != (PDH_STATUS)PDH_MORE_DATA) return -1;
        std::vector<uint8_t> b(bytes);
        auto* v = (PDH_FMT_COUNTERVALUE_ITEM_W*)b.data();
        if (PdhGetFormattedCounterArrayW(c, format, &bytes, &n, v) != ERROR_SUCCESS) return -1;
        double best = -1;
        for (DWORD i = 0; i < n; i++)
            if ((v[i].FmtValue.CStatus == PDH_CSTATUS_VALID_DATA || v[i].FmtValue.CStatus == PDH_CSTATUS_NEW_DATA) && accept(v[i].szName)) best = std::max(best, v[i].FmtValue.doubleValue);
        return best;
    }
    void read(Sensors& s, uint64_t dedicated) {
        if (!q || PdhCollectQueryData(q) != ERROR_SUCCESS) return;
        // Vídeo integrado usa a RAM: a memória dedicada dele não diz nada.
        if (!s.vramTotal && dedicated >= 1ull << 30)
            if (double v = top(vram, PDH_FMT_DOUBLE, [&](const wchar_t* n) { return !_wcsnicmp(n, luid.c_str(), luid.size()); }); v >= 0) { s.vramUsed = (uint64_t)v; s.vramTotal = dedicated; }
        // Acima de 100% é turbo; mesma conta do Gerenciador de Tarefas.
        if (double v = top(perf, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, [](const wchar_t*) { return true; }); v > 0 && baseMhz) s.cpuClock = (int)std::lround(v / 100 * baseMhz);
        if (double v = top(core, PDH_FMT_DOUBLE, [](const wchar_t* n) { return !wcsstr(n, L"_Total"); }); v >= 0) s.cpuCore = (int)std::lround(std::min(v, 100.0));
    }
};

std::mutex g_mx;
Sensors g_now;
std::thread g_thread;
HANDLE g_stop = nullptr;

uint64_t ft(const FILETIME& f) { return (uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime; }

void loop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    PawnIo pawn;
    Adl adl;
    Gpu gpu;  // a mesma usada nos testes
    if (auto& g = systemInfo().gpus; !g.empty()) gpu = g[0];
    const bool nvidia = nv::available() && gpu.vendor == 0x10DE;
    std::unique_ptr<WindowsGpuLoad> load;
    std::unique_ptr<WindowsCounters> counters;
    uint64_t pi = 0, pt = 0;
    do {
        Sensors s;
        if (nvidia) {
            auto g = nv::readStatus();
            s.gpuTemp = g.temp; s.gpuHotspot = g.hotspot; s.vramTemp = g.vram; s.gpuLoad = g.load;
            s.gpuClock = g.clockMhz; s.gpuPower = g.powerW; s.gpuFan = g.fan; s.gpuLimit = g.limit; s.vramUsed = g.vramUsed; s.vramTotal = g.vramTotal;
        } else if (gpu.vendor == 0x1002) {
            adl.read(s);
        }
        if (s.gpuLoad < 0) {
            if (!load) load = std::make_unique<WindowsGpuLoad>(gpu.luid);
            else s.gpuLoad = load->read();
        }
        if (s.gpuTemp < 0) s.gpuTemp = windowsGpuTemp();
        if (!counters) counters = std::make_unique<WindowsCounters>(gpu.luid);
        else counters->read(s, gpu.vram);
        const std::pair<const wchar_t*, std::function<int()>> src[] = {
            {L"PawnIO", [&] { return pawn.read(); }}, {L"HWiNFO", fromHwinfo}, {L"Core Temp", fromCoreTemp}, {L"MSI Afterburner", fromAfterburner}};
        for (auto& [n, f] : src)
            if ((s.cpuTemp = f()) >= 0) { s.cpuTempSource = n; break; }
        FILETIME i, k, u;
        if (GetSystemTimes(&i, &k, &u)) {
            uint64_t idle = ft(i), tot = ft(k) + ft(u);
            if (pt && tot > pt) s.cpuLoad = (int)std::lround(100.0 * (1.0 - (double)(idle - pi) / (tot - pt)));
            pi = idle; pt = tot;
        }
        MEMORYSTATUSEX m{sizeof m};
        GlobalMemoryStatusEx(&m);
        s.ramTotal = m.ullTotalPhys;
        s.ramUsed = m.ullTotalPhys - m.ullAvailPhys;
        std::lock_guard l(g_mx);
        g_now = s;
    } while (WaitForSingleObject(g_stop, 1000) == WAIT_TIMEOUT);
}
}  // namespace

void startSensors() {
    if (g_thread.joinable()) return;
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_thread = std::thread(loop);
}
void stopSensors() {
    if (!g_thread.joinable()) return;
    SetEvent(g_stop);
    g_thread.join();
    CloseHandle(g_stop);
}
int windowsGpuLoad(double seconds) {
    auto& g = systemInfo().gpus;
    if (g.empty()) return -1;
    WindowsGpuLoad l(g[0].luid);
    Sleep((DWORD)(seconds * 1000));
    return l.read();
}
Sensors sensorsNow() { std::lock_guard l(g_mx); return g_now; }

}  // namespace vf
