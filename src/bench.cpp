#include "bench.h"
#include "fps.h"
#include "overlay.h"
#include "scene.h"
#include "tweaks.h"
#include "sensors.h"
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <numeric>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace vf {
namespace {

struct Preset { int w, h; float ssaa; int shadow; SceneLoad quality; };
// A cena de GPU usa superamostragem; a combinada roda na resolução anunciada, como um jogo.
const Preset kPresets[] = {{1280, 720, 1, 2048, {260, 60, 1, false, 8, 32, 16}}, {1920, 1080, 1.5f, 4096, {260, 60, 1, false, 16, 64, 40}}, {2560, 1440, 1.5f, 4096, {260, 60, 1, false, 16, 64, 40}}};
const wchar_t* const kSceneNames[] = {L"Placa de vídeo", L"Processador", L"Jogo completo"};
const double kWarm = .8;
// Limite por resolução: trechos curtos em pontos espalhados da cena contínua.
const int kSpots = 3;
const double kSpotWarm = .25, kSpot = .45, kSweep = kSpots * (kSpotWarm + kSpot);
// Logo depois de mudar os ajustes ou de ligar o PC, serviços e disco ainda trabalham e tiram FPS do teste.
const double kSettle = 90, kBoot = 180;
const int kCalm = 10;  // uso da CPU por outros programas, em %, que não atrapalha
const float kGameFrom = 360;
// Limites do teste de Resistência. Abaixo deles o próprio hardware já reduz o clock, que é o que se quer medir.
const int kGpuHot = 90, kCpuHot = 100;

std::mutex g_mx;
BenchState g_state;
std::vector<BenchResult> g_history;
bool g_loaded = false;
std::thread g_thread;
std::atomic<bool> g_cancel{false};
std::wstring path() { return g_dataDir + L"\\benchmarks.tsv"; }

bool saveHistory(const std::vector<BenchResult>& h) {
    std::wstring s;
    for (auto& r : h) s += benchLine(r) + L"\n";
    return writeFileAtomic(path(), toUtf8(s));
}

void loadHistory() {
    if (g_loaded) return;
    g_loaded = true;
    std::string raw;
    if (!readFile(path(), raw)) return;
    for (auto& l : split(fromUtf8(raw), L'\n')) {
        BenchResult r;
        if (parseBenchLine(l, r)) g_history.push_back(r);
    }
}

LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if ((m == WM_KEYDOWN && w == VK_ESCAPE) || m == WM_CLOSE) { g_cancel = true; return 0; }
    // Fora do primeiro plano o Windows reduz a prioridade e o resultado perderia o sentido.
    if (m == WM_ACTIVATE && LOWORD(w) == WA_INACTIVE) g_cancel = true;
    if (m == WM_SETCURSOR) { SetCursor(nullptr); return TRUE; }
    return DefWindowProcW(h, m, w, l);
}

// Uso da CPU por outros programas entre duas chamadas, em % do total.
class OthersLoad {
public:
    int next() {
        auto n = [](const FILETIME& f) { return (uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime; };
        FILETIME i, k, u, a, b, mk, mu;
        if (!GetSystemTimes(&i, &k, &u) || !GetProcessTimes(GetCurrentProcess(), &a, &b, &mk, &mu)) return 0;
        const uint64_t all = n(k) + n(u), busy = all - n(i), own = n(mk) + n(mu);  // o tempo do kernel já inclui o ocioso
        const double span = (double)(all - all0), used = (double)(busy - busy0) - (double)(own - own0);
        all0 = all; busy0 = busy; own0 = own;
        return span > 0 ? (int)std::lround(std::clamp(100 * used / span, 0., 100.)) : 0;
    }
private:
    uint64_t all0 = 0, busy0 = 0, own0 = 0;
};

// Fora do primeiro plano o Windows compõe a janela por um caminho ~10% mais lento e irregular.
bool bringToFront(HWND w) {
    for (int i = 0; i < 20; i++) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        HWND fg = GetForegroundWindow();
        if (fg == w) return true;
        // O Windows só cede o foco a quem compartilha a fila de entrada da janela atual.
        DWORD other = fg ? GetWindowThreadProcessId(fg, nullptr) : 0, me = GetCurrentThreadId();
        bool joined = other && other != me && AttachThreadInput(me, other, TRUE);
        BringWindowToTop(w);
        SetForegroundWindow(w);
        if (joined) AttachThreadInput(me, other, FALSE);
        Sleep(50);
    }
    return GetForegroundWindow() == w;
}

// Contadores ao vivo. O texto é preparado em outra thread; a do teste só anota a duração do
// quadro, sem travas, e envia a imagem pronta à GPU quatro vezes por segundo.
class Hud {
public:
    explicit Hud(float dpi) : th([this, dpi] { loop(dpi); }) {}
    ~Hud() { stop = true; th.join(); }
    void frame(float ms) { size_t n = count.load(std::memory_order_relaxed); ring[n % N].store(ms, std::memory_order_relaxed); count.store(n + 1, std::memory_order_release); }
    void newScene() { first = count.load(); }
    // Sem quadros sendo medidos (testes de CPU, RAM e disco) o painel mostra só os sensores.
    void sensorsOnly() { idle = true; }
    bool take(std::vector<uint32_t>& out, int& w, int& h) {
        if (!fresh.load(std::memory_order_acquire)) return false;
        std::unique_lock l(mx, std::try_to_lock);
        if (!l) return false;
        out.swap(px); w = pw; h = ph;
        fresh = false;
        return true;
    }
private:
    static constexpr size_t N = 1 << 15;
    std::array<std::atomic<float>, N> ring{};
    std::atomic<size_t> count{0}, first{0};
    std::atomic<bool> stop{false}, fresh{false}, idle{false};
    std::mutex mx;
    std::vector<uint32_t> px;
    int pw = 0, ph = 0;
    std::thread th;
    void loop(float dpi) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        OverlayImage img;
        OverlayConfig c = overlayConfig();
        c.fps = true;
        std::vector<uint32_t> buf;
        FpsStats shown;
        while (!stop) {
            if (idle) { c.fps = c.low1 = c.low01 = c.drops = c.graph = false; c.gpuLoad = c.cpuLoad = true; }
            size_t b = count.load(std::memory_order_acquire), a = std::max(first.load(), b > N / 2 ? b - N / 2 : 0);
            std::vector<float> ms;
            for (size_t i = a; i < b; i++) ms.push_back(ring[i % N].load(std::memory_order_relaxed));
            // Na troca de cena ainda não há quadros: mantém os últimos números em vez de piscar "--".
            if (FpsStats now = statsFrom(ms); now.valid) shown = std::move(now);
            int w = 0, h = 0;
            if ((shown.valid || idle) && img.render(c, shown, sensorsNow(), dpi, buf, w, h)) {
                std::lock_guard l(mx);
                px.swap(buf); pw = w; ph = h;
                fresh = true;
            }
            for (int i = 0; i < 5 && !stop; i++) Sleep(50);
        }
    }
};

