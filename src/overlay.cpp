#include "overlay.h"
#include "fps.h"
#include "sensors.h"
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace vf {
namespace {
std::mutex g_mx;
OverlayConfig g_cfg;
std::wstring g_err;
std::thread g_thread;
HANDLE g_stop = nullptr, g_kick = nullptr;
std::atomic<bool> g_suspended{false}, g_visible{false};

struct Painter {
    HWND wnd = nullptr;
    HDC dc = nullptr;
    HBITMAP bmp = nullptr;
    void* bits = nullptr;
    int bw = 0, bh = 0;
    ComPtr<ID2D1Factory> d2d;
    ComPtr<IDWriteFactory> dw;
    ComPtr<ID2D1DCRenderTarget> rt;
    ComPtr<ID2D1SolidColorBrush> br;

    bool initWindow() {
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"GameTuneOverlay";
        RegisterClassW(&wc);
        // Transparente a cliques e sem foco: nunca interfere na entrada do jogo.
        wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"GameTune Overlay", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, wc.hInstance, nullptr);
        return wnd != nullptr;
    }
    bool init() {
        dc = CreateCompatibleDC(nullptr);
        if (!dc || FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf())) ||
            FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dw.GetAddressOf()))) return false;
        auto pr = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        return SUCCEEDED(d2d->CreateDCRenderTarget(&pr, &rt)) && SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(0), &br));
    }
    ~Painter() { if (bmp) DeleteObject(bmp); if (dc) DeleteDC(dc); if (wnd) DestroyWindow(wnd); }
    void resize(int w, int h) {
        if (w == bw && h == bh) return;
        BITMAPINFO bi{{sizeof(BITMAPINFOHEADER), w, -h, 1, 32}};
        HBITMAP n = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        SelectObject(dc, n);
        if (bmp) DeleteObject(bmp);
        bmp = n; bw = w; bh = h;
    }
    void text(const std::wstring& s, float x, float y, float w, float size, UINT32 rgb, bool right = false, bool bold = false) {
        ComPtr<IDWriteTextFormat> f;
        dw->CreateTextFormat(L"Bahnschrift", nullptr, bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"pt-BR", &f);
        if (!f) return;
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        if (right) f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        br->SetColor(D2D1::ColorF(rgb));
        rt->DrawText(s.c_str(), (UINT32)s.size(), f.Get(), D2D1::RectF(x, y, x + w, y + size * 1.4f), br.Get());
    }
};

constexpr UINT32 VOLT = 0xC8FF3D, TEXT = 0xE9EDF7, DIM = 0x8E9AB8, WARN = 0xFFB454, BAD = 0xFF4D6A, CYAN = 0x4DDCFF;
void paint(Painter& p, const OverlayConfig& c, const FpsStats& f, const Sensors& s, float dpiScale) {
    const float W = 196, pad = 12;
    const std::vector<OverlayRow> rows = overlayRows(c, f, s);
    const UINT32 tones[] = {TEXT, WARN, BAD, DIM};
    float H = pad * 2 + (c.fps ? 42 : 0) + rows.size() * 19 + (c.graph ? 44 : 0);
    float k = c.scale / 100.0f * dpiScale;
    int w = (int)(W * k), h = (int)(H * k);
    p.resize(w, h);
    RECT rc{0, 0, w, h};
    p.rt->BindDC(p.dc, &rc);
    p.rt->BeginDraw();
    p.rt->Clear(D2D1::ColorF(0, 0));
    p.rt->SetTransform(D2D1::Matrix3x2F::Scale(k, k));
    p.rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    p.br->SetColor(D2D1::ColorF(0x070A14, c.opacity / 100.0f));
    p.rt->FillRectangle(D2D1::RectF(0, 0, W, H), p.br.Get());
    p.br->SetColor(D2D1::ColorF(f.dropNow ? BAD : VOLT));
    p.rt->FillRectangle(D2D1::RectF(0, 0, 3, H), p.br.Get());
    float y = pad;
    if (c.fps) {
        p.text(f.valid ? fmt(L"%.0f", f.fps) : L"--", pad, y - 7, 110, 38, VOLT, false, true);
        p.text(L"FPS", W - pad - 80, y - 1, 80, 13, DIM, true);
        p.text(f.valid ? fmt(L"%.1f ms", f.frameMs) : L"sem jogo", W - pad - 80, y + 15, 80, 13, TEXT, true);
        y += 42;
    }
    for (auto& r : rows) {
        p.text(r.name, pad, y, W, 13, r.tone == 2 ? BAD : DIM);
        p.text(r.value, pad, y, W - 2 * pad, 14, tones[r.tone], true);
        y += 19;
    }
    if (c.graph && f.history.size() > 2) {
        float gy = y + 6, gh = 34, gw = W - 2 * pad, top = std::max(20.0f, *std::max_element(f.history.begin(), f.history.end()));
        p.br->SetColor(D2D1::ColorF(CYAN));
        for (size_t i = 1; i < f.history.size(); i++) {
            auto pt = [&](size_t j) { return D2D1::Point2F(pad + gw * j / (f.history.size() - 1), gy + gh - gh * f.history[j] / top); };
            p.rt->DrawLine(pt(i - 1), pt(i), p.br.Get(), 1.2f);
        }
    }
    p.rt->EndDraw();
}

