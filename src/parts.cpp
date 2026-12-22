#include "parts.h"
#include "system.h"
#include <winioctl.h>
#include <algorithm>
#include <cmath>
#include <numeric>
#include <random>
#include <thread>

namespace vf {
namespace {

// Trabalho típico de jogo fora da placa de vídeo: busca de caminho, transformações e ordenação.
uint64_t gameTask(uint32_t seed) {
    constexpr int N = 48;
    uint32_t r = seed * 2654435761u | 1;
    auto rnd = [&] { r ^= r << 13; r ^= r >> 17; r ^= r << 5; return r; };
    uint8_t cost[N * N];
    uint16_t dist[N * N];
    for (int i = 0; i < N * N; i++) { cost[i] = (uint8_t)(1 + rnd() % 9); dist[i] = 0xFFFF; }
    std::pair<uint16_t, uint16_t> heap[N * N * 4];
    int n = 0;
    auto cmp = [](auto& a, auto& b) { return a.first > b.first; };
    dist[0] = 0;
    heap[n++] = {uint16_t(0), uint16_t(0)};
    while (n) {
        std::pop_heap(heap, heap + n, cmp);
        auto [d, c] = heap[--n];
        if (d > dist[c]) continue;
        if (c == N * N - 1) break;
        int x = c % N, y = c / N;
        for (auto [dx, dy] : {std::pair{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) {
            int a = x + dx, b = y + dy;
            if (a < 0 || b < 0 || a >= N || b >= N) continue;
            int k = b * N + a;
            uint16_t e = (uint16_t)(d + cost[k]);
            if (e < dist[k] && n < (int)std::size(heap)) { dist[k] = e; heap[n++] = {e, (uint16_t)k}; std::push_heap(heap, heap + n, cmp); }
        }
    }
    float m[16], acc = 0;
    for (float& v : m) v = (rnd() % 1000) / 1000.f - .5f;
    float keys[512];
    for (float& k : keys) {
        float p[4] = {(rnd() % 1000) * .01f, (rnd() % 1000) * .01f, (rnd() % 1000) * .01f, 1}, q[4]{};
        for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) q[i] += p[j] * m[j * 4 + i];
        k = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]) / (std::fabs(q[3]) + 1);
    }
    std::sort(keys, keys + 512);
    for (int i = 0; i < 512; i += 7) acc += keys[i];
    return dist[N * N - 1] + (uint64_t)(acc * 16);
}

std::atomic<uint64_t> g_sink{0};  // impede o compilador de descartar os cálculos

float cpuRate(unsigned threads, double secs, const std::atomic<bool>& cancel) {
    std::atomic<uint64_t> done{0};
    std::vector<std::thread> th;
    double t0 = nowSeconds();
    for (unsigned t = 0; t < threads; t++)
        th.emplace_back([&, t] {
            uint64_t n = 0, s = 0;
            while (nowSeconds() - t0 < secs && !cancel) for (int i = 0; i < 8; i++) s += gameTask((uint32_t)(t * 100003 + n++));
            done += n; g_sink += s;
        });
    for (auto& t : th) t.join();
    return (float)(done / (nowSeconds() - t0));
}

// Mediana das repetições; acumula a maior incerteza.
template <class F> float repeated(int n, F f, float& noise) {
    std::vector<float> v(n);
    for (float& x : v) x = f();
    float e = 0, m = medianOf(v, e);
    noise = std::max(noise, e);
    return m;
}

struct RamBuffer {
    static constexpr size_t bytes = 512ull << 20, words = bytes / 8;
    void* p = VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    uint64_t* m = (uint64_t*)p;
    const unsigned nt = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 16u);
    RamBuffer() { if (p) each([&](size_t a, size_t b) { for (size_t i = a; i < b; i++) m[i] = i; }); }
    RamBuffer(const RamBuffer&) = delete;
    ~RamBuffer() { if (p) VirtualFree(p, 0, MEM_RELEASE); }
    template <class F> void each(F fn) { std::vector<std::thread> th; for (unsigned t = 0; t < nt; t++) th.emplace_back([&, t] { fn(words / nt * t, words / nt * (t + 1)); }); for (auto& t : th) t.join(); }
    float readGBs(double secs, const std::atomic<bool>& cancel) {
        double t0 = nowSeconds();
        uint64_t n = 0;
        for (; nowSeconds() - t0 < secs && !cancel; n++) each([&](size_t a, size_t b) { uint64_t s = 0; for (size_t i = a; i < b; i++) s += m[i]; g_sink += s; });
        return (float)(n * (words / nt * nt * 8) / (nowSeconds() - t0) / 1e9);
    }
};

struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    Handle(HANDLE x) : h(x) {}
    Handle(const Handle&) = delete;
    ~Handle() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    explicit operator bool() const { return h != INVALID_HANDLE_VALUE; }
};
struct Pages {
    void* p;
    explicit Pages(size_t n) : p(VirtualAlloc(nullptr, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)) {}
    Pages(const Pages&) = delete;
    ~Pages() { if (p) VirtualFree(p, 0, MEM_RELEASE); }
};

float readRate(const std::wstring& path, uint64_t size, DWORD block, unsigned threads, bool random, double secs, const std::atomic<bool>& cancel) {
    std::atomic<uint64_t> bytes{0}, next{0};
    std::atomic<bool> bad{false};
    std::vector<std::thread> th;
    double t0 = nowSeconds();
    for (unsigned t = 0; t < threads; t++)
        th.emplace_back([&, t] {
            // Sem o cache do Windows, para medir o disco e não a memória.
            Handle f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, nullptr));
            Pages buf(block);
            if (!f || !buf.p) { bad = true; return; }
            std::mt19937_64 rng(t + 1);
            const uint64_t blocks = size / block;
            while (nowSeconds() - t0 < secs && !cancel) {
                uint64_t at = (random ? rng() % blocks : next++ % blocks) * block;
                OVERLAPPED o{};
                o.Offset = (DWORD)at; o.OffsetHigh = (DWORD)(at >> 32);
                DWORD got = 0;
                if (!ReadFile(f.h, buf.p, block, &got, &o) || got != block) { bad = true; return; }
                bytes += got;
            }
        });
    for (auto& t : th) t.join();
    return bad ? 0 : (float)(bytes / (nowSeconds() - t0) / 1e6);
}

struct Volume { wchar_t letter; DWORD disk; uint64_t free; bool system; };

// Um volume por disco físico: o do Windows ou o que tiver mais espaço.
std::vector<Volume> volumes() {
    std::vector<Volume> v;
    wchar_t win[MAX_PATH]{};
    GetWindowsDirectoryW(win, MAX_PATH);
    for (wchar_t c = L'A'; c <= L'Z'; c++) {
        std::wstring root = std::wstring(1, c) + L":\\";
        if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED) continue;
        ULARGE_INTEGER fr{};
        if (!GetDiskFreeSpaceExW(root.c_str(), &fr, nullptr, nullptr) || fr.QuadPart < 4ull << 30) continue;
        Handle h(CreateFileW((L"\\\\.\\" + std::wstring(1, c) + L":").c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
        STORAGE_DEVICE_NUMBER sn{};
        DWORD n;
        if (!h || !DeviceIoControl(h.h, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &sn, sizeof sn, &n, nullptr)) continue;
        Volume q{c, sn.DeviceNumber, fr.QuadPart, towupper(win[0]) == c};
        auto it = std::find_if(v.begin(), v.end(), [&](auto& x) { return x.disk == q.disk; });
        if (it == v.end()) v.push_back(q);
        else if (!it->system && (q.system || q.free > it->free)) *it = q;
    }
    std::stable_sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.system > b.system; });
    if (v.size() > 4) v.resize(4);
    return v;
}

bool measureDisk(const Volume& v, DiskScore& d, int reps, const std::atomic<bool>& cancel) {
    std::wstring path = (v.system ? g_dataDir : std::wstring(1, v.letter) + L":") + fmt(L"\\GameTune-teste-%lu.tmp", GetCurrentProcessId());
    // CREATE_NEW nunca substitui um arquivo existente; o Windows apaga este ao fechar, até em caso de falha.
    Handle f(CreateFileW(path.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_NO_BUFFERING, nullptr));
    const DWORD chunk = 4 << 20;
    Pages buf(chunk);
    if (!f || !buf.p) return false;
    std::mt19937_64 rng(99);  // dados que o disco não consegue comprimir
    for (size_t i = 0; i < chunk / 8; i++) ((uint64_t*)buf.p)[i] = rng();
    uint64_t size = 0;
    for (double t0 = nowSeconds(); size < 512ull << 20 && nowSeconds() - t0 < 3 && !cancel; size += chunk) {
        DWORD n;
        ((uint64_t*)buf.p)[0] = size;
        if (!WriteFile(f.h, buf.p, chunk, &n, nullptr) || n != chunk) return false;
    }
    FlushFileBuffers(f.h);
    if (size < 32ull << 20) return false;
    // O arquivo é gravado uma vez só; as repetições apenas leem, sem desgastar o SSD.
    std::vector<float> v3[3];
    for (int i = 0; i < reps; i++) {
        v3[0].push_back(readRate(path, size, 1 << 20, 4, false, 1, cancel));
        v3[1].push_back(readRate(path, size, 4096, 1, true, 1, cancel));
        v3[2].push_back(readRate(path, size, 65536, 8, true, 1, cancel));
    }
    float ignored = 0;
    d.seq = medianOf(v3[0], ignored); d.rnd = medianOf(v3[1], ignored); d.stream = medianOf(v3[2], ignored);
    return d.seq > 0 && d.rnd > 0;
}
}  // namespace