// Legenda do teste, com fundo escuro, como imagem BGRA pré-multiplicada.
void caption(const std::wstring& title, const std::wstring& sub, float k, std::vector<uint32_t>& px, int& w, int& h) {
    w = (int)(620 * k); h = (int)(74 * k);
    BITMAPINFO bi{{sizeof(BITMAPINFOHEADER), w, -h, 1, 32}};
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    px.assign((size_t)w * h, 0);
    if (bmp) {
        HGDIOBJ old = SelectObject(dc, bmp);
        SetBkMode(dc, TRANSPARENT);
        auto line = [&](const std::wstring& s, int top, int bottom, int size, int weight, COLORREF col) {
            HFONT f = CreateFontW(-(int)(size * k), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Bahnschrift");
            HGDIOBJ of = SelectObject(dc, f);
            RECT r{0, (int)(top * k), w, (int)(bottom * k)};
            SetTextColor(dc, col);
            DrawTextW(dc, s.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            SelectObject(dc, of);
            DeleteObject(f);
        };
        line(title, 8, 42, 24, FW_BOLD, RGB(0xC8, 0xFF, 0x3D));
        line(sub, 42, 68, 15, FW_NORMAL, RGB(0xE9, 0xED, 0xF7));
        GdiFlush();
        for (size_t i = 0; i < px.size(); i++) {
            uint32_t c = ((uint32_t*)bits)[i] & 0xFFFFFF, a = std::max({c & 255, c >> 8 & 255, c >> 16 & 255});
            px[i] = c | std::max(a, 185u) << 24;
        }
        SelectObject(dc, old);
        DeleteObject(bmp);
    }
    DeleteDC(dc);
}

// Mede trechos seguidos de uma cena: a média (part = 1) ou só os quadros mais lentos.
std::vector<float> slices(const std::vector<std::pair<double, float>>& t, double length, double each, float part) {
    std::vector<std::vector<float>> v((size_t)std::max(1., std::round(length / each)));
    for (auto& [at, ms] : t) v[std::min(v.size() - 1, (size_t)(at / each))].push_back(ms);
    std::vector<float> out;
    for (auto& s : v) if (!s.empty()) out.push_back(part < 1 ? lowFps(s, part) : (float)(1000. * s.size() / std::accumulate(s.begin(), s.end(), 0.)));
    return out;
}

#define HR(x) if (FAILED(hr = (x))) { err = fmt(L"Direct3D: falha 0x%08X em " L#x, hr).substr(0, 160); return false; }

bool run(const BenchOptions& opt, const std::vector<TestDisk>& disks, BenchResult& res, std::wstring& err) {
    const Preset& p = kPresets[res.preset];
    const double secs = opt.secs;
    const bool lasting = opt.pace == Pace::Endurance;
    int rounds[PartCount], maxRounds = 0;
    for (int i = 0; i < PartCount; i++) {
        res.rounds[i] = rounds[i] = willTest(opt, i, disks.size()) ? plannedRounds(opt, i) : 0;
        if (i <= PartGame) maxRounds = std::max(maxRounds, rounds[i]);
    }
    if (lasting) res.minutes = opt.minutes;
    HRESULT hr;
    WNDCLASSW wc{};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"GameTuneBench";
    RegisterClassW(&wc);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
    const int W = mi.rcMonitor.right - mi.rcMonitor.left, H = mi.rcMonitor.bottom - mi.rcMonitor.top;
    const HWND previous = GetForegroundWindow();
    struct Wnd {
        HWND h, before;
        ~Wnd() { if (GetForegroundWindow() == h && before) SetForegroundWindow(before); DestroyWindow(h); }
    } wnd{CreateWindowExW(0, wc.lpszClassName, L"GameTune Benchmark", WS_POPUP | WS_VISIBLE, mi.rcMonitor.left, mi.rcMonitor.top, W, H, nullptr, nullptr, wc.hInstance, nullptr), previous};
    if (!bringToFront(wnd.h)) { err = L"O Windows não trouxe o teste para o primeiro plano, e o resultado não seria confiável. Tente de novo."; return false; }

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGIFactory5> fac;
    ComPtr<IDXGISwapChain1> sc;
    HR(CreateDXGIFactory1(IID_PPV_ARGS(&fac)));
    ComPtr<IDXGIAdapter1> ad = bestAdapter(fac.Get());
    if (!ad) { err = L"Nenhuma placa de vídeo com driver instalado foi encontrada."; return false; }
    DXGI_ADAPTER_DESC1 desc;
    HR(ad->GetDesc1(&desc));
    res.gpu = desc.Description;
    HR(D3D11CreateDevice(ad.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx));
    BOOL tear = FALSE;
    fac->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tear, sizeof tear);
    DXGI_SWAP_CHAIN_DESC1 sd{(UINT)W, (UINT)H, DXGI_FORMAT_R8G8B8A8_UNORM, FALSE, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, 3, DXGI_SCALING_STRETCH, DXGI_SWAP_EFFECT_FLIP_DISCARD, DXGI_ALPHA_MODE_IGNORE, tear ? (UINT)DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0};
    HR(fac->CreateSwapChainForHwnd(dev.Get(), wnd.h, &sd, nullptr, nullptr, &sc));
    fac->MakeWindowAssociation(wnd.h, DXGI_MWA_NO_ALT_ENTER);
    ComPtr<ID3D11Texture2D> back;
    ComPtr<ID3D11RenderTargetView> brtv;
    HR(sc->GetBuffer(0, IID_PPV_ARGS(&back)));
    HR(dev->CreateRenderTargetView(back.Get(), nullptr, &brtv));
    Scene scene;
    if (!scene.init(dev.Get(), ctx.Get(), p.shadow, err)) return false;

    // Painéis: contadores e legenda.
    struct Panel { ComPtr<ID3D11Texture2D> t; ComPtr<ID3D11ShaderResourceView> s; int w = 0, h = 0; } live, label;
    auto setPanel = [&](Panel& q, const std::vector<uint32_t>& px, int w, int h) {
        if (w != q.w || h != q.h) {
            q = {};
            CD3D11_TEXTURE2D_DESC d(DXGI_FORMAT_B8G8R8A8_UNORM, w, h, 1, 1);
            if (FAILED(dev->CreateTexture2D(&d, nullptr, &q.t)) || FAILED(dev->CreateShaderResourceView(q.t.Get(), nullptr, &q.s))) { q = {}; return; }
            q.w = w; q.h = h;
        }
        ctx->UpdateSubresource(q.t.Get(), 0, nullptr, px.data(), w * 4, 0);
    };
    std::vector<uint32_t> px;
    int pw = 0, ph_ = 0;
    const float dpi = GetDpiForWindow(wnd.h) / 96.f;
    const OverlayConfig oc = overlayConfig();
    std::unique_ptr<Hud> hud;
    auto setLabel = [&](const std::wstring& a, const std::wstring& b2) { std::vector<uint32_t> q; int w, h; caption(a, b2, dpi, q, w, h); setPanel(label, q, w, h); };
    auto pump = [&] {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        if (g_cancel) err = L"Teste interrompido.";
        return !g_cancel;
    };
    auto show = [&](float progress, float bright, bool center) -> HRESULT {
        scene.blit(brtv.Get(), W, H, progress, bright);
        if (label.s) scene.panel(label.s.Get(), (W - label.w) / 2.f, center ? (H - label.h) / 2.f : H - label.h - 28 * dpi, (float)label.w, (float)label.h);
        if (hud && hud->take(px, pw, ph_)) setPanel(live, px, pw, ph_);
        if (live.s) {
            float mg = 16 * dpi * oc.scale / 100.f;
            scene.panel(live.s.Get(), oc.corner % 2 ? W - live.w - mg : mg, oc.corner / 2 ? H - live.h - mg : mg, (float)live.w, (float)live.h);
        }
        return S_OK;
    };

    // Rodadas intercaladas: a carga de outro programa atinge uma rodada, não a cena inteira.
    const double total = std::max(1., benchSeconds(opt, disks));
    double elapsed = 0;
    using Track = std::vector<std::pair<double, float>>;  // instante na cena, duração do quadro
    struct Take { Track t; double frames = 0, waited = 0; };
    // Roda uma cena. "waited" é o tempo parado em Present: a CPU já terminou e espera a placa.
    // "part", se houver, recebe a medida de cada trecho de "every" segundos e encerra a cena ao devolver false.
    auto play = [&](Shot shot, const SceneLoad& load, double warmup, double length, Take& out, double every = 0, const std::function<bool(const Take&)>& part = nullptr) {
        if (GetForegroundWindow() != wnd.h) { err = L"Outra janela tomou o primeiro plano. Teste interrompido."; return false; }
        scene.begin(shot, load);
        if (hud) hud->newScene();
        // As cenas longas abrem e fecham escurecendo. Sem limite de quadros nem rasgos na tela no passeio.
        const bool roam = shot >= Shot::Circuit && length > 3;
        const UINT flags = tear && shot != Shot::Tour ? DXGI_PRESENT_ALLOW_TEARING : 0;
        Take piece;
        int pieces = 0;
        double t0 = nowSeconds(), last = t0, now = t0;
        while (now - t0 < warmup + length) {
            if (!pump()) return false;
            scene.simulate((float)(now - t0) + load.skip, (float)(now - last));
            last = now;
            scene.render();
            show((float)((elapsed + now - t0) / total), roam ? (float)std::clamp(std::min((now - t0) / .7, (warmup + length - now + t0) / .4), 0., 1.) : 1.f, false);
            double w0 = nowSeconds();
            HRESULT r = sc->Present(0, flags);
            if (FAILED(r)) { err = fmt(L"O driver de vídeo falhou durante o teste (0x%08X).", r); return false; }
            now = nowSeconds();
            float dt = (float)((now - last) * 1000);
            if (hud) hud->frame(dt);
            if (part && now - t0 > warmup) {
                piece.t.push_back({now, dt}); piece.frames += dt;
                if (now - t0 >= warmup + every * (pieces + 1)) { pieces++; if (!part(piece)) break; piece = {}; }
            }
            if (now - t0 > warmup) { out.t.push_back({now - t0 - warmup, dt}); out.frames += dt; out.waited += (now - w0) * 1000; }
        }
        elapsed += warmup + length;
        if (out.t.size() < 10) { err = L"Poucos quadros medidos. Use uma carga mais leve."; return false; }
        return true;
    };

    // Executa fora da thread do teste, que mantém a tela viva com a legenda e os sensores.
    using Step = std::function<void(const std::wstring&, float)>;
    auto isolated = [&](double length, const std::wstring& sub, const std::function<void(const Step&)>& job) {
        if (hud) hud->sensorsOnly();
        std::mutex mx;
        std::wstring next, shown;
        float frac = 0;
        std::atomic<bool> done{false};
        std::thread th([&] {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            job([&](const std::wstring& s, float f) { std::lock_guard l(mx); next = s; frac = f; });
            CoUninitialize();
            done = true;
        });
        while (!done) {
            pump();
            std::wstring now;
            float f;
            { std::lock_guard l(mx); now = next; f = frac; }
            if (now != shown) { shown = now; setLabel(shown, sub); }
            show((float)((elapsed + length * f) / total), .22f, true);
            sc->Present(1, 0);
            Sleep(80);
        }
        th.join();
        elapsed += length;
        if (g_cancel) err = L"Teste interrompido.";
        return !g_cancel;
    };

    if (!opt.tour) {
        // Uma imagem de fundo para a espera e para os testes sem cena.
        if (!scene.resize(1280, 720, 1, (float)W / H, err)) return false;
        scene.begin(Shot::Flight, p.quality);
        scene.simulate(4, .01f);
        scene.render();
        const double hold = settleSeconds();
        const bool calm = isolated(0, L"Medir com o PC ocupado daria um resultado falso. Esc cancela.", [&](const Step& step) {
            OthersLoad load;
            load.next();
            const double t0 = nowSeconds();
            for (int quiet = 0;;) {
                const double t = nowSeconds() - t0;
                step(t < hold ? fmt(L"O Windows ainda está se ajustando: %d s", (int)std::ceil(hold - t)) : L"Conferindo se o PC está livre", 0);
                Sleep(500);
                if (g_cancel) return;
                res.busy = load.next();
                quiet = res.busy <= kCalm ? quiet + 1 : 0;
                if (t + .5 >= hold && (quiet >= 3 || t > hold + 15)) return;
            }
        });
        if (!calm) return false;
    }
    if (opt.hud) hud = std::make_unique<Hud>(dpi);

    // A cena de CPU usa resolução baixa para que a placa de vídeo nunca seja o limite.
    SceneLoad loads[3] = {p.quality, {5000, 240, 12, true, 4, 8, 4}, p.quality};
    loads[2].agents = 3000; loads[2].cars = 160; loads[2].substeps = 26; loads[2].perObject = true;
    std::vector<Take> runs[3];
    auto fpsOf = [](const Take& t) { return t.frames > 0 ? (float)(1000 * t.t.size() / t.frames) : 0.f; };
    int loadSum[3][2]{}, loadN[3][2]{};
    auto sized = [&](int s) { return scene.resize(s == 1 ? 1280 : p.w, s == 1 ? 720 : p.h, s == 0 ? p.ssaa : s == 1 ? .75f : 1.f, (float)W / H, err); };
    auto note = [&](int s) {
        Sensors q = sensorsNow();
        res.gpuTemp = std::max(res.gpuTemp, q.gpuTemp);
        res.cpuTemp = std::max(res.cpuTemp, q.cpuTemp);
        for (int k = 0; k < 2; k++) if (int v = k ? q.cpuLoad : q.gpuLoad; v >= 0) { loadSum[s][k] += v; loadN[s][k]++; }
    };
    if (opt.tour) {
        SceneLoad city = p.quality;
        city.agents = 420; city.cars = 120;
        if (!sized(0)) return false;
        setLabel(L"Passeio pela cidade", L"Esc encerra quando quiser.");
        Take t;
        return play(Shot::Tour, city, 0, kTourSecs * secs / 3.2, t, 5, [&](const Take&) { label = {}; return true; });
    }
    for (int step = 0; step < maxRounds * 3; step++) {
        const int s = step % 3;
        if (s == PartGame || step / 3 >= rounds[s]) continue;
        if (!sized(s)) return false;
        setLabel(kSceneNames[s], fmt(L"%s. Rodada %d de %d. Esc cancela.", res.gpu.c_str(), step / 3 + 1, rounds[s]));
        if (!play((Shot)s, loads[s], kWarm, secs, runs[s].emplace_back())) return false;
        note(s);
    }
    // O jogo completo é uma cena só, do começo ao fim do tempo. Quando ele passa do circuito, a cena recomeça em voltas iguais.
    SceneLoad game = loads[PartGame];
    game.from = kGameFrom;
    const double gameSecs = rounds[PartGame] * secs;
    const int gameLaps = std::max(1, (int)std::ceil(gameSecs / kCircuitSecs - 1e-6));
    const double lapSecs = gameSecs / gameLaps;
    if (rounds[PartGame]) {
        if (!sized(PartGame)) return false;
        for (int i = 0; i < gameLaps; i++) {
            setLabel(kSceneNames[PartGame], res.gpu + (gameLaps > 1 ? fmt(L". Volta %d de %d. Esc cancela.", i + 1, gameLaps) : L". Esc cancela."));
            if (!play(Shot::Circuit, game, kWarm, lapSecs, runs[PartGame].emplace_back(), secs - 1e-3, [&](const Take&) { note(PartGame); return true; })) return false;
        }
    }
    for (int s = 0; s < 3; s++) { if (loadN[s][0]) res.gpuLoad[s] = loadSum[s][0] / loadN[s][0]; if (loadN[s][1]) res.cpuLoad[s] = loadSum[s][1] / loadN[s][1]; }

    // Limite da placa por resolução: a mesma cena, com o trabalho da CPU reduzido ao mínimo.
    res.caps[0] = {1920, 1080, 0};
    res.caps[1] = {W, H, 0};
    res.caps[2] = {3840, 2160, 0};
    res.nativeCap = 1;
    if (W * H <= 1920 * 1080 || W * H >= 3840 * 2160) { res.nativeCap = W == 1920 && H == 1080 ? 0 : W == 3840 && H == 2160 ? 2 : -1; res.caps[1] = {2560, 1440, 0}; }
    SceneLoad only = game;
    only.substeps = 1; only.perObject = false;
    if (rounds[PartGpu] || rounds[PartGame]) for (auto& c : res.caps) {
        std::wstring ignored;
        if (!scene.resize(c.w, c.h, 1, (float)W / H, ignored)) continue;  // memória de vídeo insuficiente: fica sem medida
        setLabel(fmt(L"Placa de vídeo em %d x %d", c.w, c.h), res.gpu + L". Limite por resolução. Esc cancela.");
        const double span = rounds[PartGame] ? lapSecs : kCircuitSecs;
        double frames = 0, ms = 0;
        for (int i = 0; i < kSpots; i++) {
            only.skip = (float)(kWarm + span * (i + .5) / kSpots - kSpotWarm - kSpot / 2);
            Take t;
            if (!play(Shot::Circuit, only, kSpotWarm, kSpot, t)) return false;
            frames += (double)t.t.size(); ms += t.frames;
        }
        c.fps = (float)(1000 * frames / ms);
    }

    if (lasting) {
        const double length = opt.minutes * 60. * (secs / 3.2);  // nos testes automáticos a volta e o total encolhem juntos
        bool hot = false;
        for (int part : {PartGpu, PartGame, PartCpu, PartRam}) {
            if (!willTest(opt, part, disks.size()) || hot) continue;
            Endure e;
            e.part = part;
            std::vector<std::pair<double, float>> laps;
            int over = 0;
            // Anota a volta; devolve false quando o tempo acabou ou o limite de temperatura foi atingido.
            auto lap = [&](double t, float v) {
                laps.push_back({t, v});
                Sensors q = sensorsNow();
                res.gpuTemp = std::max(res.gpuTemp, q.gpuTemp);
                res.cpuTemp = std::max(res.cpuTemp, q.cpuTemp);
                int temp = part == PartGpu || part == PartGame ? q.gpuTemp : q.cpuTemp;
                if (laps.size() == 1) e.temp0 = temp;
                if (laps.size() <= 2) e.clock0 = q.gpuClock;  // na primeira volta a leitura ainda pode ser a do repouso
                e.tempMax = std::max(e.tempMax, temp);
                e.clock1 = q.gpuClock;
                over = q.gpuTemp >= kGpuHot || q.cpuTemp >= kCpuHot ? over + 1 : 0;
                e.hot = hot = over >= 2;  // duas leituras seguidas, para ignorar picos
                return !hot && t < length;
            };
            auto left = [&](double t) { int s = std::max(0, (int)(length - t)); return s >= 60 ? fmt(L"faltam %d min %02d s", s / 60, s % 60) : fmt(L"faltam %d s", s); };
            const double start = elapsed;
            if (part == PartGpu || part == PartGame) {
                // Um circuito pela cidade, repetido do mesmo ponto.
                if (!sized(part)) return false;
                const int pieces = kCircuitPieces;
                const double around = kCircuitSecs * secs / 3.2;
                SceneLoad load = loads[part];
                if (part == PartGame) load.from = kGameFrom;
                double t0 = nowSeconds(), t = 0;
                bool more = true;
                while (more) {
                    setLabel(kSceneNames[part], L"Resistência, " + left(t) + L". Esc cancela.");
                    Take k;
                    if (!play(Shot::Circuit, load, kWarm * secs / 3.2, around, k, around / pieces - 1e-3, [&](const Take& q) {
                            t = nowSeconds() - t0;
                            more = lap(t, fpsOf(q));
                            setLabel(kSceneNames[part], L"Resistência, " + left(t) + L". Esc cancela.");
                            return more;
                        })) return false;
                }
                levelPieces(laps);
                e.circuit = true;
            } else {
                const std::wstring name = partName(part);
                bool ok = isolated(length, L"Carga contínua, sem gráficos. Esc cancela.", [&](const Step& step) {
                    step(name + L": resistência, " + left(0), 0);
                    endurePart(part == PartRam, g_cancel, [&](double t, float v) { step(name + L": resistência, " + left(t), (float)std::min(1., t / length)); return lap(t, v); });
                });
                if (!ok) return false;
            }
            elapsed = start + length;
            if (laps.empty()) continue;
            summarize(e, laps);
            res.endure.push_back(e);
        }
        if (res.endure.empty()) { err = L"Nada pôde ser medido."; return false; }
        return true;
    }

    if (rounds[PartCpu] || rounds[PartRam] || rounds[PartDisk]) {
        PartsPlan plan{rounds[PartCpu], rounds[PartRam], rounds[PartDisk], opt.skipDisks};
        if (!isolated(total - elapsed, L"Medição isolada, sem gráficos. Esc cancela.", [&](const Step& step) { measureParts(res.parts, plan, g_cancel, step); })) return false;
    }
    if (!maxRounds) return true;

    std::vector<float> all;
    for (int s = 0; s < 3; s++) {
        if (runs[s].empty()) continue;
        std::vector<const Take*> o;
        std::vector<float> fps, low, ms;
        for (auto& t : runs[s]) {
            o.push_back(&t);
            fps.push_back(fpsOf(t));
            std::vector<float> v;
            for (auto& x : t.t) v.push_back(x.second);
            ms.insert(ms.end(), v.begin(), v.end());
            low.push_back(lowFps(std::move(v), 0.01f));
        }
        std::sort(o.begin(), o.end(), [&](auto* a, auto* b) { return fpsOf(*a) < fpsOf(*b); });
        const Take& mid = *o[o.size() / 2];
        res.phase[s] = medianOf(fps, res.phaseNoise[s]);
        res.phaseLow1[s] = medianOf(low, res.phaseNoiseLow[s]);
        res.phaseLow01[s] = lowFps(ms, 0.001f);
        if (s == PartGame) {
            double n = 0, total_ = 0, busy = 0;
            std::vector<std::vector<float>> parts, lows;
            for (auto& t : runs[s]) {
                n += (double)t.t.size(); total_ += t.frames; busy += t.frames - t.waited;
                parts.push_back(slices(t.t, lapSecs, secs / 4, 1));
                lows.push_back(slices(t.t, lapSecs, secs, .01f));
            }
            res.flow = true;
            res.phase[s] = (float)(1000 * n / total_);
            res.phaseLow1[s] = lowFps(ms, .01f);
            res.phaseNoise[s] = flowNoise(parts);
            res.phaseNoiseLow[s] = flowNoise(lows);
            res.cpuFps = (float)(1000 * n / std::max(1e-3, busy));
        }
        res.noise = std::max(res.noise, res.phaseNoise[s]);
        res.noiseLow = std::max(res.noiseLow, res.phaseNoiseLow[s]);
        const int buckets = 60;
        std::vector<double> sum(buckets), cnt(buckets);
        for (auto& [t, d] : mid.t) {
            int i = std::clamp((int)(t / (s == PartGame ? lapSecs : secs) * buckets), 0, buckets - 1);
            sum[i] += d; cnt[i]++;
        }
        float prev = res.phase[s];
        for (int i = 0; i < buckets; i++) { if (cnt[i]) prev = (float)(1000 * cnt[i] / sum[i]); res.series.push_back(prev); }
        all.insert(all.end(), ms.begin(), ms.end());
    }
    res.avg = (float)(1000.0 * all.size() / std::accumulate(all.begin(), all.end(), 0.0));
    res.low1 = lowFps(all, 0.01f);
    res.low01 = lowFps(all, 0.001f);
    res.worstMs = *std::max_element(all.begin(), all.end());
    return true;
}
}  // namespace