void draw(Painter& p, const OverlayConfig& c, const FpsStats& f, const Sensors& s, const RECT& area) {
    float dpi = GetDpiForWindow(p.wnd) / 96.0f;
    paint(p, c, f, s, dpi);
    int w = p.bw, h = p.bh, m = (int)(16 * dpi * c.scale / 100.0f);
    POINT pos{c.corner % 2 ? area.right - w - m : area.left + m, c.corner / 2 ? area.bottom - h - m : area.top + m}, zero{};
    SIZE sz{w, h};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(p.wnd, nullptr, &pos, &sz, p.dc, &zero, 0, &bf, ULW_ALPHA);
}

void loop() {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Painter p;
    if (!p.initWindow() || !p.init()) { std::lock_guard l(g_mx); g_err = L"não foi possível criar a janela do overlay"; return; }
    bool shown = false, tracing = false;
    HANDLE ev[] = {g_stop, g_kick};
    for (;;) {
        OverlayConfig c;
        { std::lock_guard l(g_mx); c = g_cfg; }
        // Uma janela por cima muda o modo de apresentação e falsearia o benchmark, que desenha
        // este mesmo painel dentro da cena.
        // A busca pela janela cobre o benchmark de outra instância.
        bool want = c.enabled && !g_suspended && !FindWindowW(L"GameTuneBench", nullptr);
        if (c.enabled && !tracing) {
            std::wstring e;
            tracing = startFps(e);
            std::lock_guard l(g_mx);
            g_err = tracing ? L"" : L"FPS indisponível: " + e;
        } else if (!c.enabled && tracing) { stopFps(); tracing = false; }
        if (want) {
            HWND fg = GetForegroundWindow();
            DWORD pid = 0;
            GetWindowThreadProcessId(fg, &pid);
            MONITORINFO mi{sizeof mi};
            GetMonitorInfoW(MonitorFromWindow(fg, MONITOR_DEFAULTTOPRIMARY), &mi);
            // O próprio GameTune redesenha sob demanda; seu FPS não significa nada.
            draw(p, c, pid == GetCurrentProcessId() ? FpsStats{} : fpsFor(pid), sensorsNow(), mi.rcMonitor);
            // Reafirma a posição: alguns jogos também se colocam no topo.
            SetWindowPos(p.wnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            shown = true;
            g_visible = true;
        } else if (shown) { ShowWindow(p.wnd, SW_HIDE); shown = false; g_visible = false; }
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        if (MsgWaitForMultipleObjects(2, ev, FALSE, want ? 250 : 1000, QS_ALLINPUT) == WAIT_OBJECT_0) break;
    }
    if (tracing) stopFps();
}
}  // namespace

