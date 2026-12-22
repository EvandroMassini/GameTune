#include "lab.h"
#include "sensors.h"
#include "system.h"
#include "tweaks.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <immintrin.h>
#include <intrin.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <numeric>
#include <random>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace vf {
namespace {
std::atomic<bool> g_cancel{false}, g_fault{false};
std::mutex g_mx;
LabState g_state;
std::thread g_thread;

bool gpuHot(std::wstring& why) {
    Sensors s = sensorsNow();
    if (s.gpuTemp >= 86) why = fmt(L"GPU a %d °C", s.gpuTemp);
    else if (s.gpuHotspot >= 105) why = fmt(L"ponto quente da GPU a %d °C", s.gpuHotspot);
    else if (s.vramTemp >= 104) why = fmt(L"VRAM a %d °C", s.vramTemp);
    return !why.empty();
}

// ---------- GPU ----------
const char kCompute[] = R"(
cbuffer C : register(b0) { uint seed; uint words; uint fault; uint pad; };
RWByteAddressBuffer buf : register(u0);
RWByteAddressBuffer cnt : register(u1);
ByteAddressBuffer ref : register(t0);
uint mix(uint x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16; return x; }
uint work(uint i) {
    uint h = mix(i * 2654435761u + 17);
    float4 v = float4(h & 255, (h >> 8) & 255, (h >> 16) & 255, h >> 24) / 256.0 + 0.5;
    [loop] for (uint k = 0; k < 700; k++) {
        v = mad(v, v.yzwx, float4(0.13, 0.37, 0.71, 0.19));
        v = frac(v) + sqrt(v * 0.5 + 0.25);
        h = mix(h ^ asuint(v.x)) + (asuint(v.w) * 0x9E3779B9u);
    }
    return h ^ asuint(v.y) ^ asuint(v.z);
}
[numthreads(64, 1, 1)] void csWork(uint3 id : SV_DispatchThreadID) { buf.Store(id.x * 4, work(id.x)); }
[numthreads(64, 1, 1)] void csCheck(uint3 id : SV_DispatchThreadID) {
    uint v = work(id.x);
    if (fault && id.x == 5) v ^= 1;
    if (v != ref.Load(id.x * 4)) { uint o; cnt.InterlockedAdd(0, 1, o); }
}
uint4 pattern(uint a) { return uint4(mix(a ^ seed), mix(a + 1 ^ seed), ~mix(a ^ seed), a ^ seed); }
[numthreads(256, 1, 1)] void csFill(uint3 g : SV_GroupID, uint3 id : SV_GroupThreadID) {
    uint a = (g.y * 65535 + g.x) * 256 + id.x;
    if (a * 4 < words) buf.Store4(a * 16, pattern(a));
}
[numthreads(256, 1, 1)] void csVerify(uint3 g : SV_GroupID, uint3 id : SV_GroupThreadID) {
    uint a = (g.y * 65535 + g.x) * 256 + id.x;
    if (a * 4 >= words) return;
    uint4 v = buf.Load4(a * 16);
    if (fault && a == 9) v.x ^= 4;
    if (any(v != pattern(a))) { uint o; cnt.InterlockedAdd(0, 1, o); }
}
)";

struct GpuCtx {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGIAdapter3> ad;
    ComPtr<ID3D11Buffer> cb, cnt, cntRead;
    ComPtr<ID3D11UnorderedAccessView> cntU;
    std::wstring err;