const wchar_t* partName(int part) {
    static const wchar_t* n[] = {L"GPU", L"CPU", L"Jogo completo", L"RAM", L"Discos"};
    return n[std::clamp(part, 0, PartCount - 1)];
}
const wchar_t* partUnit(int part) { return part == PartCpu ? L"tarefas/s" : part == PartRam ? L"GB/s" : L"FPS"; }

int plannedRounds(const BenchOptions& o, int part) {
    switch (o.pace) {
        case Pace::Quick: return part == PartDisk ? 1 : 3;
        case Pace::Precise: return part == PartDisk ? 3 : 5;
        case Pace::Custom: return std::clamp(o.custom[part], part == PartDisk ? 1 : kMinRounds, kMaxRounds);
        default: return 0;
    }
}

bool willTest(const BenchOptions& o, int part, size_t disks) {
    if (part == PartDisk && (o.pace == Pace::Endurance || !disks)) return false;
    return o.parts[part];
}

double settleSeconds() { return std::max({0., kSettle - secondsSinceChange(), kBoot - GetTickCount64() / 1000.}); }

double benchSeconds(const BenchOptions& o, const std::vector<TestDisk>& disks) {
    double t = 0;
    if (o.tour) return kTourSecs * o.secs / 3.2;
    for (int i = 0; i < PartCount; i++) {
        if (!willTest(o, i, disks.size())) continue;
        const int n = plannedRounds(o, i);
        if (o.pace == Pace::Endurance) { t += o.minutes * 60. * (o.secs / 3.2); continue; }
        if (i < PartGame) t += n * (kWarm + o.secs);
        if (i == PartGame) t += n * o.secs + kWarm * std::max(1., std::ceil(n * o.secs / kCircuitSecs - 1e-6));
        if (i == PartCpu) t += .3 + n * 1.3;
        if (i == PartRam) t += 2 + n * .7;
        if (i == PartDisk) for (auto& d : disks) t += (d.ssd ? 1 : 3) + n * 3;
    }
    if (o.pace != Pace::Endurance && (o.parts[PartGpu] || o.parts[PartGame])) t += 3 * kSweep;
    return t;
}