const std::vector<OverlayItem>& overlayItems() {
    using C = OverlayConfig;
    using S = const Sensors&;
    static const auto always = [](S) { return true; };
    static const std::vector<OverlayItem> v = {
        {0, L"FPS e tempo de quadro", &C::fps, always}, {0, L"1% low, últimos 30 s", &C::low1, always}, {0, L"0,1% low, últimos 30 s", &C::low01, always},
        {0, L"Quedas bruscas", &C::drops, always}, {0, L"Gráfico de tempo de quadro", &C::graph, always},
        {1, L"Temperatura", &C::gpuTemp, [](S s) { return s.gpuTemp >= 0; }}, {1, L"Ponto mais quente", &C::gpuHotspot, [](S s) { return s.gpuHotspot >= 0; }},
        {1, L"Uso", &C::gpuLoad, [](S s) { return s.gpuLoad >= 0; }}, {1, L"Clock", &C::gpuClock, [](S s) { return s.gpuClock >= 0; }},
        {1, L"Consumo", &C::gpuPower, [](S s) { return s.gpuPower >= 0; }}, {1, L"Ventoinha", &C::gpuFan, [](S s) { return s.gpuFan >= 0; }},
        {1, L"O que limita o clock", &C::gpuLimit, [](S s) { return s.gpuLimit >= 0; }},
        {2, L"Temperatura", &C::vramTemp, [](S s) { return s.vramTemp >= 0; }}, {2, L"Memória usada", &C::vramUsed, [](S s) { return s.vramTotal > 0; }},
        {3, L"Temperatura", &C::cpuTemp, [](S s) { return s.cpuTemp >= 0; }}, {3, L"Uso", &C::cpuLoad, [](S s) { return s.cpuLoad >= 0; }},
        {3, L"Clock", &C::cpuClock, [](S s) { return s.cpuClock >= 0; }}, {3, L"Núcleo mais ocupado", &C::cpuCore, [](S s) { return s.cpuCore >= 0; }},
        {4, L"Memória usada", &C::ramUsed, [](S s) { return s.ramTotal > 0; }}};
    return v;
}

namespace {
using C = OverlayConfig;
bool OverlayConfig::*const kFlags[] = {&C::fps, &C::low1, &C::gpuTemp, &C::vramTemp, &C::cpuTemp, &C::gpuLoad, &C::graph, &C::drops, &C::cpuLoad, &C::low01,
                                       &C::gpuHotspot, &C::gpuClock, &C::gpuPower, &C::gpuFan, &C::gpuLimit, &C::vramUsed, &C::cpuClock, &C::cpuCore, &C::ramUsed};
}
unsigned overlayFlags(const OverlayConfig& c) {
    unsigned f = 0;
    for (size_t i = 0; i < std::size(kFlags); i++) f |= (unsigned)(c.*kFlags[i]) << i;
    return f;
}
void overlaySetFlags(OverlayConfig& c, unsigned f) { for (size_t i = 0; i < std::size(kFlags); i++) c.*kFlags[i] = f >> i & 1; }