    bool init() {
        ComPtr<IDXGIFactory1> f;
        ComPtr<IDXGIAdapter1> a;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f))) || !(a = bestAdapter(f.Get())) || FAILED(a.As(&ad)) ||
            FAILED(D3D11CreateDevice(a.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) {
            err = L"não foi possível iniciar o Direct3D";
            return false;
        }
        CD3D11_BUFFER_DESC d(16, D3D11_BIND_CONSTANT_BUFFER);
        dev->CreateBuffer(&d, nullptr, &cb);
        ComPtr<ID3D11ShaderResourceView> none;
        if (!raw(16, cnt, cntU, nullptr)) return false;
        CD3D11_BUFFER_DESC r(16, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);
        return cb && SUCCEEDED(dev->CreateBuffer(&r, nullptr, &cntRead));
    }
    bool raw(UINT bytes, ComPtr<ID3D11Buffer>& b, ComPtr<ID3D11UnorderedAccessView>& u, ComPtr<ID3D11ShaderResourceView>* s) {
        CD3D11_BUFFER_DESC d(bytes, D3D11_BIND_UNORDERED_ACCESS | (s ? D3D11_BIND_SHADER_RESOURCE : 0), D3D11_USAGE_DEFAULT, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS);
        if (FAILED(dev->CreateBuffer(&d, nullptr, &b))) { err = L"memória de vídeo insuficiente para o teste"; return false; }
        CD3D11_UNORDERED_ACCESS_VIEW_DESC ud(b.Get(), DXGI_FORMAT_R32_TYPELESS, 0, bytes / 4, D3D11_BUFFER_UAV_FLAG_RAW);
        if (FAILED(dev->CreateUnorderedAccessView(b.Get(), &ud, &u))) return false;
        if (!s) return true;
        CD3D11_SHADER_RESOURCE_VIEW_DESC sd(b.Get(), DXGI_FORMAT_R32_TYPELESS, 0, bytes / 4, D3D11_BUFFEREX_SRV_FLAG_RAW);
        return SUCCEEDED(dev->CreateShaderResourceView(b.Get(), &sd, s->ReleaseAndGetAddressOf()));
    }
    ComPtr<ID3D11ComputeShader> shader(const char* entry) {
        ComPtr<ID3DBlob> b, m;
        ComPtr<ID3D11ComputeShader> cs;
        // Precisão IEEE: a comparação é bit a bit.
        if (SUCCEEDED(D3DCompile(kCompute, sizeof kCompute - 1, nullptr, nullptr, nullptr, entry, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, 0, &b, &m)))
            dev->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &cs);
        else err = m ? fromUtf8((char*)m->GetBufferPointer()).substr(0, 300) : L"shader inválido";
        return cs;
    }
    void bind(ID3D11ComputeShader* cs, ID3D11UnorderedAccessView* u, ID3D11ShaderResourceView* s, UINT seed, UINT words) {
        UINT c[4] = {seed, words, g_fault ? 1u : 0u, 0};
        ctx->UpdateSubresource(cb.Get(), 0, nullptr, c, 0, 0);
        ID3D11UnorderedAccessView* us[] = {u, cntU.Get()};
        ID3D11ShaderResourceView* nil = nullptr;
        ctx->CSSetShaderResources(0, 1, &nil);
        ctx->CSSetUnorderedAccessViews(0, 2, us, nullptr);
        ctx->CSSetShaderResources(0, 1, &s);
        ctx->CSSetConstantBuffers(0, 1, cb.GetAddressOf());
        ctx->CSSetShader(cs, nullptr, 0);
    }
    void clearCount() { UINT z[4]{}; ctx->ClearUnorderedAccessViewUint(cntU.Get(), z); }
    // Espera a GPU terminar; false indica que o driver reiniciou.
    bool count(uint64_t& n) {
        ctx->CopyResource(cntRead.Get(), cnt.Get());
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(ctx->Map(cntRead.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
        n = *(const uint32_t*)m.pData;
        ctx->Unmap(cntRead.Get(), 0);
        return dev->GetDeviceRemovedReason() == S_OK;
    }
};

bool stopNow(Stress& r, double end) {
    if (g_cancel) { r.cancelled = true; return true; }
    std::wstring why;
    if (gpuHot(why)) { r.hot = true; r.note = why; return true; }
    return nowSeconds() >= end;
}
}  // namespace

void labInjectFault(bool on) { g_fault = on; }

Stress stressGpuCore(double seconds) {
    Stress r;
    GpuCtx g;
    ComPtr<ID3D11Buffer> ref;
    ComPtr<ID3D11UnorderedAccessView> refU;
    ComPtr<ID3D11ShaderResourceView> refS;
    const UINT items = 1 << 19;
    if (!g.init() || !g.raw(items * 4, ref, refU, &refS)) { r.failed = true; r.note = g.err; return r; }
    auto work = g.shader("csWork"), check = g.shader("csCheck");
    if (!work || !check) { r.failed = true; r.note = g.err; return r; }
    g.bind(work.Get(), refU.Get(), nullptr, 0, items);
    g.ctx->Dispatch(items / 64, 1, 1);
    g.clearCount();
    double t0 = nowSeconds(), end = t0 + seconds;
    uint64_t n = 0;
    // Lotes curtos evitam o limite de 2 s do Windows e mantêm o cancelamento responsivo.
    int batch = 1;
    do {
        g.bind(check.Get(), nullptr, refS.Get(), 0, items);
        double b0 = nowSeconds();
        for (int i = 0; i < batch; i++) g.ctx->Dispatch(items / 64, 1, 1);
        if (!g.count(r.errors)) { r.lost = true; r.note = L"o driver de vídeo reiniciou"; return r; }
        n += batch;
        double dt = nowSeconds() - b0;
        if (dt < 0.05 && batch < 256) batch *= 2;
        else if (dt > 0.2 && batch > 1) batch /= 2;
        if (r.errors) break;
    } while (!stopNow(r, end));
    r.score = (float)(n * (double)items / 1e6 / (nowSeconds() - t0));
    return r;
}