float flowNoise(const std::vector<std::vector<float>>& laps) {
    double sq = 0, sum = 0;
    size_t n = 0, pairs = 0;
    for (auto& v : laps) for (size_t i = 0; i < v.size(); i++) { sum += v[i]; n++; if (i) { sq += (v[i] - v[i - 1]) * (v[i] - v[i - 1]); pairs++; } }
    return pairs && sum > 0 ? (float)(2 * std::sqrt(sq / (2. * pairs)) / std::sqrt((double)n) / (sum / n) * 100) : 0;
}

void levelPieces(std::vector<std::pair<double, float>>& laps) {
    const size_t full = laps.size() / kCircuitPieces;
    if (!full) return;
    std::vector<float> mean(full);
    for (size_t i = 0; i < full * kCircuitPieces; i++) mean[i / kCircuitPieces] += laps[i].second / kCircuitPieces;
    for (size_t p = 0; p < kCircuitPieces; p++) {
        std::vector<float> share;
        for (size_t l = 0; l < full; l++) if (mean[l] > 0) share.push_back(laps[l * kCircuitPieces + p].second / mean[l]);
        float spread;
        const float k = share.empty() ? 1 : medianOf(share, spread);
        if (k > 0) for (size_t i = p; i < laps.size(); i += kCircuitPieces) laps[i].second /= k;
    }
}

