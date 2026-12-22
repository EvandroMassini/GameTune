#include "fps.h"
#include <evntcons.h>
#include <evntrace.h>
#include <algorithm>
#include <deque>
#include <numeric>
#include <thread>

namespace vf {

float lowFps(std::vector<float> v, float fraction) {
    if (v.empty()) return 0;
    size_t n = std::max<size_t>(1, (size_t)(v.size() * fraction));
    std::nth_element(v.begin(), v.begin() + (n - 1), v.end(), std::greater<>());
    double sum = std::accumulate(v.begin(), v.begin() + n, 0.0);
    return sum > 0 ? (float)(1000.0 * n / sum) : 0;
}

std::vector<size_t> findDrops(const std::vector<float>& v) {
    std::vector<size_t> r;
    if (v.size() < 30) return r;
    // Compara com o ritmo dos 30 quadros anteriores: uma mudança de cena que se mantém não é
    // queda brusca. Os 8 ms evitam alarmes imperceptíveis em FPS muito alto.
    std::vector<float> s(30);
    for (size_t i = 30; i < v.size(); i++) {
        std::copy(v.begin() + i - 30, v.begin() + i, s.begin());
        std::nth_element(s.begin(), s.begin() + 15, s.end());
        if (v[i] > std::max(s[15] * 2.5f, s[15] + 8.0f)) r.push_back(i);
    }
    return r;
}

FpsStats statsFrom(const std::vector<float>& ms) {
    FpsStats s;
    float sum = 0;
    size_t n = 0;
    while (n < ms.size() && sum < 1000) sum += ms[ms.size() - ++n];
    if (n < 3) return s;
    s.fps = n * 1000 / sum;
    s.frameMs = sum / n;
    s.low1 = lowFps(ms, 0.01f);
    s.low01 = lowFps(ms, 0.001f);
    auto drops = findDrops(ms);
    s.drops = (int)drops.size();
    s.dropNow = !drops.empty() && std::accumulate(ms.begin() + drops.back() + 1, ms.end(), 0.0) < 1500;
    s.history.assign(ms.end() - std::min<size_t>(ms.size(), 160), ms.end());
    s.valid = true;
    return s;
}

namespace {
constexpr GUID kDxgi = {0xca11c036, 0x0102, 0x4a2d, {0xa6, 0xad, 0xf0, 0x3c, 0xfe, 0xd5, 0xd3, 0xc9}};
constexpr GUID kD3d9 = {0x783aca0a, 0x790e, 0x4d7f, {0x84, 0x51, 0xaa, 0x85, 0x05, 0x11, 0xc6, 0xb9}};
constexpr GUID kKernel = {0x802ec45a, 0x1e99, 0x4b83, {0x99, 0x20, 0x87, 0xc9, 0x82, 0x77, 0xba, 0x9d}};
const wchar_t kSession[] = L"GameTune-FPS" VF_SUFFIX;
constexpr double kWindow = 30.0;

struct Chain { std::deque<double> t; bool runtime = false; };
std::mutex g_mx;
std::map<DWORD, std::map<uint64_t, Chain>> g_procs;
TRACEHANDLE g_session = 0, g_trace = INVALID_PROCESSTRACE_HANDLE;
std::thread g_thread;
double g_freq = 1;

struct Props { EVENT_TRACE_PROPERTIES p; wchar_t name[64]; };
void initProps(Props& x) {
    x = {};
    x.p.Wnode.BufferSize = sizeof x;
    x.p.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    x.p.Wnode.ClientContext = 1;  // QPC
    x.p.LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
    x.p.BufferSize = 64;
    x.p.MinimumBuffers = 16;
    x.p.MaximumBuffers = 64;
    x.p.FlushTimer = 1;
    x.p.LoggerNameOffset = offsetof(Props, name);
}

void WINAPI onEvent(EVENT_RECORD* e) {
    const auto& h = e->EventHeader;
    const uint8_t* d = (const uint8_t*)e->UserData;
    USHORT id = h.EventDescriptor.Id;
    bool wide = !(h.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER);
    size_t ptr = wide ? 8 : 4;
    uint64_t chain = 0;
    bool runtime = true;
    if (h.ProviderId == kDxgi || h.ProviderId == kD3d9) {
        if (h.ProviderId == kDxgi ? (id != 42 && id != 55) : id != 1) return;
        if (e->UserDataLength < ptr + 4) return;
        uint32_t flags;
        memcpy(&chain, d, ptr);
        memcpy(&flags, d + ptr, 4);
        if (h.ProviderId == kDxgi && (flags & 1)) return;  // DXGI_PRESENT_TEST não exibe quadro
    } else if (h.ProviderId == kKernel) {
        if (id != 184 || e->UserDataLength < 4 + ptr) return;
        memcpy(&chain, d + 4, ptr);
        runtime = false;  // cobre Vulkan e OpenGL, que não passam pelo DXGI
    } else return;
    double t = h.TimeStamp.QuadPart / g_freq;
    std::lock_guard l(g_mx);
    Chain& c = g_procs[h.ProcessId][chain ^ (runtime ? 1ull << 63 : 0)];
    c.runtime = runtime;
    if (!c.t.empty() && t <= c.t.back()) return;
    c.t.push_back(t);
    while (c.t.size() > 1 && c.t.front() < t - kWindow) c.t.pop_front();
}
}  // namespace

bool startFps(std::wstring& err) {
    if (g_session) return true;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_freq = (double)f.QuadPart;
    Props p;
    initProps(p);
    ControlTraceW(0, kSession, &p.p, EVENT_TRACE_CONTROL_STOP);  // sessão órfã de uma execução anterior
    initProps(p);
    ULONG r = StartTraceW(&g_session, kSession, &p.p);
    if (r) {
        g_session = 0;
        err = r == ERROR_ACCESS_DENIED ? L"é preciso executar como administrador" : fmt(L"erro %lu ao iniciar o ETW", r);
        return false;
    }
    auto enable = [](const GUID& g, ULONGLONG kw, std::vector<USHORT> ids) {
        Bytes b(sizeof(EVENT_FILTER_EVENT_ID) + ids.size() * 2);
        auto* x = (EVENT_FILTER_EVENT_ID*)b.data();
        x->FilterIn = TRUE;
        x->Count = (USHORT)ids.size();
        std::copy(ids.begin(), ids.end(), x->Events);
        EVENT_FILTER_DESCRIPTOR fd{(ULONGLONG)(uintptr_t)x, (ULONG)(offsetof(EVENT_FILTER_EVENT_ID, Events) + ids.size() * 2), EVENT_FILTER_TYPE_EVENT_ID};
        ENABLE_TRACE_PARAMETERS ep{ENABLE_TRACE_PARAMETERS_VERSION_2};
        ep.EnableFilterDesc = &fd;
        ep.FilterDescCount = 1;
        return EnableTraceEx2(g_session, &g, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, kw, 0, 0, &ep);
    };
    ULONG a = enable(kDxgi, 2, {42, 55});
    enable(kD3d9, 2, {1});
    enable(kKernel, 0x8000000, {184});
    EVENT_TRACE_LOGFILEW lf{};
    lf.LoggerName = (LPWSTR)kSession;
    lf.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    lf.EventRecordCallback = onEvent;
    g_trace = OpenTraceW(&lf);
    if (a || g_trace == INVALID_PROCESSTRACE_HANDLE) {
        err = fmt(L"erro %lu ao ler eventos de vídeo", a ? a : GetLastError());
        stopFps();
        return false;
    }
    g_thread = std::thread([] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        ProcessTrace(&g_trace, 1, nullptr, nullptr);
    });
    return true;
}