Stress stressVram(double seconds, uint64_t maxBytes) {
    Stress r;
    GpuCtx g;
    if (!g.init()) { r.failed = true; r.note = g.err; return r; }
    DXGI_QUERY_VIDEO_MEMORY_INFO vi{};
    g.ad->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vi);
    const UINT chunk = 256u << 20;
    uint64_t freeB = vi.Budget > vi.CurrentUsage ? vi.Budget - vi.CurrentUsage : 0;
    size_t want = (size_t)std::max<uint64_t>(2, std::min(maxBytes, freeB * 7 / 10) / chunk);
    std::vector<ComPtr<ID3D11Buffer>> b(want);
    std::vector<ComPtr<ID3D11UnorderedAccessView>> u(want);
    size_t have = 0;
    while (have < want && g.raw(chunk, b[have], u[have], nullptr)) have++;
    auto fill = g.shader("csFill"), verify = g.shader("csVerify");
    if (have < 2 || !fill || !verify) { r.failed = true; r.note = g.err; return r; }
    have &= ~(size_t)1;
    g.clearCount();
    const UINT groups = chunk / 16 / 256, gx = 65535;
    auto pass = [&](ID3D11ComputeShader* cs, size_t i, UINT seed) {
        g.bind(cs, u[i].Get(), nullptr, seed, chunk / 4);
        g.ctx->Dispatch(std::min(groups, gx), (groups + gx - 1) / gx, 1);
    };
    // Cronometrado pela própria GPU, para não incluir atrasos da CPU nem de outros programas.
    ComPtr<ID3D11Query> dis, q0, q1;
    D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT}, qt{D3D11_QUERY_TIMESTAMP};
    if (FAILED(g.dev->CreateQuery(&qd, &dis)) || FAILED(g.dev->CreateQuery(&qt, &q0)) || FAILED(g.dev->CreateQuery(&qt, &q1))) { r.failed = true; return r; }
    std::vector<float> rates;
    double end = nowSeconds() + seconds;
    UINT seed = 0x51F15EED;
    do {
        // Padrão escrito em metade dos blocos, copiado para a outra metade e conferido nas duas.
        for (size_t i = 0; i < have / 2; i++) pass(fill.Get(), i, seed);
        if (!g.count(r.errors)) { r.lost = true; break; }
        for (size_t i = 0; i < have / 2 && !r.lost; i++) {
            g.ctx->Begin(dis.Get());
            g.ctx->End(q0.Get());
            for (int rep = 0; rep < 8; rep++) g.ctx->CopyResource(b[have / 2 + i].Get(), b[i].Get());
            g.ctx->End(q1.Get());
            g.ctx->End(dis.Get());
            if (!g.count(r.errors)) { r.lost = true; break; }
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
            UINT64 a = 0, z = 0;
            auto read = [&](ID3D11Query* q, void* d, UINT n) { HRESULT h; while ((h = g.ctx->GetData(q, d, n, 0)) == S_FALSE) Sleep(0); return h == S_OK; };
            if (read(dis.Get(), &dj, sizeof dj) && read(q0.Get(), &a, 8) && read(q1.Get(), &z, 8) && !dj.Disjoint && z > a)
                rates.push_back((float)(16.0 * chunk / ((double)(z - a) / dj.Frequency) / 1e9));
        }
        if (r.lost) break;
        for (size_t i = 0; i < have; i++) pass(verify.Get(), i, seed);
        if (!g.count(r.errors)) { r.lost = true; break; }
        seed = seed * 1664525 + 1013904223;
    } while (!r.errors && !stopNow(r, end));
    if (r.lost) r.note = L"o driver de vídeo reiniciou";
    // Percentil 90: outros programas só conseguem reduzir a taxa, nunca aumentá-la.
    if (!rates.empty()) {
        size_t k = rates.size() * 9 / 10;
        std::nth_element(rates.begin(), rates.begin() + k, rates.end());
        r.score = rates[k];
    }
    return r;
}