void summarize(Endure& e, const std::vector<std::pair<double, float>>& laps) {
    if (laps.empty()) return;
    const double end = laps.back().first, head = std::min(15., end * .1), tail = std::min(60., end * .2);
    double a = 0, b = 0;
    int na = 0, nb = 0;
    e.laps.clear();
    for (size_t i = 0; i < laps.size(); i++) {
        auto [t, v] = laps[i];
        e.laps.push_back(v);
        if (!i || t <= head) { a += v; na++; }
        if (i + 1 == laps.size() || t > end - tail) { b += v; nb++; }
    }
    e.first = (float)(a / na); e.last = (float)(b / nb); e.secs = (float)end;
}

std::vector<float> phaseSeries(const BenchResult& r, int scene) {
    int at = 0, n = 0;
    for (int s = 0; s < 3; s++) if (r.phase[s] > 0) { if (s < scene) at++; n++; }
    if (r.phase[scene] <= 0 || r.series.empty()) return {};
    size_t per = r.series.size() / n;
    return {r.series.begin() + at * per, r.series.begin() + (at + 1) * per};
}

const BenchResult* pickResult(const std::vector<BenchResult>& h, int part, bool optimized, const BenchOptions& o, wchar_t disk) {
    for (auto r = h.rbegin(); r != h.rend(); ++r) {
        if (r->version < 2 || (r->level > 0) != optimized) continue;
        // Com outra placa, a comparação das cenas recomeça.
        if (part <= PartGame && (r->preset != o.preset || r->gpu != h.back().gpu)) continue;
        if (o.pace == Pace::Endurance) {
            if (r->minutes != o.minutes || std::none_of(r->endure.begin(), r->endure.end(), [&](auto& e) { return e.part == part && (e.circuit || part == PartCpu || part == PartRam); })) continue;
        } else if (!r->rounds[part] || r->rounds[part] != plannedRounds(o, part) || (part == PartGame && !r->flow)) continue;
        if (disk && std::none_of(r->parts.disks.begin(), r->parts.disks.end(), [&](auto& d) { return d.letter == disk; })) continue;
        return &*r;
    }
    return nullptr;
}