float medianOf(std::vector<float> v, float& noise) {
    noise = 0;
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    const float med = n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
    if (n < 2 || med <= 0) return med;
    double mean = std::accumulate(v.begin(), v.end(), 0.0) / n, sq = 0;
    for (float x : v) sq += (x - mean) * (x - mean);
    // Erro da mediana (1,25 desvio / raiz de n), com cobertura de dois desvios.
    noise = (float)(2.5 * std::sqrt(sq / (n - 1)) / std::sqrt((double)n) / med * 100);
    return med;
}

std::vector<TestDisk> testDisks() {
    std::vector<TestDisk> r;
    for (auto& v : volumes()) {
        TestDisk t{v.letter, false, L""};
        for (auto& q : systemInfo().disks) if (q.number == v.disk) { t.ssd = q.ssd; t.model = q.model; }
        r.push_back(t);
    }
    return r;
}

bool measureParts(PartScores& o, const PartsPlan& plan, const std::atomic<bool>& cancel, const std::function<void(const std::wstring&, float)>& step) {
    const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
    std::vector<Volume> vol;
    if (plan.disk) for (auto& v : volumes()) if (plan.skipDisks.find(v.letter) == std::wstring::npos) vol.push_back(v);
    // Duração prevista de cada parte, para a barra de progresso.
    const float tc = plan.cpu ? .3f + plan.cpu * 1.3f : 0, tr = plan.ram ? 2 + plan.ram * .7f : 0, td = 2 + plan.disk * 3.f, all = std::max(.1f, tc + tr + td * vol.size());
    if (plan.cpu) {
        step(L"CPU: um núcleo", 0);
        cpuRate(1, .3, cancel);  // tira o processador do repouso antes de medir
        o.cpu1 = repeated(plan.cpu, [&] { return cpuRate(1, .6, cancel); }, o.noise);
        step(L"CPU: todos os núcleos", tc / 2 / all);
        o.cpuN = repeated(plan.cpu, [&] { return cpuRate(threads, .7, cancel); }, o.noise);
    }
    if (cancel) return false;

    if (plan.ram) {
        step(L"RAM: velocidade de leitura", tc / all);
        RamBuffer mem;
        if (auto* m = mem.m) {
            o.ramGBs = repeated(plan.ram, [&] { return mem.readGBs(.4, cancel); }, o.noise);
            step(L"RAM: tempo de resposta", (tc + tr / 2) / all);
            // Percurso aleatório por uma área maior que o cache de qualquer processador comum.
            const size_t lines = (256ull << 20) / 64;
            std::vector<uint32_t> ord(lines);
            std::iota(ord.begin(), ord.end(), 0);
            std::shuffle(ord.begin(), ord.end(), std::mt19937(7));
            for (size_t i = 0; i < lines; i++) m[(size_t)ord[i] * 8] = (uint64_t)ord[(i + 1) % lines] * 8;
            uint64_t p = 0;
            o.ramNs = repeated(plan.ram, [&] {
                const int hops = cancel ? 1 : 2500000;
                double t0 = nowSeconds();
                for (int i = 0; i < hops; i++) p = m[p];
                return (float)((nowSeconds() - t0) * 1e9 / hops);
            }, o.noise);
            g_sink += p;
        }
    }
    if (cancel) return false;

    for (size_t i = 0; i < vol.size() && !cancel; i++) {
        step(fmt(L"Disco %c: leitura", vol[i].letter), (tc + tr + td * i) / all);
        DiskScore d;
        d.letter = vol[i].letter;
        for (auto& q : systemInfo().disks) if (q.number == vol[i].disk) d.ssd = q.ssd;
        if (!measureDisk(vol[i], d, plan.disk, cancel)) d.seq = d.rnd = d.stream = 0;
        o.disks.push_back(d);
    }
    return !cancel;
}

void endurePart(bool ram, const std::atomic<bool>& cancel, const std::function<bool(double, float)>& lap) {
    std::unique_ptr<RamBuffer> mem = ram ? std::make_unique<RamBuffer>() : nullptr;
    if (mem && !mem->p) return;
    const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
    for (double t0 = nowSeconds(); !cancel;) {
        float v = ram ? mem->readGBs(2, cancel) : cpuRate(threads, 2, cancel);
        if (cancel || !lap(nowSeconds() - t0, v)) return;
    }
}

}  // namespace vf