TuneResult tune(int start, TuneLimits lim, bool regress, const TunePort& port, double quick, double confirm) {
    TuneResult t;
    std::wstring err;
    float best = 0;
    auto report = [&](const std::wstring& s, float p) { if (port.progress) port.progress(s, p, t.points); };
    enum class R { Ok, Bad, Stop };
    std::wstring reason;
    auto probe = [&](int off, double secs) {
        if (!port.set(off, err)) { t.message = L"O driver recusou o clock: " + err; return R::Stop; }
        Stress s = port.stress(secs);
        if (s.cancelled) { t.cancelled = true; t.message = L"Busca cancelada."; return R::Stop; }
        if (s.failed) { t.message = L"O teste não pôde ser executado: " + s.note; return R::Stop; }
        auto dropped = [&] { return regress && best > 0 && s.stable() && !s.hot && s.score < best * 0.985f; };
        // Uma queda isolada pode vir de outro programa; só vale se repetir.
        for (int i = 0; i < 2 && dropped(); i++) {
            Stress again = port.stress(secs);
            if (again.cancelled) { t.cancelled = true; t.message = L"Busca cancelada."; return R::Stop; }
            if (again.failed) { t.message = L"O teste não pôde ser executado: " + again.note; return R::Stop; }
            again.score = std::max(again.score, s.score);
            s = again;
        }
        bool slow = dropped();
        bool ok = s.stable() && !slow;
        t.points.push_back({off, ok, s.score});
        reason = s.lost ? L"o driver reiniciou" : s.errors ? fmt(L"%llu erros de cálculo", s.errors) : slow ? L"o desempenho caiu, sinal de correção de erros" : L"";
        if (ok) best = std::max(best, s.score);
        if (s.hot) { t.hot = true; t.message = L"Subida encerrada por temperatura (" + s.note + L")."; }
        return ok ? R::Ok : R::Bad;
    };
    auto giveUp = [&] { port.set(start, err); t.offset = start; return t; };

    report(L"Conferindo a estabilidade no clock atual", 0);
    R r = probe(start, quick);
    if (r == R::Stop) return giveUp();
    if (r == R::Bad) {
        t.message = L"A placa já apresenta falhas no clock atual (" + reason + L"). Remova outros overclocks e confira a temperatura.";
        return giveUp();
    }
    int good = start;
    float total = std::max(1.0f, (float)(lim.cap - start) / lim.step + 4);
    for (int off = start + lim.step; off <= lim.cap && !t.hot; off += lim.step) {
        report(fmt(L"Testando %+d MHz", off), (float)t.points.size() / total);
        r = probe(off, quick);
        if (r == R::Stop) return giveUp();
        if (r == R::Bad) { t.limit = off; t.message = fmt(L"Limite em %+d MHz: ", off) + reason + L"."; break; }
        good = off;
    }
    // Recuo: só para quando um teste mais longo passa sem erros.
    int cand = t.limit ? std::max(start, good - lim.margin) : good;
    while (cand > start) {
        if (t.hot) break;
        report(fmt(L"Confirmando %+d MHz em teste longo", cand), 0.9f);
        r = probe(cand, confirm);
        if (r == R::Stop) return giveUp();
        if (r == R::Ok) break;
        t.limit = t.limit ? std::min(t.limit, cand) : cand;
        cand = std::max(start, cand - lim.step);
    }
    // Interrompido por calor, o último ponto não teve confirmação longa: recua a margem.
    if (t.hot) cand = std::max(start, good - lim.margin);
    t.offset = cand;
    t.ok = true;
    if (t.message.empty()) t.message = fmt(L"Sem erros até o teto seguro de %+d MHz.", lim.cap);
    port.set(start, err);
    report(L"Concluído", 1);
    return t;
}

// ---------- CPU ----------
namespace {
bool hasAvx2() {
    int r[4];
    __cpuidex(r, 1, 0);
    bool fma = r[2] >> 12 & 1, osx = r[2] >> 27 & 1;
    __cpuidex(r, 7, 0);
    return fma && osx && (r[1] >> 5 & 1) && (_xgetbv(0) & 6) == 6;
}

uint64_t cpuBlock(double* a, size_t n, uint64_t seed, bool avx) {
    uint64_t h = seed * 0x9E3779B97F4A7C15ull + 1;
    for (size_t i = 0; i < n; i++) { h ^= h << 13; h ^= h >> 7; h ^= h << 17; a[i] = 1.0 + (double)(h >> 12) / 4503599627370496.0; }
    const double m = 0.61803398874989, c = 0.7320508075688;
    if (avx) {
        __m256d M = _mm256_set1_pd(m), C = _mm256_set1_pd(c);
        for (int rep = 0; rep < 24; rep++)
            for (size_t i = 0; i + 16 <= n; i += 16) {
                __m256d x = _mm256_loadu_pd(a + i), y = _mm256_loadu_pd(a + i + 4), z = _mm256_loadu_pd(a + i + 8), w = _mm256_loadu_pd(a + i + 12);
                for (int k = 0; k < 4; k++) {
                    x = _mm256_fmadd_pd(x, M, C); y = _mm256_fmadd_pd(y, M, C); z = _mm256_fmadd_pd(z, M, x); w = _mm256_fmadd_pd(w, M, y);
                    z = _mm256_mul_pd(z, M); w = _mm256_mul_pd(w, M);
                }
                _mm256_storeu_pd(a + i, y); _mm256_storeu_pd(a + i + 4, z); _mm256_storeu_pd(a + i + 8, w); _mm256_storeu_pd(a + i + 12, x);
            }
        _mm256_zeroupper();
    } else {
        for (int rep = 0; rep < 24; rep++) for (size_t i = 0; i < n; i++) a[i] = a[i] * m + c;
    }
    for (size_t i = 0; i < n; i++) {
        uint64_t b;
        memcpy(&b, a + i, 8);
        h = _rotl64(h ^ b, 27) * 0x3C79AC492BA7B653ull + 0x1C69B3F74AC4AE35ull;
    }
    return h;
}

struct Core { DWORD_PTR mask; WORD group; };
std::vector<Core> physicalCores() {
    DWORD n = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &n);
    Bytes b(n);
    std::vector<Core> r;
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore, (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*)b.data(), &n)) return r;
    for (DWORD o = 0; o < n;) {
        auto* p = (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*)(b.data() + o);
        r.push_back({p->Processor.GroupMask[0].Mask, p->Processor.GroupMask[0].Group});
        o += p->Size;
    }
    return r;
}
}  // namespace