// As 16 primeiras colunas são as da versão 1, que não tinha as demais.
std::wstring benchLine(const BenchResult& r) {
    std::wstring s = r.when + L"\t" + r.gpu + fmt(L"\t%d\t%d\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t%.1f\t%.1f\t%d\t%d\t", r.level, r.preset, r.avg, r.low1, r.low01, r.worstMs, r.phase[0], r.phase[1], r.phase[2], r.noise, r.noiseLow, r.gpuTemp, r.cpuTemp);
    for (float f : r.series) s += fmt(L"%.0f,", f);
    if (r.version < 2) return s;
    s += fmt(L"\t%.1f\t%d", r.cpuFps, r.nativeCap);
    for (auto& c : r.caps) s += fmt(L"\t%d\t%d\t%.1f", c.w, c.h, c.fps);
    for (int i = 0; i < 3; i++) s += fmt(L"\t%d\t%d", r.gpuLoad[i], r.cpuLoad[i]);
    s += fmt(L"\t%.0f\t%.0f\t%.1f\t%.1f\t%.1f\t", r.parts.cpu1, r.parts.cpuN, r.parts.ramGBs, r.parts.ramNs, r.parts.noise);
    for (auto& d : r.parts.disks) s += fmt(L"%c:%d:%.0f:%.1f:%.0f;", d.letter, d.ssd, d.seq, d.rnd, d.stream);
    // A partir da versão 1.6: rodadas por componente, medidas por cena e testes de Resistência.
    s += fmt(L"\t%d", r.minutes);
    for (int n : r.rounds) s += fmt(L"\t%d", n);
    for (int i = 0; i < 3; i++) s += fmt(L"\t%.2f\t%.2f\t%.1f\t%.1f", r.phaseLow1[i], r.phaseLow01[i], r.phaseNoise[i], r.phaseNoiseLow[i]);
    s += L"\t";
    for (auto& e : r.endure) {
        s += fmt(L"%d:%.1f:%.1f:%d:%d:%d:%d:%.0f:%d:", e.part, e.first, e.last, e.temp0, e.tempMax, e.clock0, e.clock1, e.secs, e.hot);
        for (float v : e.laps) s += fmt(L"%.1f,", v);
        s += fmt(L":%d;", e.circuit);
    }
    return s + fmt(L"\t%d", r.flow);
}