std::vector<OverlayRow> overlayRows(const OverlayConfig& c, const FpsStats& f, const Sensors& s) {
    std::vector<OverlayRow> r;
    auto temp = [&](const wchar_t* n, int t, int warn, int bad) { r.push_back({n, t < 0 ? std::wstring(L"sem sensor") : fmt(L"%d °C", t), t < 0 ? 3 : t >= bad ? 2 : t >= warn ? 1 : 0}); };
    auto pct = [](int v) { return v < 0 ? std::wstring(L"--") : fmt(L"%d%%", v); };
    auto low = [&](const wchar_t* n, float v) { r.push_back({n, f.valid ? fmt(L"%.0f", v) : L"--", f.valid && v < f.fps * .5f ? 1 : 0}); };
    auto memory = [&](const wchar_t* n, uint64_t used, uint64_t total) { const double g = 1 << 30; r.push_back({n, fmt(L"%.1f / %.0f GB", used / g, total / g), used > total * .95 ? 1 : 0}); };
    if (c.low1) low(L"1% LOW", f.low1);
    if (c.low01) low(L"0,1% LOW", f.low01);
    if (c.gpuTemp) temp(L"GPU", s.gpuTemp, 80, 88);
    if (c.gpuHotspot && s.gpuHotspot >= 0) temp(L"GPU, PICO", s.gpuHotspot, 95, 105);
    if (c.vramTemp && s.vramTemp >= 0) temp(L"VRAM", s.vramTemp, 95, 104);
    if (c.cpuTemp) temp(L"CPU", s.cpuTemp, 80, 90);
    if (c.gpuLoad && c.cpuLoad) r.push_back({L"USO GPU / CPU", pct(s.gpuLoad) + L" / " + pct(s.cpuLoad), 0});
    else if (c.gpuLoad) r.push_back({L"USO DA GPU", pct(s.gpuLoad), 0});
    else if (c.cpuLoad) r.push_back({L"USO DA CPU", pct(s.cpuLoad), 0});
    if (c.cpuCore && s.cpuCore >= 0) r.push_back({L"NÚCLEO MÁX.", pct(s.cpuCore), s.cpuCore >= 95 ? 1 : 0});
    if (c.gpuClock && s.gpuClock >= 0) r.push_back({L"CLOCK GPU", fmt(L"%d MHz", s.gpuClock), 0});
    if (c.cpuClock && s.cpuClock >= 0) r.push_back({L"CLOCK CPU", fmt(L"%d MHz", s.cpuClock), 0});
    if (c.gpuPower && s.gpuPower >= 0) r.push_back({L"CONSUMO GPU", fmt(L"%d W", s.gpuPower), 0});
    if (c.gpuFan && s.gpuFan >= 0) r.push_back({L"VENTOINHA", pct(s.gpuFan), 0});
    if (c.gpuLimit && s.gpuLimit >= 0) r.push_back({L"LIMITE GPU", s.gpuLimit == 2 ? L"temperatura" : s.gpuLimit == 1 ? L"energia" : L"nenhum", s.gpuLimit == 2 ? 1 : 0});
    if (c.vramUsed && s.vramTotal) memory(L"VRAM USADA", s.vramUsed, s.vramTotal);
    if (c.ramUsed && s.ramTotal) memory(L"RAM USADA", s.ramUsed, s.ramTotal);
    if (c.drops) r.push_back({f.dropNow ? L"QUEDA BRUSCA" : L"QUEDAS (30 s)", f.valid ? fmt(L"%d", f.drops) : L"--", f.dropNow ? 2 : 0});
    return r;
}

void overlayStart() {
    if (g_thread.joinable()) return;
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_kick = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_thread = std::thread(loop);
}
void overlayStop() {
    if (!g_thread.joinable()) return;
    SetEvent(g_stop);
    g_thread.join();
}
void overlayConfigure(const OverlayConfig& c) {
    { std::lock_guard l(g_mx); g_cfg = c; }
    if (g_kick) SetEvent(g_kick);
}
void overlaySuspend(bool on) {
    g_suspended = on;
    if (g_kick) SetEvent(g_kick);
    for (int i = 0; on && g_visible && i < 100; i++) Sleep(10);
}
OverlayConfig overlayConfig() { std::lock_guard l(g_mx); return g_cfg; }

struct OverlayImage::Impl { Painter p; bool ok = false; };
OverlayImage::OverlayImage() : impl(std::make_unique<Impl>()) { impl->ok = impl->p.init(); }
OverlayImage::~OverlayImage() = default;
bool OverlayImage::render(const OverlayConfig& c, const FpsStats& f, const Sensors& s, float dpiScale, std::vector<uint32_t>& px, int& w, int& h) {
    if (!impl->ok) return false;
    paint(impl->p, c, f, s, dpiScale);
    GdiFlush();
    w = impl->p.bw;
    h = impl->p.bh;
    auto* b = (const uint32_t*)impl->p.bits;
    if (!b) return false;
    px.assign(b, b + (size_t)w * h);
    return true;
}
std::wstring overlayError() { std::lock_guard l(g_mx); return g_err; }

}  // namespace vf