Stress stressCpu(double seconds, std::vector<int>& errors, std::vector<float>& scores, const std::function<void(float, const std::wstring&)>& progress) {
    Stress r;
    auto cores = physicalCores();
    errors.assign(cores.size(), 0);
    scores.assign(cores.size(), 0);
    bool avx = hasAvx2();
    // Do L1 à fatia de L3, para exercitar caches e controladores além das unidades de cálculo.
    const size_t sizes[] = {2048, 24576, 262144};
    // Referência por maioria, calculada antes da carga.
    std::vector<uint64_t> ref;
    std::vector<double> buf(sizes[2]);
    for (size_t s : sizes) {
        uint64_t a = cpuBlock(buf.data(), s, s, avx), b = cpuBlock(buf.data(), s, s, avx), c = cpuBlock(buf.data(), s, s, avx);
        ref.push_back(a == b || a == c ? a : b);
    }
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> total{0};
    auto worker = [&](size_t ci, DWORD_PTR mask, bool measure) {
        GROUP_AFFINITY ga{mask, cores[ci].group};
        SetThreadGroupAffinity(GetCurrentThread(), &ga, nullptr);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        std::vector<double> a(sizes[2]);
        double t0 = nowSeconds(), pts = 0;
        for (int i = 0; !stop; i++) {
            int k = i % 8 < 5 ? 0 : i % 8 < 7 ? 1 : 2;
            uint64_t h = cpuBlock(a.data(), sizes[k], sizes[k], avx);
            if (g_fault && ci == 0 && i == 3) h ^= 1;
            if (h != ref[k]) { InterlockedIncrement((LONG*)&errors[ci]); total++; }
            pts += sizes[k];
        }
        if (measure) scores[ci] = (float)(pts / (nowSeconds() - t0) / 1e6);
    };
    auto runFor = [&](double secs, float p0, float p1, const std::wstring& label) {
        double t0 = nowSeconds();
        while (nowSeconds() - t0 < secs && !g_cancel && !r.hot) {
            Sensors s = sensorsNow();
            if (s.cpuTemp >= 95) { r.hot = true; r.note = fmt(L"CPU a %d °C", s.cpuTemp); }
            if (progress) progress(p0 + (p1 - p0) * (float)((nowSeconds() - t0) / secs), label);
            Sleep(100);
        }
        stop = true;
    };
    // Etapa 1: todos os núcleos. Revela limites de energia, temperatura e tensão sob carga.
    {
        std::vector<std::thread> th;
        for (size_t c = 0; c < cores.size(); c++)
            for (DWORD_PTR m = cores[c].mask; m; m &= m - 1) th.emplace_back(worker, c, m & (0 - m), false);
        runFor(seconds * 0.6, 0, 0.6f, L"Todos os núcleos em carga máxima");
        for (auto& t : th) t.join();
    }
    // Etapa 2: um núcleo por vez, em clock de boost. É onde o Curve Optimizer costuma falhar.
    for (size_t c = 0; c < cores.size() && !g_cancel && !r.hot; c++) {
        stop = false;
        std::thread t(worker, c, cores[c].mask & (0 - cores[c].mask), true);
        runFor(seconds * 0.4 / cores.size(), 0.6f + 0.4f * c / cores.size(), 0.6f + 0.4f * (c + 1) / cores.size(), fmt(L"Núcleo %zu em boost", c));
        t.join();
    }
    r.errors = total;
    r.cancelled = g_cancel;
    r.score = std::accumulate(scores.begin(), scores.end(), 0.0f);
    return r;
}