bool parseBenchLine(const std::wstring& line, BenchResult& r) {
    auto f = split(line, L'\t');
    if (f.size() != 16 && f.size() != 39 && f.size() != 58 && f.size() != 59) return false;
    size_t i = 0;
    auto n = [&] { return (float)_wtof(f[i++].c_str()); };
    auto k = [&] { return _wtoi(f[i++].c_str()); };
    r = {};
    r.version = f.size() == 16 ? 1 : 2;
    r.when = f[i++]; r.gpu = f[i++]; r.level = k(); r.preset = std::clamp(k(), 0, 2);
    r.avg = n(); r.low1 = n(); r.low01 = n(); r.worstMs = n();
    for (float& p : r.phase) p = n();
    r.noise = n(); r.noiseLow = n(); r.gpuTemp = k(); r.cpuTemp = k();
    for (auto& v : split(f[i++], L',')) if (!v.empty()) r.series.push_back((float)_wtof(v.c_str()));
    if (r.version == 1) return true;
    r.cpuFps = n(); r.nativeCap = std::clamp(k(), -1, 2);
    for (auto& c : r.caps) { c.w = k(); c.h = k(); c.fps = n(); }
    for (int q = 0; q < 3; q++) { r.gpuLoad[q] = k(); r.cpuLoad[q] = k(); }
    r.parts.cpu1 = n(); r.parts.cpuN = n(); r.parts.ramGBs = n(); r.parts.ramNs = n(); r.parts.noise = n();
    for (auto& d : split(f[i++], L';')) {
        auto q = split(d, L':');
        if (q.size() == 5 && !q[0].empty()) r.parts.disks.push_back({q[0][0], q[1] == L"1", (float)_wtof(q[2].c_str()), (float)_wtof(q[3].c_str()), (float)_wtof(q[4].c_str())});
    }
    if (f.size() == 39) {  // até a versão 1.5 o teste era único
        const bool full = r.parts.cpu1 > 0;
        const int was[PartCount] = {3, 3, 3, full ? 3 : 0, r.parts.disks.empty() ? 0 : 1};
        std::copy(was, was + PartCount, r.rounds);
        for (float& v : r.phaseNoise) v = r.noise;
        return true;
    }
    r.minutes = k();
    for (int& v : r.rounds) v = k();
    for (int s = 0; s < 3; s++) { r.phaseLow1[s] = n(); r.phaseLow01[s] = n(); r.phaseNoise[s] = n(); r.phaseNoiseLow[s] = n(); }
    for (auto& t : split(f[i], L';')) {
        auto q = split(t, L':');
        if (q.size() != 10 && q.size() != 11) continue;  // a última coluna surgiu na versão 1.8
        auto num = [&](int j) { return _wtoi(q[j].c_str()); };
        Endure e{std::clamp(num(0), 0, PartCount - 1), (float)_wtof(q[1].c_str()), (float)_wtof(q[2].c_str()), num(3), num(4), num(5), num(6), (float)_wtof(q[7].c_str()), num(8) != 0, {}, q.size() == 11 && num(10) != 0};
        for (auto& v : split(q[9], L',')) if (!v.empty()) e.laps.push_back((float)_wtof(v.c_str()));
        r.endure.push_back(e);
    }
    r.flow = f.size() == 59 && _wtoi(f[58].c_str()) != 0;  // coluna criada na versão 2.1
    return true;
}

std::vector<Finding> diagnose(const BenchResult& r, const SystemInfo& s) {
    using enum Severity;
    std::vector<Finding> f;
    if (r.version < 2) return f;
    int at = r.nativeCap >= 0 && r.caps[r.nativeCap].fps > 0 ? r.nativeCap : 0;
    const GpuCap& c = r.caps[at];
    const bool versus = c.fps > 0 && r.cpuFps > 0;  // só a cena "jogo completo" compara CPU e GPU
    if (versus) {
        const std::wstring res = fmt(L"%d x %d", c.w, c.h), nums = fmt(L"Nesta cena, a CPU sustenta %.0f FPS e a GPU, %.0f FPS. ", r.cpuFps, c.fps);
        float ratio = r.cpuFps / c.fps;
        DWORD hz = 0;
        for (auto& m : s.monitors) if ((int)m.w == c.w && (int)m.h == c.h) hz = std::max(hz, m.hz);
        if (hz && std::min(r.cpuFps, c.fps) > hz * 1.05f)
            f.push_back({Good, fmt(L"Sem gargalo de FPS em %s: o limite é o monitor (%lu Hz)", res.c_str(), hz), nums + L"Os dois passam da taxa do monitor. Jogos mais pesados que esta cena podem mudar isso."});
        else if (ratio < .9f)
            f.push_back({Warn, L"Gargalo em " + res + L": processador", nums + fmt(L"A placa de vídeo fica até %.0f%% ociosa. Baixar a qualidade gráfica quase não aumenta o FPS; reduza multidão, tráfego e distância de visão, ou suba a resolução sem perder FPS.", (1 - ratio) * 100)});
        else if (ratio > 1.1f)
            f.push_back({Info, L"Gargalo em " + res + L": placa de vídeo", nums + L"É o normal em jogos. Para mais FPS, use DLSS ou FSR, ou reduza sombras, reflexos e resolução. Trocar o processador traria pouco ganho aqui."});
        else f.push_back({Good, L"CPU e GPU equilibradas em " + res, nums + L"Nenhuma das duas segura a outra de forma relevante."});
    }
    if (r.gpuTemp >= 84) f.push_back({Warn, fmt(L"Placa de vídeo a %d °C", r.gpuTemp), L"Perto do limite em que a placa reduz o clock. Confira poeira, ventoinhas e fluxo de ar."});
    if (r.cpuTemp >= 90) f.push_back({Warn, fmt(L"Processador a %d °C", r.cpuTemp), L"Perto do limite em que o processador reduz o clock. Confira o cooler e a pasta térmica."});
    const PartScores& p = r.parts;
    if (p.ramGBs > 0 && !s.ram.empty() && s.ram[0].configured) {
        // Dois canais de 64 bits é o máximo em PCs comuns; um só módulo usa um canal.
        float top = s.ram[0].configured * 8 * (s.ram.size() > 1 ? 2 : 1) / 1000.f, eff = p.ramGBs / top;
        if (s.ram.size() == 1) f.push_back({Warn, L"Memória limita a CPU: um só módulo", fmt(L"Medido: %.0f GB/s. Um segundo módulo igual pode quase dobrar essa taxa e melhorar o 1%% low.", p.ramGBs)});
        else if (eff < .5f) f.push_back({Warn, L"Memória abaixo do esperado", fmt(L"Medido: %.0f GB/s de %.0f GB/s possíveis. Os módulos podem estar no mesmo canal; confira os slots no manual da placa-mãe.", p.ramGBs, top)});
        else f.push_back({Good, L"Memória com a velocidade esperada", fmt(L"%.0f GB/s de %.0f GB/s teóricos, com resposta em %.0f ns.", p.ramGBs, top, p.ramNs)});
    }
    if (p.ramGBs > 0 && s.ramTotal && s.ramTotal < 15ull << 30) f.push_back({Warn, L"Pouca memória RAM", L"Com menos de 16 GB, jogos atuais usam o disco como memória e engasgam."});
    for (auto& d : p.disks) {
        if (d.seq <= 0) f.push_back({Info, fmt(L"Disco %c: não medido", d.letter), L"O teste não conseguiu gravar o arquivo temporário neste disco."});
        else if (!d.ssd || d.rnd < 12)
            f.push_back({Warn, fmt(L"Disco %c: lento para jogos", d.letter), fmt(L"%.1f MB/s em blocos pequenos. Não reduz o FPS médio, mas causa carregamentos longos e engasgos ao entrar em áreas novas. Prefira instalar jogos em um SSD.", d.rnd)});
        else f.push_back({Good, fmt(L"Disco %c: adequado para jogos", d.letter), fmt(L"%.0f MB/s contínuos e %.0f MB/s em blocos pequenos.", d.seq, d.rnd)});
    }
    if (f.size() > 1) std::stable_sort(f.begin() + versus, f.end(), [](auto& a, auto& b) { return a.sev > b.sev; });
    return f;
}