void stopFps() {
    if (!g_session) return;
    Props p;
    initProps(p);
    ControlTraceW(g_session, nullptr, &p.p, EVENT_TRACE_CONTROL_STOP);
    if (g_trace != INVALID_PROCESSTRACE_HANDLE) CloseTrace(g_trace);
    if (g_thread.joinable()) g_thread.join();
    g_session = 0;
    g_trace = INVALID_PROCESSTRACE_HANDLE;
    std::lock_guard l(g_mx);
    g_procs.clear();
}

FpsStats fpsFor(DWORD pid) {
    FpsStats s;
    if (!g_session) return s;
    // Sem isto os eventos chegariam em blocos de 1 s.
    Props p;
    initProps(p);
    ControlTraceW(g_session, nullptr, &p.p, EVENT_TRACE_CONTROL_FLUSH);
    double now = nowSeconds();
    std::vector<double> t;
    {
        std::lock_guard l(g_mx);
        for (auto it = g_procs.begin(); it != g_procs.end();) {
            std::erase_if(it->second, [&](auto& c) { return c.second.t.back() < now - 5; });
            it = it->second.empty() ? g_procs.erase(it) : std::next(it);
        }
        auto it = g_procs.find(pid);
        if (it == g_procs.end()) return s;
        // Prefere o evento da API gráfica; dentro dela, a janela que mais apresentou quadros.
        const Chain* best = nullptr;
        for (auto& [k, c] : it->second)
            if (!best || c.runtime > best->runtime || (c.runtime == best->runtime && c.t.size() > best->t.size())) best = &c;
        t.assign(best->t.begin(), best->t.end());
    }
    if (t.size() < 3 || t.back() < now - 2) return s;
    std::vector<float> ms(t.size() - 1);
    for (size_t i = 1; i < t.size(); i++) ms[i - 1] = (float)((t[i] - t[i - 1]) * 1000);
    size_t k = std::lower_bound(t.begin(), t.end(), t.back() - 1.0) - t.begin();
    size_t n = t.size() - 1 - k;
    if (n) { s.fps = (float)(n / (t.back() - t[k])); s.frameMs = 1000 / s.fps; }
    s.low1 = lowFps(ms, 0.01f);
    s.low01 = lowFps(ms, 0.001f);
    auto drops = findDrops(ms);
    s.drops = (int)drops.size();
    s.dropNow = !drops.empty() && t[drops.back() + 1] > now - 1.5;
    size_t h = std::min<size_t>(ms.size(), 160);
    s.history.assign(ms.end() - h, ms.end());
    s.valid = n > 0;
    return s;
}

}  // namespace vf