Stress stressRam(double seconds, uint64_t bytes, const std::function<void(float, const std::wstring&)>& progress, double* latencyNs) {
    Stress r;
    bytes &= ~(uint64_t)0xFFFFFF;
    auto* mem = (uint64_t*)VirtualAlloc(nullptr, (SIZE_T)bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!mem) { r.failed = true; r.note = L"memória livre insuficiente"; return r; }
    const size_t words = (size_t)(bytes / 8);
    const unsigned nt = std::max(1u, std::thread::hardware_concurrency() / 2);
    std::atomic<uint64_t> errs{0};
    std::atomic<uint64_t> readBytes{0};
    double t0 = nowSeconds(), readTime = 0;
    auto val = [](size_t i, uint64_t s) { uint64_t x = (i ^ s) * 0x9E3779B97F4A7C15ull; return x ^ (x >> 29); };
    auto parallel = [&](auto fn) {
        std::vector<std::thread> th;
        for (unsigned k = 0; k < nt; k++)
            th.emplace_back([&, k] {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                size_t a = words / nt * k & ~(size_t)7, b = k + 1 == nt ? words : words / nt * (k + 1) & ~(size_t)7;
                const size_t blk = 1 << 17;
                for (size_t i = a; i < b && !g_cancel; i += blk) fn(i, std::min(b, i + blk));
            });
        for (auto& t : th) t.join();
    };
    // Escrita sem cache (streaming) para que o padrão chegue de fato aos módulos.
    for (int pass = 0; !g_cancel && !errs; pass++) {
        double el = nowSeconds() - t0;
        if (pass && el >= seconds) break;
        uint64_t seed = pass * 0x632BE59BD9B4E019ull + 1, inv = 0;
        for (int phase = 0; phase < 2 && !g_cancel && !errs; phase++) {
            if (progress) progress((float)std::min(1.0, (nowSeconds() - t0) / seconds), fmt(L"Passagem %d, %s", pass + 1, phase ? L"padrão invertido" : L"padrão direto"));
            parallel([&](size_t a, size_t b) { for (size_t i = a; i < b; i++) _mm_stream_si64((long long*)mem + i, (long long)(val(i, seed) ^ inv)); _mm_sfence(); });
            if (g_fault) mem[words / 2] ^= 8;
            double v0 = nowSeconds();
            parallel([&](size_t a, size_t b) {
                uint64_t bad = 0;
                for (size_t i = a; i < b; i++) bad += mem[i] != (val(i, seed) ^ inv);
                if (bad) errs += bad;
                readBytes += (b - a) * 8;
            });
            readTime += nowSeconds() - v0;
            inv = ~0ull;
        }
    }
    r.errors = errs;
    r.cancelled = g_cancel;
    if (readTime > 0) r.score = (float)(readBytes / readTime / 1e9);
    if (latencyNs && !g_cancel) {
        // Percurso aleatório por linhas de cache em área maior que qualquer L3.
        size_t lines = std::min<size_t>(words / 8, (256u << 20) / 64);
        std::vector<uint32_t> ord(lines);
        std::iota(ord.begin(), ord.end(), 0);
        std::mt19937 rng(7);
        std::shuffle(ord.begin(), ord.end(), rng);
        for (size_t i = 0; i < lines; i++) mem[(size_t)ord[i] * 8] = (uint64_t)ord[(i + 1) % lines] * 8;
        uint64_t p = 0;
        const int hops = 4000000;
        double l0 = nowSeconds();
        for (int i = 0; i < hops; i++) p = mem[p];
        *latencyNs = (nowSeconds() - l0) * 1e9 / hops + (p == ~0ull ? 1 : 0);
    }
    VirtualFree(mem, 0, MEM_RELEASE);
    return r;
}