std::vector<Finding> enduranceFindings(const BenchResult& r) {
    std::vector<Finding> f;
    for (auto& e : r.endure) {
        if (e.first <= 0) continue;
        const float drop = (1 - e.last / e.first) * 100;
        const bool video = e.part == PartGpu || e.part == PartGame;
        const wchar_t* unit = partUnit(e.part);
        std::wstring name = partName(e.part), d = fmt(L"Começou em %.0f %s e terminou em %.0f %s. ", e.first, unit, e.last, unit);
        d += e.tempMax < 0 ? std::wstring(L"A temperatura não pôde ser lida neste PC. ") : fmt(L"%s de %d °C a %d °C. ", video ? L"Placa de vídeo" : L"Processador", e.temp0, e.tempMax);
        if (video && e.clock0 > 0 && e.clock1 > 0) d += fmt(L"Clock da placa: %d MHz no começo e %d MHz no fim. ", e.clock0, e.clock1);
        if (e.hot) f.push_back({Severity::Critical, name + fmt(L": interrompido por temperatura após %.0f s", e.secs), d + L"Confira poeira, ventoinhas, pasta térmica e fluxo de ar antes de repetir."});
        else if (drop >= 5) f.push_back({Severity::Warn, name + fmt(L": perde %.0f%% ao longo do teste", drop), d + L"Se a temperatura subiu junto, melhorar a refrigeração recupera parte disso."});
        else f.push_back({Severity::Good, name + L": desempenho mantido", d});
    }
    return f;
}

const wchar_t* presetName(int p) {
    static const wchar_t* n[] = {L"Leve (720p)", L"Padrão (1080p)", L"Pesada (1440p)"};
    return n[std::clamp(p, 0, 2)];
}

void startBench(const BenchOptions& options) {
    {
        std::lock_guard l(g_mx);
        if (g_state.running) return;
        loadHistory();
        g_state.running = true;
        g_state.message = L"Executando. Pressione Esc para cancelar.";
    }
    if (g_thread.joinable()) g_thread.join();
    g_cancel = false;
    g_thread = std::thread([=] {
        BenchResult r;
        std::wstring err;
        r.level = options.level;
        r.preset = std::clamp(options.preset, 0, 2);
        std::vector<TestDisk> disks;
        for (auto& d : testDisks()) if (options.skipDisks.find(d.letter) == std::wstring::npos) disks.push_back(d);
        bool any = false, ok = false;
        for (int i = 0; i < PartCount; i++) any |= willTest(options, i, disks.size());
        if (!any && !options.tour) err = L"Nenhum componente para testar.";
        else {
            // Sem uso do mouse por vários minutos, a tela não pode apagar no meio do teste.
            SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
            overlaySuspend(true);
            ok = run(options, disks, r, err);
            overlaySuspend(false);
            SetThreadExecutionState(ES_CONTINUOUS);
        }
        const bool hot = std::any_of(r.endure.begin(), r.endure.end(), [](auto& e) { return e.hot; });
        r.when = timestamp();
        std::lock_guard l(g_mx);
        g_state.running = false;
        if (options.tour) { g_state.message = ok || g_cancel ? L"Passeio encerrado." : err; return; }
        bool saved = true;
        if (ok) { g_history.push_back(r); saved = saveHistory(g_history); g_state.completed++; }
        g_state.message = !ok ? err + L" Nenhum resultado foi salvo." : !saved ? L"Concluído, mas não foi possível gravar o resultado em disco. Ele será perdido ao fechar o app." : hot ? L"Encerrado pelo limite de temperatura. O que foi medido até ali está salvo." : r.noise > 10 ? L"Concluído, mas a medição oscilou demais. Feche outros programas e repita." : L"Teste concluído e salvo.";
        if (ok && r.busy > kCalm) g_state.message += fmt(L" Outros programas usavam %d%% da CPU no começo; feche-os e repita para ter certeza.", r.busy);
    });
}
void cancelBench() { g_cancel = true; }
BenchState benchState() { std::lock_guard l(g_mx); return g_state; }
std::vector<BenchResult> benchHistory() { std::lock_guard l(g_mx); loadHistory(); return g_history; }
bool deleteBench(const std::set<std::wstring>& when) {
    std::lock_guard l(g_mx);
    if (g_state.running) return false;
    loadHistory();
    auto left = g_history;
    std::erase_if(left, [&](auto& r) { return when.count(r.when) > 0; });
    if (!saveHistory(left)) return false;
    g_history = std::move(left);
    return true;
}
bool inComparison(const std::vector<BenchResult>& h, const BenchResult& r) {
    BenchOptions o;
    o.preset = r.preset;
    o.pace = r.minutes ? Pace::Endurance : Pace::Custom;
    o.minutes = r.minutes;
    for (int i = 0; i < PartCount; i++) o.custom[i] = r.rounds[i];
    for (int i = 0; i < PartCount; i++) {
        if (i == PartDisk) { for (auto& d : r.parts.disks) if (pickResult(h, i, r.level > 0, o, d.letter) == &r) return true; }
        else if (pickResult(h, i, r.level > 0, o) == &r) return true;
    }
    return false;
}
void joinBench() { g_cancel = true; if (g_thread.joinable()) g_thread.join(); }

}  // namespace vf