// ---------- orquestração ----------
namespace {
std::wstring journal() { return g_dataDir + L"\\overclock-em-teste.dat"; }
std::wstring clocksFile() { return g_dataDir + L"\\clocks.dat"; }
std::wstring historyFile() { return g_dataDir + L"\\laboratorio.tsv"; }

void record(const std::wstring& test, const std::wstring& config, const std::wstring& result) {
    std::string raw;
    readFile(historyFile(), raw);
    std::wstring clean = result;
    std::replace(clean.begin(), clean.end(), L'\t', L' ');
    raw += toUtf8(timestamp() + L"\t" + test + L"\t" + config + L"\t" + clean + L"\n");
    writeFileAtomic(historyFile(), raw);
}

void step(const std::wstring& s, float p) { std::lock_guard l(g_mx); g_state.step = s; g_state.progress = p; }
void finish(int sev, const std::wstring& v) { std::lock_guard l(g_mx); g_state.severity = sev; g_state.verdict = v; }

void runGpuTune() {
    nv::Offset co, mo;
    // O teste de erros roda na placa mais rápida; o clock alterado tem de ser o dela.
    auto& g = systemInfo().gpus;
    if (g.empty() || g[0].vendor != 0x10DE || !nv::getOffset(nv::Clock::Core, co) || !nv::getOffset(nv::Clock::Memory, mo))
        return finish(2, L"A busca automática exige placa NVIDIA com driver recente. Use \"Testar estabilidade\" depois de ajustar pelo programa da sua placa.");
    auto port = [&](nv::Clock c, float p0, float p1) {
        TunePort p;
        p.set = [=](int mhz, std::wstring& err) {
            // Diário gravado antes de cada passo: se o PC travar, sabemos em que ponto foi.
            if (!writeFileAtomic(journal(), toUtf8(fmt(L"%d\t%d\t%d\t%d", (int)c, mhz, co.current, mo.current)))) { err = L"falha ao gravar o diário de segurança"; return false; }
            bool ok = nv::setOffset(c, mhz, &err);
            Sleep(400);
            return ok;
        };
        p.stress = [=](double s) {
            Stress r = c == nv::Clock::Core ? stressGpuCore(s) : stressVram(s, 6ull << 30);
            if (r.lost) Sleep(4000);  // tempo para o driver voltar
            return r;
        };
        p.progress = [=](const std::wstring& s, float f, const std::vector<Point>& pts) {
            step((c == nv::Clock::Core ? L"GPU: " : L"VRAM: ") + s, p0 + (p1 - p0) * f);
            std::lock_guard l(g_mx);
            (c == nv::Clock::Core ? g_state.core : g_state.mem) = pts;
        };
        return p;
    };
    auto restore = [&] { nv::setOffset(nv::Clock::Core, co.current); nv::setOffset(nv::Clock::Memory, mo.current); DeleteFileW(journal().c_str()); };
    TuneResult c = tune(co.current, {15, std::min(co.max, std::max(co.current, 225)), 15}, false, port(nv::Clock::Core, 0, 0.45f));
    { std::lock_guard l(g_mx); g_state.core = c.points; }
    if (!c.ok) { restore(); return finish(c.cancelled ? 2 : 3, c.message + L" Os clocks originais foram restaurados."); }
    TuneResult m = tune(mo.current, {100, std::min(mo.max, std::max(mo.current, 1000)), 100}, true, port(nv::Clock::Memory, 0.45f, 0.9f));
    { std::lock_guard l(g_mx); g_state.mem = m.points; }
    if (!m.ok) { restore(); return finish(m.cancelled ? 2 : 3, m.message + L" Os clocks originais foram restaurados."); }
    // Cada limite foi achado isoladamente; juntos competem pela mesma energia.
    int core = c.offset, mem = m.offset;
    bool ok = false;
    for (int i = 0; i < 4 && !ok && (core > co.current || mem > mo.current); i++) {
        step(fmt(L"Confirmando GPU %+d e VRAM %+d MHz juntas", core, mem), 0.92f);
        std::wstring e;
        writeFileAtomic(journal(), toUtf8(fmt(L"0\t%d\t%d\t%d", core, co.current, mo.current)));
        if (!nv::setOffset(nv::Clock::Core, core, &e) || !nv::setOffset(nv::Clock::Memory, mem, &e)) break;
        Stress a = stressGpuCore(30), b;
        if (a.stable() && !a.cancelled) b = stressVram(20, 6ull << 30);
        if (a.cancelled || b.cancelled) { restore(); return finish(2, L"Busca cancelada. Os clocks originais foram restaurados."); }
        ok = a.stable() && b.stable();
        if (!ok) { core = std::max(co.current, core - 15); mem = std::max(mo.current, mem - 100); if (a.lost || b.lost) Sleep(4000); }
    }
    restore();
    std::wstring res;
    if (!ok) {
        res = L"Não foi encontrada folga confiável acima do clock atual. Os clocks originais foram mantidos.";
        finish(2, res);
    } else {
        writeFileAtomic(clocksFile(), toUtf8(fmt(L"%d\t%d", core, mem)));
        res = fmt(L"Ponto ideal: GPU %+d MHz, VRAM %+d MHz. ", core, mem) + c.message + L" " + m.message;
        finish(1, res + L" Os clocks originais foram restaurados; use \"Aplicar\" para ativar.");
    }
    record(L"GPU e VRAM", systemInfo().gpus.empty() ? L"" : systemInfo().gpus[0].name, res);
}

void runGpuCheck(double minutes) {
    step(L"GPU: conferindo cálculos", 0.05f);
    Stress a = stressGpuCore(minutes * 30), b;
    if (a.stable() && !a.cancelled && !a.hot) { step(L"VRAM: conferindo padrões", 0.55f); b = stressVram(minutes * 30, 12ull << 30); }
    const Stress& bad = a.stable() ? b : a;
    std::wstring res;
    int sev = 1;
    if (a.cancelled || b.cancelled) return finish(2, L"Teste cancelado.");
    if (!bad.stable()) { sev = 3; res = (&bad == &a ? L"GPU instável: " : L"VRAM instável: ") + (bad.note.empty() ? fmt(L"%llu erros", bad.errors) : bad.note) + L". Reduza o clock."; }
    else if (a.hot || b.hot) { sev = 2; res = L"Interrompido por temperatura (" + (a.hot ? a.note : b.note) + L"). Nenhum erro até então."; }
    else res = fmt(L"Sem erros. GPU %.0f Mcálculos/s, VRAM %.0f GB/s.", a.score, b.score);
    finish(sev, res);
    record(L"GPU e VRAM", L"Clock atual", res);
}

void runCpu(double minutes) {
    std::vector<int> e;
    std::vector<float> s;
    Stress r = stressCpu(minutes * 60, e, s, [](float p, const std::wstring& t) { step(L"CPU: " + t, p); });
    { std::lock_guard l(g_mx); g_state.coreErrors = e; g_state.coreScore = s; }
    if (r.cancelled) return finish(2, L"Teste cancelado.");
    std::wstring res, bad;
    for (size_t i = 0; i < e.size(); i++) if (e[i]) bad += (bad.empty() ? L"" : L", ") + std::to_wstring(i);
    int sev = 1;
    if (r.errors) { sev = 3; res = fmt(L"CPU instável: %llu erros no(s) núcleo(s) ", r.errors) + bad + L". Na BIOS, recue um passo o PBO, o Curve Optimizer ou o multiplicador."; }
    else if (r.hot) { sev = 2; res = L"Interrompido por temperatura (" + r.note + L"). Melhore a refrigeração antes de buscar mais clock."; }
    else res = fmt(L"Sem erros. Desempenho somado dos núcleos: %.0f pontos.", r.score);
    finish(sev, res);
    record(L"CPU", systemInfo().cpu, res);
}

void runRam(double minutes) {
    MEMORYSTATUSEX m{sizeof m};
    GlobalMemoryStatusEx(&m);
    double lat = 0;
    Stress r = stressRam(minutes * 60, m.ullAvailPhys * 7 / 10, [](float p, const std::wstring& t) { step(L"RAM: " + t, p); }, &lat);
    if (r.cancelled) return finish(2, L"Teste cancelado.");
    if (r.failed) return finish(3, L"O teste não pôde ser executado: " + r.note);
    auto& si = systemInfo();
    std::wstring cfg = si.ram.empty() ? L"" : si.ramType + fmt(L" %u MT/s", si.ram[0].configured), res;
    if (r.errors) res = fmt(L"RAM instável: %llu erros. Na BIOS, reduza a frequência um passo ou relaxe os tempos.", r.errors);
    else res = fmt(L"Sem erros em %s. Leitura %.1f GB/s, latência %.0f ns.", sizeText(m.ullAvailPhys * 7 / 10).c_str(), r.score, lat);
    finish(r.errors ? 3 : 1, res);
    record(L"RAM", cfg, res);
}
}  // namespace

void labStart(Test t, double minutes) {
    {
        std::lock_guard l(g_mx);
        if (g_state.running) return;
        g_state = {};
        g_state.running = true;
        g_state.test = t;
    }
    if (g_thread.joinable()) g_thread.join();
    g_cancel = false;
    g_thread = std::thread([=] {
        SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
        switch (t) {
            case Test::Gpu: runGpuTune(); break;
            case Test::GpuCheck: runGpuCheck(minutes); break;
            case Test::Cpu: runCpu(minutes); break;
            case Test::Ram: runRam(minutes); break;
        }
        std::lock_guard l(g_mx);
        g_state.running = false;
        g_state.progress = 1;
    });
}
void labCancel() { g_cancel = true; }
void labJoin() { g_cancel = true; if (g_thread.joinable()) g_thread.join(); }
LabState labState() { std::lock_guard l(g_mx); return g_state; }

std::vector<LabRecord> labHistory() {
    std::vector<LabRecord> r;
    std::string raw;
    readFile(historyFile(), raw);
    for (auto& l : split(fromUtf8(raw), L'\n')) {
        auto f = split(l, L'\t');
        if (f.size() == 4) r.push_back({f[0], f[1], f[2], f[3]});
    }
    std::reverse(r.begin(), r.end());
    return r;
}

bool labSavedClocks(int& core, int& mem) {
    std::string raw;
    if (!isTrustedFile(clocksFile()) || !readFile(clocksFile(), raw)) return false;
    auto f = split(fromUtf8(raw), L'\t');
    if (f.size() != 2) return false;
    core = std::clamp(_wtoi(f[0].c_str()), -1000, 225);
    mem = std::clamp(_wtoi(f[1].c_str()), -2000, 1000);
    return true;
}

bool labApplyClocks(int core, int mem, std::wstring& err) {
    nv::Offset c, m;
    if (!nv::getOffset(nv::Clock::Core, c) || !nv::getOffset(nv::Clock::Memory, m)) { err = L"placa sem suporte"; return false; }
    if (!rememberOriginal({L"gpuoc", L"Clocks da GPU", std::to_wstring(c.current), std::to_wstring(m.current)})) { err = L"falha ao gravar o backup"; return false; }
    if (nv::setOffset(nv::Clock::Core, core, &err) && nv::setOffset(nv::Clock::Memory, mem, &err)) return true;
    revertTweak(L"Clocks da GPU");
    return false;
}

std::wstring labRecover() {
    std::string raw;
    if (GetFileAttributesW(journal().c_str()) == INVALID_FILE_ATTRIBUTES) return {};
    bool ok = isTrustedFile(journal()) && readFile(journal(), raw);
    DeleteFileW(journal().c_str());
    auto f = split(fromUtf8(raw), L'\t');
    if (!ok || f.size() != 4) return {};
    int kind = _wtoi(f[0].c_str()), mhz = _wtoi(f[1].c_str());
    // Após reiniciar o PC o driver já voltou ao padrão; só desfaz se o valor testado ainda estiver ativo.
    nv::Offset c, m;
    if (nv::getOffset(nv::Clock::Core, c) && nv::getOffset(nv::Clock::Memory, m) && (kind == 0 ? c.current : m.current) == mhz) {
        nv::setOffset(nv::Clock::Core, _wtoi(f[2].c_str()));
        nv::setOffset(nv::Clock::Memory, _wtoi(f[3].c_str()));
    }
    std::wstring s = fmt(L"O último teste foi interrompido em %s %+d MHz. ", kind == 0 ? L"GPU" : L"VRAM", mhz) + L"Se o PC travou, esse é o limite. Os clocks originais estão ativos.";
    record(L"GPU e VRAM", L"Busca interrompida", s);
    return s;
}

}  // namespace vf
