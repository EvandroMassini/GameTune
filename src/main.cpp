#include "bench.h"
#include "fps.h"
#include "lab.h"
#include "overlay.h"
#include "sensors.h"
#include "system.h"
#include "theme.h"
#include "tweaks.h"
#include <windowsx.h>
#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace vf {
namespace {

struct R {
    float x, y, w, h;
    bool has(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    R in(float d) const { return {x + d, y + d, w - 2 * d, h - 2 * d}; }
};
enum Align { Left, Center, Right };
enum Style { Primary, Secondary, Danger };
const wchar_t kVersion[] = L"2.3";  // manter igual a res/app.rc
const wchar_t *HEAD = L"Bahnschrift", *BODY = L"Segoe UI";

// ---------- interface imediata sobre Direct2D ----------
struct Ui {
    HWND wnd = nullptr;
    ComPtr<ID2D1Factory> d2d;
    ComPtr<IDWriteFactory> dw;
    ComPtr<ID2D1HwndRenderTarget> rt;
    ComPtr<ID2D1SolidColorBrush> br;
    std::map<std::tuple<const wchar_t*, int, int, int, bool>, ComPtr<IDWriteTextFormat>> formats;
    std::map<std::string, float> anim;
    float mx = -1, my = -1, wheel = 0, W = 0, H = 0;
    bool click = false, hand = false, modal = false, inModal = false, moving = false;
    std::vector<std::string> order, lastOrder;
    std::string focus;
    bool activate = false, showFocus = false;
    R clip{0, 0, 1e6f, 1e6f};

    bool ensure() {
        if (!d2d) {
            if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf()))) return false;
            if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dw.GetAddressOf()))) return false;
        }
        if (!rt) {
            RECT c;
            GetClientRect(wnd, &c);
            float dpi = (float)GetDpiForWindow(wnd);
            if (FAILED(d2d->CreateHwndRenderTarget(D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), dpi, dpi),
                                                   D2D1::HwndRenderTargetProperties(wnd, D2D1::SizeU(c.right, c.bottom)), &rt))) return false;
            rt->CreateSolidColorBrush(D2D1::ColorF(0), &br);
        }
        return true;
    }
    ID2D1Brush* col(UINT32 c, float a = 1) { br->SetColor(D2D1::ColorF(c, a)); return br.Get(); }
    static D2D1_RECT_F f(R r) { return D2D1::RectF(r.x, r.y, r.x + r.w, r.y + r.h); }
    void fill(R r, UINT32 c, float a = 1) { rt->FillRectangle(f(r), col(c, a)); }
    void line(float x0, float y0, float x1, float y1, UINT32 c, float w = 1, float a = 1) { rt->DrawLine({x0, y0}, {x1, y1}, col(c, a), w); }
    void poly(const std::vector<D2D1_POINT_2F>& p, UINT32 c, float a, bool filled, bool closed = true, float w = 1) {
        if (p.size() < 2) return;
        ComPtr<ID2D1PathGeometry> g;
        ComPtr<ID2D1GeometrySink> s;
        d2d->CreatePathGeometry(&g);
        g->Open(&s);
        s->BeginFigure(p[0], filled ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
        s->AddLines(p.data() + 1, (UINT32)p.size() - 1);
        s->EndFigure(closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
        s->Close();
        if (filled) rt->FillGeometry(g.Get(), col(c, a));
        else rt->DrawGeometry(g.Get(), col(c, a), w);
    }
    // Forma da marca: cantos cortados em diagonal.
    static std::vector<D2D1_POINT_2F> cut(R r, float k) {
        return {{r.x, r.y}, {r.x + r.w - k, r.y}, {r.x + r.w, r.y + k}, {r.x + r.w, r.y + r.h}, {r.x + k, r.y + r.h}, {r.x, r.y + r.h - k}};
    }
    void panel(R r, UINT32 c = PANEL, UINT32 edge = LINE, float k = 14) { poly(cut(r, k), c, 1, true); poly(cut({r.x + .5f, r.y + .5f, r.w - 1, r.h - 1}, k), edge, 1, false); }
    IDWriteTextFormat* format(const wchar_t* fam, float size, int weight, int al, bool wrap) {
        auto& t = formats[{fam, (int)(size * 10), weight, al, wrap}];
        if (!t) {
            dw->CreateTextFormat(fam, nullptr, (DWRITE_FONT_WEIGHT)weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"pt-BR", &t);
            t->SetTextAlignment(al == Left ? DWRITE_TEXT_ALIGNMENT_LEADING : al == Center ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_TRAILING);
            t->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
            if (!wrap) {
                DWRITE_TRIMMING tr{DWRITE_TRIMMING_GRANULARITY_CHARACTER};
                ComPtr<IDWriteInlineObject> dots;
                dw->CreateEllipsisTrimmingSign(t.Get(), &dots);
                t->SetTrimming(&tr, dots.Get());
            }
        }
        return t.Get();
    }
    ComPtr<IDWriteTextLayout> layout(const std::wstring& s, float w, float h, float size, const wchar_t* fam, int weight, int al, bool wrap) {
        ComPtr<IDWriteTextLayout> l;
        dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), format(fam, size, weight, al, wrap), std::max(w, 1.f), h, &l);
        return l;
    }
    // Uma linha, com reticências se não couber.
    void text(const std::wstring& s, R r, float size, UINT32 c, int al = Left, const wchar_t* fam = BODY, int weight = 400) {
        auto l = layout(s, r.w, r.h, size, fam, weight, al, false);
        l->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        rt->DrawTextLayout({r.x, r.y}, l.Get(), col(c), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    // Parágrafo; devolve a altura ocupada.
    float para(const std::wstring& s, float x, float y, float w, float size, UINT32 c, bool draw = true, int al = Left) {
        auto l = layout(s, w, 1e4f, size, BODY, 400, al, true);
        DWRITE_TEXT_METRICS m;
        l->GetMetrics(&m);
        if (draw) rt->DrawTextLayout({x, y}, l.Get(), col(c));
        return m.height;
    }
    float width(const std::wstring& s, float size, const wchar_t* fam, int weight) {
        auto l = layout(s, 1e4f, 100, size, fam, weight, Left, false);
        DWRITE_TEXT_METRICS m;
        l->GetMetrics(&m);
        return m.width;
    }
    void arc(float cx, float cy, float rad, float a0, float a1, UINT32 c, float w, float alpha = 1) {
        if (a1 - a0 < 0.001f) return;
        std::vector<D2D1_POINT_2F> p;
        int n = std::max(2, (int)((a1 - a0) * 40));
        for (int i = 0; i <= n; i++) { float a = a0 + (a1 - a0) * i / n; p.push_back({cx + cosf(a) * rad, cy + sinf(a) * rad}); }
        poly(p, c, alpha, false, false, w);
    }
    float ease(const std::string& id, float target, float speed = 0.22f) {
        auto [it, neu] = anim.try_emplace(id, target);
        float d = target - it->second;
        if (std::fabs(d) < 0.002f) it->second = target;
        else { it->second += d * speed; moving = true; }
        return it->second;
    }
    // Interação comum: mouse, Tab/Enter e anel de foco.
    bool hit(const std::string& id, R r, bool enabled, bool* hover = nullptr) {
        if (modal && !inModal) return false;
        bool over = enabled && r.has(mx, my) && clip.has(mx, my);
        if (hover) *hover = over;
        if (!enabled) return false;
        order.push_back(id);
        if (over) hand = true;
        if (showFocus && focus == id) poly(cut({r.x - 3, r.y - 3, r.w + 6, r.h + 6}, 10), CYAN, 1, false, true, 2);
        if (over && click) { click = false; focus = id; showFocus = false; return true; }
        if (activate && focus == id) { activate = false; return true; }
        return false;
    }
    bool button(const std::string& id, R r, const std::wstring& label, Style st, bool enabled = true, float size = 14) {
        bool over;
        bool hitNow = hit(id, r, enabled, &over);
        float h = ease(id, over ? 1.f : 0.f);
        UINT32 base = st == Primary ? VOLT : st == Danger ? BAD : PANEL2;
        float k = std::min(10.f, r.h * 0.28f);
        poly(cut(r, k), enabled ? base : PANEL2, enabled ? (st == Secondary ? 1 : 0.88f + 0.12f * h) : 0.6f, true);
        if (st == Secondary && enabled) poly(cut({r.x + .5f, r.y + .5f, r.w - 1, r.h - 1}, k), h > 0.5f ? VOLT : EDGE, 1, false);
        text(label, {r.x + 8, r.y, r.w - 16, r.h}, size, !enabled ? MUTED : st == Secondary ? TEXT : INK, Center, HEAD, 600);
        return hitNow;
    }
    bool toggle(const std::string& id, float x, float y, bool on, bool enabled = true) {
        R r{x, y, 40, 22};
        bool p = hit(id, r, enabled);
        float t = ease(id, on ? 1.f : 0.f, 0.3f);
        poly(cut(r, 6), on && enabled ? VOLT : OFF, enabled ? 1.f : 0.5f, true);
        fill({x + 4 + t * 18, y + 4, 14, 14}, on && enabled ? INK : KNOB, enabled ? 1.f : 0.4f);
        return p;
    }
    float checkWidth(const std::wstring& label) { return 34 + width(label, 14, HEAD, 600); }
    int stepper(const std::string& id, float x, float y, int v, int lo, int hi, bool enabled = true) {
        if (button(id + "-", {x, y, 26, 28}, L"-", Secondary, enabled && v > lo)) v--;
        text(std::to_wstring(v), {x + 26, y, 28, 28}, 15, enabled ? TEXT : DIM, Center, HEAD, 700);
        if (button(id + "+", {x + 54, y, 26, 28}, L"+", Secondary, enabled && v < hi)) v++;
        return v;
    }
    // Caixa de seleção: uma escolha ainda não aplicada. O interruptor (toggle) mostra o estado atual.
    // Com rótulo, clicar no texto também marca.
    bool check(const std::string& id, float x, float y, bool on, bool enabled = true, const std::wstring& label = L"") {
        R r{x, y, 22, 22};
        const float lw = label.empty() ? 0 : checkWidth(label) - 22;
        bool p = hit(id, {x, y, 22 + lw, 22}, enabled);
        if (lw > 0) text(label, {x + 30, y - 2, lw, 26}, 14, enabled ? TEXT : DIM, Left, HEAD, 600);
        const float a = enabled ? 1.f : .5f;
        fill(r, on ? VOLT : DIM, a);
        fill(r.in(2), PANEL, 1);
        if (on) { line(x + 5, y + 11, x + 9.5f, y + 16, VOLT, 2.5f, a); line(x + 9.5f, y + 16, x + 17, y + 6, VOLT, 2.5f, a); }
        return p;
    }
    int segments(const std::string& id, R r, const std::vector<std::wstring>& items, int sel, bool enabled = true) {
        float w = r.w / items.size();
        fill(r, PANEL2);
        for (int i = 0; i < (int)items.size(); i++) {
            R c{r.x + i * w, r.y, w, r.h};
            bool over;
            if (hit(id + std::to_string(i), c, enabled, &over)) sel = i;
            if (i == sel) fill(c.in(2), VIOLET, enabled ? .9f : .4f);
            text(items[i], c.in(4), 13, i == sel ? ON_VIOLET : over ? TEXT : DIM, Center, HEAD, 600);
        }
        return sel;
    }
    void bar(R r, float v, UINT32 c) { fill(r, PANEL2); fill({r.x, r.y, r.w * std::clamp(v, 0.f, 1.f), r.h}, c); }
};

// ---------- estado do aplicativo ----------
struct Item { std::wstring id, name, desc, blocked, warn; int level, impact; bool reboot, active; };

struct App {
    Ui ui;
    int page = 0, level = Medio, sub = 0, minutes = 0;
    float scroll[7]{}, content = 0;
    std::set<std::wstring> excluded, optIn, pauseList;  // pauseList: serviços a parar enquanto o PC estiver otimizado
    OverlayConfig ov;
    bool restorePoint = true;
    int theme = kThemeDefault;

    std::mutex mx;  // protege os campos abaixo, preenchidos pela thread de trabalho
    std::vector<Item> items;
    std::vector<Finding> findings;
    Backup backup;
    LoadResult backupState = LoadResult::None;
    std::wstring job, note;
    int noteSev = 0;
    float jobP = 0;
    bool needReboot = false, askDisplay = false;
    std::atomic<bool> busy{true};
    std::thread worker;

    struct Modal {
        std::wstring title, body, yes, no;
        std::function<void()> onYes, onNo;
        double deadline = 0;
        bool danger = false;
    };
    std::unique_ptr<Modal> modal;
    std::deque<float> hist[4];
    double lastSample = 0;
    BenchOptions opt;  // o que testar no benchmark; o nível é preenchido ao iniciar
    std::vector<TestDisk> disks;
    std::vector<BenchResult> bench;
    std::wstring benchNote;
    int benchSeen = -1;
    std::set<std::wstring> picked;  // testes marcados no histórico, pela data e hora
    std::vector<LabRecord> labs;
    bool labWas = true;
    int offCore = 0, offMem = 0;
    bool hasOffsets = false;
    double lastOffsets = -100;

    void setNote(int sev, const std::wstring& s) { std::lock_guard l(mx); note = s; noteSev = sev; }

    std::wstring settingsPath() { return g_dataDir + L"\\config.dat"; }
    void save() {
        auto join = [](auto& s) { std::wstring o; for (auto& x : s) o += x + L","; return o; };
        int mask = 0;
        std::wstring rounds;
        for (int i = 0; i < PartCount; i++) { mask |= opt.parts[i] << i; rounds += std::to_wstring(opt.custom[i]) + L","; }
        writeFileAtomic(settingsPath(), toUtf8(fmt(L"level=%d\npreset=%d\nrestore=%d\noverlay=%d\ncorner=%d\nscale=%d\nopacity=%d\noverlayitems=%u\ntheme=%d\n", level, opt.preset, restorePoint, ov.enabled, ov.corner, ov.scale, ov.opacity, overlayFlags(ov), theme) + L"excluded=" + join(excluded) + L"\noptin=" + join(optIn) + L"\npause=" + join(pauseList) +
            fmt(L"\nbenchparts=%d\npace=%d\nminutes=%d\nskipdisks=%s\n", mask, (int)opt.pace, opt.minutes, opt.skipDisks.c_str()) + L"rounds=" + rounds + L"\n"));
    }
    void load() {
        std::string raw;
        if (!isTrustedFile(settingsPath()) || !readFile(settingsPath(), raw)) return;
        for (auto& l : split(fromUtf8(raw), L'\n')) {
            size_t e = l.find(L'=');
            if (e == std::wstring::npos) continue;
            std::wstring k = l.substr(0, e), v = l.substr(e + 1);
            int n = _wtoi(v.c_str());
            auto list = [&](auto& s) { for (auto& x : split(v, L',')) if (!x.empty()) s.insert(x); };
            if (k == L"level") level = std::clamp(n, 1, 3);
            else if (k == L"preset") opt.preset = std::clamp(n, 0, 2);
            else if (k == L"restore") restorePoint = n != 0;
            else if (k == L"overlay") ov.enabled = n != 0;
            else if (k == L"corner") ov.corner = std::clamp(n, 0, 3);
            else if (k == L"scale") ov.scale = std::clamp(n, 80, 200);
            else if (k == L"opacity") ov.opacity = std::clamp(n, 20, 100);
            else if (k == L"flags") overlaySetFlags(ov, n | (n & 32) << 3);  // até a versão 1.6, uso de GPU e CPU era uma opção só
            else if (k == L"overlayitems") overlaySetFlags(ov, n);
            else if (k == L"theme") theme = std::clamp(n, 0, kThemeWindows);
            else if (k == L"benchparts") for (int i = 0; i < PartCount; i++) opt.parts[i] = n >> i & 1;
            else if (k == L"pace") opt.pace = (Pace)std::clamp(n, 0, 3);
            else if (k == L"minutes") opt.minutes = n >= 20 ? 20 : n >= 10 ? 10 : 5;
            else if (k == L"skipdisks") { for (wchar_t c : v) if (c >= L'A' && c <= L'Z') opt.skipDisks += c; }
            else if (k == L"rounds") { auto q = split(v, L','); for (int i = 0; i < PartCount && i < (int)q.size(); i++) if (!q[i].empty()) opt.custom[i] = std::clamp(_wtoi(q[i].c_str()), i == PartDisk ? 1 : kMinRounds, kMaxRounds); }
            else if (k == L"excluded") list(excluded);
            else if (k == L"optin") list(optIn);
            else if (k == L"pause") list(pauseList);
        }
        // Até a versão 1.3 estes dois eram ajustes opcionais.
        if (optIn.erase(L"spooler")) pauseList.insert(L"Spooler");
        if (optIn.erase(L"wsearch")) pauseList.insert(L"WSearch");
    }

    void paintTheme() {
        const Theme& t = useTheme(theme);
        if (!ui.wnd) return;
        BOOL dark = !t.light;
        COLORREF cap = RGB(SIDE >> 16 & 255, SIDE >> 8 & 255, SIDE & 255);
        DwmSetWindowAttribute(ui.wnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
        DwmSetWindowAttribute(ui.wnd, DWMWA_CAPTION_COLOR, &cap, sizeof cap);
    }

    void run(std::function<void()> fn) {
        if (worker.joinable()) worker.join();
        busy = true;
        worker = std::thread([this, fn] {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            fn();
            rescan();
            CoUninitialize();
            { std::lock_guard l(mx); job.clear(); }
            busy = false;
        });
    }
    void setJob(const std::wstring& s, float p) { std::lock_guard l(mx); job = s; jobP = p; }
    void rescan() {
        setJob(L"Analisando hardware e software", 1);
        refreshSystemInfo();
        auto f = analyze(systemInfo());
        std::vector<Item> it;
        for (auto& t : buildCatalog()) it.push_back({t.id, t.name, t.desc, t.blocked, t.warn, t.level, t.impact, t.reboot, t.active()});
        Backup b;
        auto st = loadBackup(b);
        auto td = testDisks();
        std::lock_guard l(mx);
        disks = td;
        items = it; findings = f; backup = b; backupState = st;
    }
    void finishJob(const Report& r, const std::wstring& okText) {
        std::lock_guard l(mx);
        needReboot |= r.reboot;
        askDisplay = r.displayChanged;
        noteSev = r.ok() ? 1 : 3;
        note = okText;
        if (!r.ok()) {
            note = fmt(L"%zu item(ns) com problema: ", r.errors.size());
            for (size_t i = 0; i < r.errors.size() && i < 3; i++) note += (i ? L" | " : L"") + r.errors[i];
        }
    }
    void optimize() {
        std::map<std::wstring, Hold> held;
        { std::lock_guard l(mx); held = heldServices(backup); }
        std::wstring risky;
        for (auto& v : systemInfo().services)
            if (v.risk == ServiceRisk::Ask && v.running && v.automatic && pauseList.count(v.name) && !held.count(v.name)) risky += L"\n" + v.display;
        if (risky.empty()) return startOptimize();
        ask({L"Pausar estes serviços agora?", L"Você os marcou para parar ao otimizar. Salve seu trabalho e feche os programas que dependem deles." + (L"\n" + risky), L"Pausar e otimizar", L"Cancelar", [this] { startOptimize(); }});
    }
    void startOptimize() {
        int lv = level;
        auto ex = excluded, op = optIn, stop = pauseList;
        bool rp = restorePoint;
        run([=, this] {
            std::wstring extra;
            Backup b;
            if (rp && loadBackup(b) == LoadResult::None) {
                setJob(L"Criando ponto de restauração do Windows", 0);
                std::wstring e;
                extra = createRestorePoint(e) ? L" Ponto de restauração criado." : L" Sem ponto de restauração: " + e + L".";
            }
            auto cat = buildCatalog();
            Report r = applyLevel(cat, lv, ex, op, [this](const std::wstring& s, float p) { setJob(s, p); });
            if (loadBackup(b) == LoadResult::Ok && b.level == lv) {
                Report q = pauseServices(systemInfo().services, stop, [this](const std::wstring& s, float p) { setJob(s, p); });
                r.errors.insert(r.errors.end(), q.errors.begin(), q.errors.end());
                if (q.paused) extra = fmt(q.paused == 1 ? L" %d serviço pausado" : L" %d serviços pausados", q.paused) + (q.pending ? fmt(L", %d só após reiniciar.", q.pending) : L".") + extra;
            }
            finishJob(r, fmt(L"Nível %s aplicado: %d ajustes feitos, %d já estavam corretos.", levelName(lv), r.applied, r.already) + extra);
        });
    }
    void revert() {
        run([this] {
            Report r = revertAll([this](const std::wstring& s, float p) { setJob(s, p); });
            finishJob(r, fmt(L"Sistema de volta ao estado original: %d itens restaurados.", r.reverted));
        });
    }
    bool locked() { return busy || benchState().running || labState().running; }

    // ---------- páginas ----------
    void sidebar(float H) {
        ui.fill({0, 0, 216, H}, SIDE);
        ui.line(216, 0, 216, H, LINE);
        // O mesmo desenho do ícone: um G que também é um medidor.
        ui.poly(Ui::cut({22, 24, 36, 36}, 8), VIOLET, 1, false, true, 2);
        ui.arc(40, 42, 9.5f, 0, 1.3f, VIOLET, 5);
        ui.arc(40, 42, 9.5f, 1.3f, 5.45f, VOLT, 5);
        ui.poly({{39, 41}, {52, 39.5f}, {52, 43.5f}, {39, 43}}, TEXT, 1, true);
        ui.text(L"GAMETUNE", {68, 22, 140, 24}, 19, TEXT, Left, HEAD, 700);
        ui.text(L"desempenho para jogos", {68, 43, 140, 18}, 11.5f, DIM);
        const wchar_t* n[] = {L"Painel", L"Análise", L"Ajustes", L"Benchmark", L"Overclock", L"Overlay", L"Aparência"};
        for (int i = 0; i < 7; i++) {
            R r{12, 92.f + i * 46, 192, 40};
            bool over;
            if (ui.hit("nav" + std::to_string(i), r, true, &over)) { page = i; }
            float a = ui.ease("navsel" + std::to_string(i), page == i ? 1.f : over ? 0.45f : 0.f);
            if (a > 0.01f) ui.poly(Ui::cut(r, 10), PANEL2, a, true);
            if (page == i) ui.fill({12, r.y + 8, 3, 24}, VOLT);
            icon(i, 36, r.y + 20, page == i ? VOLT : DIM);
            ui.text(n[i], {60, r.y, 130, 40}, 15, page == i ? TEXT : DIM, Left, HEAD, 600);
        }
        std::lock_guard l(mx);
        bool any = !backup.entries.empty();
        ui.text(L"ESTADO DO SISTEMA", {22, H - 92, 180, 16}, 11, DIM, Left, HEAD, 600);
        ui.fill({22, H - 66, 9, 9}, backupState == LoadResult::Invalid ? BAD : backup.level ? VOLT : DIM);
        ui.text(backupState == LoadResult::Invalid ? L"Backup danificado" : backup.level ? std::wstring(L"Nível ") + levelName(backup.level) : L"Original", {40, H - 72, 170, 20}, 15, TEXT, Left, HEAD, 600);
        ui.text(any ? L"Backup de " + backup.created.substr(0, 16) : L"Nenhum ajuste aplicado", {22, H - 48, 186, 18}, 12, DIM);
        ui.text(std::wstring(L"Versão ") + kVersion, {22, H - 28, 186, 16}, 11, DIM);
    }
    void icon(int i, float x, float y, UINT32 c) {
        switch (i) {
            case 0: ui.arc(x, y + 2, 8, 3.14f, 6.28f, c, 2); ui.line(x, y + 2, x + 4, y - 3, c, 2); break;
            case 1: ui.arc(x - 1, y - 1, 6, 0, 6.28f, c, 2); ui.line(x + 3, y + 3, x + 8, y + 8, c, 2); break;
            case 2: for (int k = -1; k <= 1; k++) { ui.line(x - 8, y + k * 6, x + 8, y + k * 6, c, 1.6f); ui.fill({x - 5 + (k + 1) * 4.f, y + k * 6 - 3, 4, 6}, c); } break;
            case 3: for (int k = 0; k < 3; k++) ui.fill({x - 8 + k * 6.f, y + 7 - 5 - k * 4.f, 4, 5 + k * 4.f}, c); break;
            case 4: ui.poly({{x + 2, y - 9}, {x - 6, y + 1}, {x, y + 1}, {x - 2, y + 9}, {x + 6, y - 2}, {x, y - 2}}, c, 1, true); break;
            case 5: ui.poly(Ui::cut({x - 8, y - 7, 16, 14}, 3), c, 1, false, true, 1.8f); ui.fill({x - 5, y - 4, 6, 3}, c); break;
            case 6: ui.arc(x, y, 8, 0, 6.28f, c, 2); for (int k = 0; k < 6; k++) ui.fill({x + k, y - sqrtf(49.f - k * k), 1.2f, 2 * sqrtf(49.f - k * k)}, c); break;
        }
    }
    void heading(const std::wstring& t, const std::wstring& d, float x, float w) {
        ui.text(t, {x, 24, w, 34}, 27, TEXT, Left, HEAD, 700);
        ui.text(d, {x, 58, w, 20}, 13.5f, DIM);
    }
    void tile(int i, R r, const wchar_t* name, const std::wstring& big, const std::wstring& sub2, UINT32 c, float maxV) {
        ui.panel(r);
        ui.text(name, {r.x + 16, r.y + 10, r.w - 32, 18}, 13, DIM, Left, HEAD, 600);
        ui.text(big, {r.x + 16, r.y + 28, r.w - 32, 36}, 28, TEXT, Left, HEAD, 700);
        ui.text(sub2, {r.x + 16, r.y + 64, r.w - 32, 18}, 12.5f, DIM);
        auto& h = hist[i];
        std::vector<D2D1_POINT_2F> p;
        for (size_t k = 0; k < h.size(); k++) if (h[k] >= 0) p.push_back({r.x + 16 + (r.w - 32) * (60 - h.size() + k) / 59.f, r.y + r.h - 12 - 26 * std::clamp(h[k] / maxV, 0.f, 1.f)});
        ui.poly(p, c, 1, false, false, 1.8f);
    }
    void status(float x, float y, float w) {
        std::wstring j, n;
        float p; int sev; bool rb;
        { std::lock_guard l(mx); j = job; n = note; p = jobP; sev = noteSev; rb = needReboot; }
        if (busy) {
            ui.text(j.empty() ? L"Trabalhando" : j, {x, y, w, 20}, 13, TEXT);
            float t = (float)fmod(nowSeconds(), 1.4) / 1.4f;
            if (p >= 1) { ui.fill({x, y + 24, w, 4}, PANEL2); ui.fill({x + (w - 90) * t, y + 24, 90, 4}, CYAN); ui.moving = true; }
            else ui.bar({x, y + 24, w, 4}, p, VOLT);
            return;
        }
        if (n.empty() && !rb) return;
        ui.fill({x, y + 3, 3, 36}, sev == 1 ? VOLT : sev == 3 ? BAD : sev == 2 ? WARN : DIM);
        ui.para(n + (rb ? L" Reinicie o PC para concluir." : L""), x + 12, y, w - 12, 13, sev == 3 ? BAD : TEXT);
    }

    void pageHome(float x, float w) {
        std::vector<Item> it;
        std::vector<Finding> fd;
        Backup b;
        { std::lock_guard l(mx); it = items; fd = findings; b = backup; }
        bool lock = locked();
        R hero{x, 28, w, 318};
        ui.panel(hero, PANEL, LINE, 26);
        int total = 0, on = 0;
        for (auto& i : it) if (i.level <= level && i.blocked.empty() && !excluded.count(i.id)) { total++; on += i.active; }
        float cx = x + 152, cy = 186, rad = 100, a0 = 2.35f, a1 = 7.07f;
        ui.arc(cx, cy, rad, a0, a1, PANEL2, 16);
        float v = ui.ease("gauge", total ? (float)on / total : 0, 0.1f);
        ui.arc(cx, cy, rad, a0, a0 + (a1 - a0) * v, VOLT, 16);
        for (int i = 0; i <= 24; i++) { float a = a0 + (a1 - a0) * i / 24; ui.line(cx + cosf(a) * 116, cy + sinf(a) * 116, cx + cosf(a) * (i % 6 ? 120 : 125), cy + sinf(a) * (i % 6 ? 120 : 125), i / 24.f <= v ? VOLT : EDGE, 1.5f); }
        ui.text(fmt(L"%d/%d", on, total), {cx - 80, cy - 36, 160, 54}, 44, TEXT, Center, HEAD, 700);
        ui.text(L"ajustes aplicados", {cx - 80, cy + 16, 160, 20}, 13.5f, DIM, Center);
        ui.text(std::wstring(L"no nível ") + levelName(level), {cx - 80, cy + 34, 160, 20}, 13.5f, DIM, Center);

        float lx = x + 312, lw = w - 312 - 28;
        ui.text(L"Escolha a intensidade", {lx, 46, lw, 24}, 18, TEXT, Left, HEAD, 600);
        const wchar_t* d[] = {L"Sem efeitos colaterais: Modo de Jogo, energia e GPU em desempenho máximo.", L"Recomendado. Soma HAGS, baixa latência, cache de shaders, rede e mouse 1:1.",
                              L"Também desliga widgets, telemetria, sugestões e apps em segundo plano."};
        float cw = (lw - 24) / 3;
        for (int i = 1; i <= 3; i++) {
            R c{lx + (i - 1) * (cw + 12), 80, cw, 124};
            bool over;
            if (ui.hit("lvl" + std::to_string(i), c, !lock, &over)) { level = i; save(); }
            bool sel = level == i;
            ui.panel(c, sel ? PICK : PANEL2, sel ? VOLT : over ? VIOLET : LINE, 12);
            for (int k = 0; k < 3; k++) ui.poly({{c.x + 14 + k * 11.f, c.y + 26}, {c.x + 18 + k * 11.f, c.y + 14}, {c.x + 25 + k * 11.f, c.y + 14}, {c.x + 21 + k * 11.f, c.y + 26}}, k < i ? VOLT : EDGE, 1, true);
            ui.text(levelName(i), {c.x + 14, c.y + 32, cw - 28, 24}, 18, TEXT, Left, HEAD, 700);
            ui.para(d[i - 1], c.x + 14, c.y + 58, cw - 26, 12, DIM);
        }
        float bw = (lw - 14) * 0.62f;
        if (ui.button("optimize", {lx, 220, bw, 54}, L"Otimizar agora", Primary, !lock, 20)) optimize();
        if (ui.button("revert", {lx + bw + 14, 220, lw - bw - 14, 54}, L"Reverter tudo", Secondary, !lock && !b.entries.empty(), 16)) revert();
        status(lx, 286, lw);

        Sensors s = sensorsNow();
        float tw = (w - 42) / 4, ty = 362;
        std::wstring names;
        int paused = 0;
        const auto held = heldServices(b);
        for (auto& sv : systemInfo().services)
            if (auto h = held.find(sv.name); h != held.end() && h->second == Hold::Pause) names += (paused++ ? L", " : L"") + sv.display;
        if (paused) {
            ui.panel({x, ty, w, 50}, PANEL, WARN, 10);
            std::wstring t = fmt(paused == 1 ? L"%d serviço pausado" : L"%d serviços pausados", paused);
            float nw = ui.width(t, 15, HEAD, 600);
            ui.text(t, {x + 18, ty, nw + 8, 50}, 15, WARN, Left, HEAD, 600);
            ui.text(names, {x + nw + 36, ty, w - nw - 206, 50}, 13, DIM);
            if (ui.button("resume", {x + w - 156, ty + 8, 144, 34}, L"Religar agora", Secondary, !lock))
                run([this] {
                    Report r = pauseServices({}, {}, [this](const std::wstring& s, float p) { setJob(s, p); });
                    finishJob(r, fmt(r.reverted == 1 ? L"%d serviço religado." : L"%d serviços religados.", r.reverted) + L" Os ajustes continuam aplicados, e a próxima otimização pausa de novo os que seguem marcados.");
                });
            ty += 64;
        }
        auto deg = [](int t) { return t < 0 ? std::wstring(L"--") : fmt(L"%d °C", t); };
        tile(0, {x, ty, tw, 134}, L"GPU", deg(s.gpuTemp), (s.gpuLoad < 0 ? L"Uso --" : fmt(L"Uso %d%%", s.gpuLoad)) + (s.gpuClock > 0 ? fmt(L", %d MHz", s.gpuClock) : L"") + (s.gpuPower > 0 ? fmt(L", %d W", s.gpuPower) : L""), VOLT, 100);
        tile(1, {x + tw + 14, ty, tw, 134}, L"VRAM", s.vramTemp >= 0 ? deg(s.vramTemp) : s.vramTotal ? sizeText(s.vramUsed) : L"--", s.vramTotal ? (s.vramTemp >= 0 ? sizeText(s.vramUsed) + L" de " + sizeText(s.vramTotal) : L"de " + sizeText(s.vramTotal) + L", sem sensor") : L"Sem sensor", VIOLET, 110);
        tile(2, {x + 2 * (tw + 14), ty, tw, 134}, L"CPU", deg(s.cpuTemp), (s.cpuLoad < 0 ? L"Uso --" : fmt(L"Uso %d%%", s.cpuLoad)) + (s.cpuTemp < 0 ? L", veja Overlay para ativar" : L""), CYAN, 100);
        tile(3, {x + 3 * (tw + 14), ty, tw, 134}, L"RAM", sizeText(s.ramUsed), L"de " + sizeText(s.ramTotal), WARN, 100);

        float y = ty + 158;
        ui.text(L"O que mais pode render neste PC", {x, y, w, 24}, 18, TEXT, Left, HEAD, 600);
        y += 34;
        int shown = 0;
        for (auto& f : fd) { if (f.sev == Severity::Good || shown == 3) break; y += finding(f, x, y, w) + 8; shown++; }
        if (!shown && !busy) ui.text(L"Nenhuma pendência encontrada na análise.", {x, y, w, 24}, 14, DIM);
        content = y;
    }
    float finding(const Finding& f, float x, float y, float w) {
        float h = ui.para(f.detail, 0, 0, w - 60, 13, DIM, false) + 44;
        ui.panel({x, y, w, h}, PANEL, LINE, 10);
        UINT32 c = f.sev == Severity::Good ? VOLT : f.sev == Severity::Info ? CYAN : f.sev == Severity::Warn ? WARN : BAD;
        ui.fill({x + 16, y + 17, 9, 9}, c);
        ui.text(f.title, {x + 38, y + 10, w - 60, 22}, 15, TEXT, Left, HEAD, 600);
        ui.para(f.detail, x + 38, y + 33, w - 60, 13, DIM);
        return h;
    }
    float kv(const std::wstring& k, const std::wstring& v, float x, float y, float w) {
        ui.text(k, {x, y, 150, 26}, 13, DIM);
        float h = ui.para(v, x + 156, y + 4, w - 156, 13.5f, TEXT);
        ui.line(x, y + h + 9, x + w, y + h + 9, LINE, 1, .6f);
        return h + 10;
    }
    void pageAnalysis(float x, float w) {
        if (busy && items.empty()) { heading(L"Análise", L"", x, w); status(x, 110, w); return; }
        const SystemInfo& s = systemInfo();
        heading(L"Análise", L"Leitura completa de hardware e software. Nada é enviado para fora do PC.", x, w - 180);
        if (ui.button("rescan", {x + w - 150, 30, 150, 38}, L"Analisar de novo", Secondary, !locked())) run([] {});
        sub = ui.segments("sub", {x, 92, std::min(w, 775.f), 34}, {L"Recomendações", L"Hardware", fmt(L"Programas (%zu)", s.programs.size()), fmt(L"Inicialização (%d)", (int)std::count_if(s.startup.begin(), s.startup.end(), [](auto& i) { return i.enabled; })),
                           fmt(L"Serviços (%d)", (int)std::count_if(s.services.begin(), s.services.end(), [](auto& i) { return i.automatic; }))}, sub);
        float y = 144;
        if (sub == 0) {
            std::vector<Finding> f;
            { std::lock_guard l(mx); f = findings; }
            for (auto& i : f) y += finding(i, x, y, w) + 8;
        } else if (sub == 1) {
            y += kv(L"Sistema", s.os + L", " + s.power, x, y, w);
            y += kv(L"Processador", s.cpu + fmt(L", %u núcleos, %u threads, %u MB de L3", s.cores, s.threads, s.l3MB), x, y, w);
            for (auto& g : s.gpus) y += kv(L"Placa de vídeo", g.name + L", " + sizeText(g.vram) + L", driver " + g.driver, x, y, w);
            if (s.pcieMaxWidth) y += kv(L"Barramento da GPU", fmt(L"PCIe %u.0 x%u, Resizable BAR ", s.pcieMaxGen, s.pcieWidth) + (s.bar1 > 256ull << 20 ? L"ativo" : L"desligado"), x, y, w);
            y += kv(L"HAGS", !s.hagsSupported ? L"Sem suporte" : s.hagsEnabled ? L"Ativo" : L"Disponível, desligado", x, y, w);
            y += kv(L"Integridade de memória", s.hvciRunning ? L"Ativa" : L"Desligada", x, y, w);
            y += kv(L"Placa-mãe", s.board + L", BIOS " + s.bios, x, y, w);
            for (size_t i = 0; i < s.ram.size(); i++) { auto& m = s.ram[i]; y += kv(fmt(L"Memória %zu", i + 1), sizeText(m.bytes) + L" " + s.ramType + fmt(L" a %u MT/s, ", m.configured) + m.maker + L" " + m.part, x, y, w); }
            for (auto& m : s.monitors) y += kv(L"Monitor", fmt(L"%lu x %lu a %lu Hz (máximo %lu Hz)", m.w, m.h, m.hz, m.maxHz), x, y, w);
            for (auto& d : s.disks) y += kv(d.system ? L"Disco do sistema" : L"Disco", (d.model.empty() ? L"Unidade" : d.model) + L", " + sizeText(d.bytes) + L" " + d.bus + (d.ssd ? L" SSD" : L" HD"), x, y, w);
            y += kv(L"Rede", s.netName.empty() ? L"Sem conexão" : s.netName, x, y, w);
            y += kv(L"Em execução", fmt(L"%u processos, %u serviços", s.processes, s.servicesRunning), x, y, w);
        } else if (sub == 2) {
            for (auto& p : s.programs) {
                if (y - scroll[1] > -30 && y - scroll[1] < ui.H) {
                    ui.text(p.name, {x, y, w * .5f, 24}, 13.5f, TEXT);
                    ui.text(p.version, {x + w * .52f, y, w * .18f, 24}, 13, DIM);
                    ui.text(p.publisher, {x + w * .72f, y, w * .28f, 24}, 13, DIM);
                }
                y += 26;
            }
        } else if (sub == 3) {
            ui.para(L"Desligue o que não precisa abrir com o Windows. O programa continua instalado, e Reverter tudo devolve o estado original. Mantenha antivírus, áudio e vídeo.", x, y, w, 13.5f, DIM);
            y += 44;
            if (busy) { status(x, y, w); y += 44; }
            for (size_t k = 0; k < s.startup.size(); k++) {
                const Startup& p = s.startup[k];
                if (ui.toggle("st" + std::to_string(k), x, y + 3, p.enabled, !locked()))
                    run([this, p] {
                        std::wstring e;
                        if (setStartup(p, !p.enabled, e)) setNote(1, p.name + (p.enabled ? L" não abre mais com o Windows." : L" volta a abrir com o Windows."));
                        else setNote(3, p.name + L": " + e);
                    });
                ui.text(p.name, {x + 54, y, w * .30f, 28}, 14, p.enabled ? TEXT : DIM);
                ui.text(p.command, {x + 64 + w * .30f, y, w * .70f - 64, 28}, 12.5f, DIM);
                y += 32;
            }
        } else y = servicesTab(s, x, y, w);
        content = y;
    }
    enum ServiceMode { Keep, Pause, Off };
    void setServiceMode(const Service& v, int mode) {
        bool optimized, isHeld;
        { std::lock_guard l(mx); optimized = backup.level != Original; isHeld = heldServices(backup).count(v.name) > 0; }
        if (mode == Pause) pauseList.insert(v.name); else pauseList.erase(v.name);
        save();
        // Pausar acompanha o perfil: com o PC no original, só vale no próximo Otimizar.
        const bool hold = mode == Off || (mode == Pause && optimized);
        if (!hold && !isHeld) {
            setNote(1, v.display + (mode == Pause ? L" será pausado no próximo Otimizar." : L" não será alterado."));
            return;
        }
        run([this, v, mode, hold] {
            setJob((hold ? L"Parando " : L"Religando ") + v.display, 0);
            std::wstring e;
            bool pending = false;
            if (!(hold ? holdService(v, mode == Pause ? Hold::Pause : Hold::Off, pending, e) : releaseService(v.name, e))) return setNote(3, v.display + L": " + e);
            setNote(1, v.display + (pending ? L" segue em execução até reiniciar o PC." : mode == Off ? L" foi desligado." : hold ? L" foi pausado e volta ao reverter para o original." : mode == Pause ? L" foi religado e será pausado no próximo Otimizar." : L" voltou à configuração original."));
        });
    }
    float servicesTab(const SystemInfo& s, float x, float y, float w) {
        y += ui.para(L"Pausar ao otimizar: o serviço para quando você otimiza o PC e volta com Reverter tudo ou com Religar agora, no Painel. Desligado: fica parado até você religar aqui ou usar Reverter tudo. O ganho em FPS costuma ser pequeno; pause só o que não faz falta. Atualizadores costumam aparecer parados: iniciam com o Windows, fazem a tarefa e param sozinhos.", x, y, w, 13.5f, DIM) + 14;
        std::map<std::wstring, Hold> held;
        bool said;
        { std::lock_guard l(mx); held = heldServices(backup); said = !note.empty(); }
        if (busy || said) { status(x, y, w); y += 48; }
        struct Section { const wchar_t *title, *hint; bool windows; ServiceRisk risk; } sections[] = {
            {L"Do Windows", L"os que não fazem falta a rede, som, login ou jogos", true, ServiceRisk::Common}, {L"De outros programas", L"podem parar se você não usa o recurso", false, ServiceRisk::Common},
            {L"Exigem cuidado", L"o app pede confirmação", false, ServiceRisk::Ask}, {L"Protegidos", L"o app não altera", false, ServiceRisk::Locked}};
        const float sw = 390;
        bool any = false;
        for (auto& c : sections) {
            bool head = false;
            for (auto& v : s.services) {
                const auto h = held.find(v.name);
                // Os demais só rodam quando um programa pede; parados, não há o que desligar.
                if (v.windows != c.windows || v.risk != c.risk || (!v.automatic && h == held.end())) continue;
                if (!head) {
                    float tw = ui.width(c.title, 18, HEAD, 700);
                    ui.text(c.title, {x, y, w, 26}, 18, TEXT, Left, HEAD, 700);
                    ui.text(c.hint, {x + tw + 12, y + 2, w - tw - 12, 24}, 13, DIM);
                    y += 34;
                    head = any = true;
                }
                const float nw = w - sw - 130;
                ui.text(v.display, {x, y, nw, 22}, 14, TEXT);
                ui.text(v.note.empty() ? v.path : v.note, {x, y + 20, nw, 20}, 12.5f, DIM);
                ui.text(v.running ? L"Rodando agora" : L"Parado agora", {x + nw + 8, y + 9, 108, 22}, 12.5f, DIM, Right);
                if (v.risk != ServiceRisk::Locked) {
                    const int cur = h != held.end() && h->second == Hold::Off ? Off : pauseList.count(v.name) ? Pause : Keep;
                    const int now = ui.segments("sv" + toUtf8(v.name), {x + w - sw, y + 4, sw, 32}, {L"Não alterar", L"Pausar ao otimizar", L"Desligado"}, cur, !locked());
                    if (now != cur) {
                        if (cur == Keep && v.risk == ServiceRisk::Ask)
                            ask({(now == Pause ? L"Pausar " : L"Desligar ") + v.display + (now == Pause ? L" ao otimizar?" : L"?"), v.note + L"\n\nSe algo parar de funcionar, escolha Não alterar aqui ou use Reverter tudo.", now == Pause ? L"Pausar mesmo assim" : L"Desligar mesmo assim", L"Não alterar", [this, v, now] { setServiceMode(v, now); }});
                        else setServiceMode(v, now);
                    }
                } else ui.text(L"Nunca alterado pelo app", {x + w - sw, y + 4, sw, 32}, 13, DIM, Center);
                y += 48;
            }
            if (head) y += 10;
        }
        if (!any) ui.text(L"Nenhum serviço dispensável inicia com este Windows.", {x, y, w, 24}, 14, DIM);
        return y;
    }
    void pageTweaks(float x, float w) {
        heading(L"Ajustes", L"Marque o que deve entrar em cada nível; nada muda até você clicar em Otimizar. À direita, a situação atual no Windows.", x, w);
        std::vector<Item> it;
        { std::lock_guard l(mx); it = items; }
        bool lock = locked();
        float y = 96;
        if (busy) { status(x, y, w); y += 44; }
        const wchar_t* d[] = {L"", L"incluído em todos", L"incluído em Médio e Máximo", L"só em Máximo", L"nunca entra no 1 clique; cada item tem um custo, explicado ao ativar"};
        for (int lv = 1; lv <= 4; lv++) {
            float tw = ui.width(levelName(lv), 18, HEAD, 700);
            ui.text(levelName(lv), {x, y, 200, 26}, 18, lv == 4 ? BAD : TEXT, Left, HEAD, 700);
            ui.text(d[lv], {x + tw + 12, y + 2, w - tw - 12, 24}, 13, DIM);
            y += 34;
            for (auto& i : it) {
                if (i.level != lv) continue;
                bool na = !i.blocked.empty();
                std::wstring desc = na && !i.active ? L"Não se aplica: " + i.blocked + L"." : i.desc;
                float dh = ui.para(desc, 0, 0, w - 340, 12.5f, DIM, false), h = dh + 40;
                ui.panel({x, y, w, h}, PANEL, LINE, 8);
                bool on = lv == 4 ? optIn.count(i.id) > 0 : !excluded.count(i.id);
                std::string id = toUtf8(i.id);
                if (ui.check("t" + id, x + 22, y + h / 2 - 11, on && !na, !na && !lock)) {
                    if (lv != 4) { if (on) excluded.insert(i.id); else excluded.erase(i.id); save(); }
                    else if (on) { optIn.erase(i.id); save(); }
                    else ask({i.name + L"?", i.warn + L"\n\nA mudança só ocorre no próximo Otimizar, e Reverter tudo a desfaz.", L"Incluir mesmo assim", L"Deixar como está",
                              [this, tid = i.id] { optIn.insert(tid); save(); }, nullptr, 0, true});
                }
                ui.text(i.name, {x + 68, y + 9, w - 320, 20}, 14.5f, na ? DIM : TEXT, Left, HEAD, 600);
                ui.para(desc, x + 68, y + 30, w - 340, 12.5f, DIM);
                float rx = x + w - 250;
                const wchar_t* im[] = {L"", L"Impacto baixo", L"Impacto médio", L"Impacto alto"};
                for (int k = 0; k < 3; k++) ui.fill({rx + k * 9.f, y + h / 2 + 1 - 4 * k, 6, 6 + 4.f * k}, k < i.impact ? VIOLET : OFF);
                ui.text(im[i.impact], {rx + 34, y + h / 2 - (i.reboot ? 18 : 10), 110, 20}, 12, DIM);
                if (i.reboot) ui.text(L"pede reinício", {rx + 34, y + h / 2, 110, 18}, 12, WARN);
                ui.text(i.active ? L"Já aplicado" : na ? L"" : L"Não aplicado", {x + w - 110, y, 94, h}, 13, i.active ? VOLT : DIM, Right, HEAD, 600);
                y += h + 6;
            }
            y += 14;
        }
        ui.text(L"Avaliados e deixados de fora", {x, y, w, 26}, 18, TEXT, Left, HEAD, 700);
        y += 32;
        for (auto& [n, why] : rejectedTechniques()) { ui.text(n, {x, y, w * .42f, 26}, 13.5f, TEXT); ui.text(why, {x + w * .44f, y, w * .56f, 26}, 13, DIM); y += 28; }
        content = y;
    }
    void pageBench(float x, float w) {
        auto st = benchState();
        if (benchSeen != st.completed) { bench = benchHistory(); benchSeen = st.completed; }
        int lvl;
        bool rb;
        std::vector<TestDisk> dk;
        { std::lock_guard l(mx); lvl = backup.level; rb = needReboot; dk = disks; }
        heading(L"Benchmark", L"Escolha o que testar e por quanto tempo. Cada componente é comparado antes e depois dos ajustes.", x, w);
        const bool free = !locked(), lasting = opt.pace == Pace::Endurance, custom = opt.pace == Pace::Custom;
        const bool showDisks = opt.parts[PartDisk] && !lasting && dk.size() > 1;
        float y = 92;
        const float lx = x + 20, cx = x + 128;
        const float gw = w - 148, col = gw / (float)PartCount;  // cinco colunas iguais, uma por componente
        ui.panel({x, y, w, 226.f + (showDisks ? 52 : 0) + (custom ? 40 : 0)});
        auto label = [&](const wchar_t* t, float h) { ui.text(t, {lx, y, 104, h}, 14, DIM, Left, HEAD, 600); };
        bool dirty = false;
        y += 14;
        label(L"Testar", 26);
        for (int i = 0; i < PartCount; i++) {
            const bool can = i != PartDisk || (!lasting && !dk.empty());
            if (ui.check("part" + std::to_string(i), cx + i * col, y + 2, opt.parts[i] && can, free && can, partName(i))) { opt.parts[i] = !opt.parts[i]; dirty = true; }
        }
        y += 40;
        if (custom) {
            label(L"Rodadas", 28);
            for (int i = 0; i < PartCount; i++) {
                const bool can = opt.parts[i] && (i != PartDisk || !dk.empty());
                int v = ui.stepper("rounds" + std::to_string(i), cx + i * col, y, opt.custom[i], i == PartDisk ? 1 : kMinRounds, kMaxRounds, free && can);
                if (v != opt.custom[i]) { opt.custom[i] = v; dirty = true; }
            }
            y += 40;
        }
        if (showDisks) {
            label(L"Discos", 26);
            for (size_t i = 0; i < dk.size(); i++) {
                const size_t at = opt.skipDisks.find(dk[i].letter);
                if (ui.check("disk" + std::to_string(i), cx + i * col, y + 2, at == std::wstring::npos, free, fmt(L"%c: %s", dk[i].letter, dk[i].ssd ? L"SSD" : L"HD"))) { if (at == std::wstring::npos) opt.skipDisks += dk[i].letter; else opt.skipDisks.erase(at, 1); dirty = true; }
                ui.text(dk[i].model, {cx + i * col + 30, y + 24, col - 40, 18}, 11.5f, DIM);
            }
            y += 52;
        }
        label(L"Duração", 36);
        int pc = ui.segments("pace", {cx, y, lasting ? col * 3 - 10 : gw, 36}, {L"Rápido", L"Preciso", L"Resistência", L"Personalizado"}, (int)opt.pace, free);
        if (pc != (int)opt.pace) { opt.pace = (Pace)pc; dirty = true; }
        if (lasting) {
            const int mins[] = {5, 10, 20};
            int was = opt.minutes >= 20 ? 2 : opt.minutes >= 10 ? 1 : 0, now = ui.segments("mins", {cx + col * 3, y, col * 2, 36}, {L"5 min", L"10 min", L"20 min"}, was, free);
            if (now != was) { opt.minutes = mins[now]; dirty = true; }
        }
        y += 46;
        label(L"Carga", 36);
        int p = ui.segments("preset", {cx, y, gw, 36}, {presetName(0), presetName(1), presetName(2)}, opt.preset, free);
        if (p != opt.preset) { opt.preset = p; dirty = true; }
        if (dirty) save();
        std::vector<TestDisk> use;
        for (auto& d : dk) if (opt.skipDisks.find(d.letter) == std::wstring::npos) use.push_back(d);
        bool any = false;
        for (int i = 0; i < PartCount; i++) any |= willTest(opt, i, use.size());
        y += 50;
        ui.line(lx, y, x + w - 20, y, LINE);
        y += 12;
        if (ui.button("runbench", {x + w - 250, y, 230, 44}, lvl ? L"Testar depois dos ajustes" : L"Testar antes dos ajustes", Primary, free && any, 15)) { opt.level = lvl; startBench(opt); }
        const wchar_t* what[] = {L"Bom para o uso normal. Logo após otimizar, o teste espera o Windows se acalmar.", L"Cinco rodadas: margem de erro menor, para notar ganhos pequenos.", L"Carga contínua em cada componente, para ver se o desempenho cai quando o PC esquenta.", L"Só se comparam testes com o mesmo número de rodadas."};
        auto span = [](int s) { return s < 60 ? fmt(L"%d s", s) : s % 60 ? fmt(L"%d min %d s", s / 60, s % 60) : fmt(L"%d min", s / 60); };
        const int sec = (int)std::ceil(benchSeconds(opt, use) / 5) * 5, hold = (int)std::ceil(settleSeconds());
        const bool waits = any && free && hold > 0;
        ui.text(waits ? L"Se iniciar agora, antes espera " + span(hold) + L" até o Windows se acalmar." : what[(int)opt.pace], {lx, y + 23, w - 300, 20}, 12.5f, waits ? WARN : DIM);
        ui.text(!any ? L"Marque ao menos um componente" : L"O teste leva cerca de " + span(sec), {lx, y, w - 300, 22}, 15, any ? TEXT : WARN, Left, HEAD, 600);
        y += 78;
        ui.panel({x, y, w, 72});
        ui.text(L"Passeio pela cidade", {lx, y + 12, w - 260, 24}, 16, TEXT, Left, HEAD, 700);
        ui.text(L"Cerca de 1 minuto a pé, de moto e em voo, na carga escolhida. Só para ver: não gera resultado.", {lx, y + 37, w - 260, 20}, 12.5f, DIM);
        if (ui.button("tour", {x + w - 210, y + 16, 190, 40}, L"Iniciar passeio", Secondary, free, 14)) { BenchOptions o = opt; o.tour = true; startBench(o); }
        y += 82;
        std::wstring msg = !st.message.empty() ? st.message : lasting ? L"Feche outros programas. O teste para sozinho se a GPU chegar a 90 °C ou a CPU a 100 °C, nos PCs em que há leitura de temperatura."
                         : L"Feche outros programas e rode o mesmo teste antes e depois. Cada disco testado recebe um arquivo temporário de 512 MB, apagado ao final.";
        y += ui.para(rb ? L"Reinicie o PC antes de medir: parte dos ajustes só vale depois disso." : msg, x, y, w, 13, rb ? WARN : DIM) + 14;
        const BenchResult *a[PartCount], *b[PartCount];
        bool some = false;
        for (int i = 0; i < PartCount; i++) { a[i] = pickResult(bench, i, false, opt); b[i] = pickResult(bench, i, true, opt); some |= a[i] || b[i]; }
        if (!some) {
            ui.panel({x, y, w, 150});
            ui.text(L"Nenhum resultado nesta duração e carga", {x, y + 42, w, 28}, 18, TEXT, Center, HEAD, 600);
            ui.text(L"O primeiro teste cria a referência; o segundo, depois de otimizar, mostra o ganho.", {x, y + 76, w, 22}, 13, DIM, Center);
            y += 166;
        } else if (lasting) y = enduranceResults(a, b, x, y, w);
        else y = benchResults(a, b, x, y, w);
        if (!bench.empty()) y = benchLog(x, y, w);
        content = std::max(y, 420.f);
    }
    float enduranceResults(const BenchResult* const* a, const BenchResult* const* b, float x, float y, float w) {
        ui.text(L"Desempenho ao longo do tempo", {x, y, w, 26}, 18, TEXT, Left, HEAD, 700);
        y += 34;
        for (int part : {PartGpu, PartGame, PartCpu, PartRam}) {
            auto of = [&](const BenchResult* r) -> const Endure* { if (r) for (auto& e : r->endure) if (e.part == part) return &e; return nullptr; };
            const Endure *ea = of(a[part]), *eb = of(b[part]);
            if (!ea && !eb) continue;
            ui.panel({x, y, w, 196});
            ui.text(partName(part), {x + 20, y + 10, 260, 24}, 16, TEXT, Left, HEAD, 700);
            float yy = y + 40;
            for (auto* e : {ea, eb}) {
                if (!e) continue;
                const float dv = e->first > 0 ? (e->last / e->first - 1) * 100 : 0;
                ui.fill({x + 20, yy + 9, 12, 4}, e == ea ? VIOLET : VOLT);
                ui.text(e == ea ? L"Antes dos ajustes" : L"Depois dos ajustes", {x + 40, yy, 220, 22}, 12.5f, DIM);
                ui.text(fmt(L"%.0f para %.0f %s", e->first, e->last, partUnit(part)), {x + 20, yy + 20, 200, 24}, 16, TEXT, Left, HEAD, 700);
                ui.text(fmt(L"%+.1f%%", dv), {x + 216, yy + 20, 76, 24}, 16, dv <= -5 ? BAD : DIM, Right, HEAD, 700);
                ui.text(e->tempMax < 0 ? L"Temperatura sem leitura" : fmt(L"Até %d °C", e->tempMax) + (e->hot ? L", interrompido" : L""), {x + 20, yy + 43, 270, 20}, 12.5f, e->hot ? BAD : DIM);
                yy += 72;
            }
            // Em % do início, para que antes e depois caibam no mesmo gráfico.
            R pl{x + 360, y + 24, w - 380, 134};
            float lo = 90, hi = 105, end = 1;
            for (auto* e : {ea, eb}) if (e && e->first > 0) { end = std::max(end, e->secs); for (float v : e->laps) { lo = std::min(lo, v / e->first * 100 - 2); hi = std::max(hi, v / e->first * 100 + 2); } }
            auto at = [&](float v) { return pl.y + pl.h * (hi - v) / (hi - lo); };
            for (float v : {100.f, lo}) { ui.line(pl.x, at(v), pl.x + pl.w, at(v), LINE); ui.text(fmt(L"%.0f%%", v), {pl.x - 52, at(v) - 9, 46, 18}, 11.5f, DIM, Right); }
            for (auto* e : {ea, eb}) {
                if (!e || e->first <= 0 || e->laps.size() < 2) continue;
                std::vector<D2D1_POINT_2F> pt;
                for (size_t i = 0; i < e->laps.size(); i++) pt.push_back({pl.x + pl.w * (e->secs / end) * i / (e->laps.size() - 1.f), at(e->laps[i] / e->first * 100)});
                ui.poly(pt, e == ea ? VIOLET : VOLT, 1, false, false, 1.8f);
            }
            ui.text(L"Início", {pl.x, pl.y + pl.h + 6, 80, 18}, 12, DIM);
            ui.text(L"% do desempenho inicial", {pl.x, pl.y + pl.h + 6, pl.w, 18}, 12, DIM, Center);
            ui.text(end >= 60 ? fmt(L"%.0f min", end / 60) : fmt(L"%.0f s", end), {pl.x + pl.w - 80, pl.y + pl.h + 6, 80, 18}, 12, DIM, Right);
            y += 208;
            for (auto& f : enduranceFindings(eb ? *b[part] : *a[part])) if (f.title.rfind(std::wstring(partName(part)) + L":", 0) == 0) y += finding(f, x, y, w) + 14;
        }
        return y;
    }
    float benchResults(const BenchResult* const* a, const BenchResult* const* b, float x, float y, float w) {
        const float cw = (w - 40) / 3;
        if (a[PartGpu] || b[PartGpu] || a[PartCpu] || b[PartCpu] || a[PartGame] || b[PartGame]) {
            ui.panel({x, y, w, 214});
            float top = 1;
            for (int s = 0; s < 3; s++) for (auto* r : {a[s], b[s]}) if (r) top = std::max(top, r->phase[s]);
            const wchar_t* names[] = {L"Placa de vídeo", L"Processador", L"Jogo completo"};
            for (int s = 0; s < 3; s++) {
                const float cx = x + 20 + s * cw, bw = cw - 110;
                ui.text(names[s], {cx, y + 12, cw - 20, 22}, 14, DIM, Left, HEAD, 600);
                auto row = [&](const BenchResult* r, float yy, UINT32 col, const wchar_t* l) {
                    ui.text(l, {cx, yy, 60, 26}, 12.5f, DIM);
                    if (r) ui.fill({cx + 52, yy + 5, std::max(2.f, (bw - 10) * ui.ease("b" + std::to_string(s) + (r == a[s] ? "a" : "b"), r->phase[s] / top, .12f)), 16}, col);
                    ui.text(r ? fmt(L"%.0f", r->phase[s]) : L"--", {cx + 52 + bw, yy, 52, 26}, 17, TEXT, Left, HEAD, 700);
                };
                row(a[s], y + 40, VIOLET, L"Antes");
                row(b[s], y + 70, VOLT, L"Depois");
                if (a[s] && b[s] && a[s]->phase[s] > 0) {
                    const float dv = (b[s]->phase[s] / a[s]->phase[s] - 1) * 100, mg = margin(a[s]->phaseNoise[s], b[s]->phaseNoise[s], a[s]->rounds[s], 3);
                    const bool in = std::fabs(dv) <= mg;
                    ui.text(in ? L"Sem diferença" : fmt(L"%+.1f%%", dv), {cx, y + 100, cw - 20, 34}, in ? 20.f : 26.f, in ? DIM : dv > 0 ? VOLT : BAD, Left, HEAD, 700);
                    ui.text(in ? fmt(L"%+.1f%%, dentro da margem de erro (±%.1f%%)", dv, mg) : (dv > 0 ? L"ganho medido" : L"perda medida") + fmt(L" (±%.1f%%)", mg), {cx, y + 134, cw - 20, 20}, 12.5f, DIM);
                }
                auto low = [&](const wchar_t* n, const float (BenchResult::*v)[3], float mg, float yy) {
                    const float va = a[s] ? (a[s]->*v)[s] : 0, vb = b[s] ? (b[s]->*v)[s] : 0;
                    if (va <= 0 && vb <= 0) return;
                    const float dv = va > 0 && vb > 0 ? (vb / va - 1) * 100 : 0;
                    ui.text(std::wstring(n) + (va > 0 && vb > 0 ? fmt(L": %.0f para %.0f, ", va, vb) + (std::fabs(dv) <= mg ? L"sem diferença" : dv > 0 ? L"ganho" : L"perda") : fmt(L": %.0f FPS", std::max(va, vb))), {cx, yy, cw - 20, 20}, 12.5f, TEXT);
                };
                // Os quadros mais lentos são poucos: repetir o mesmo teste, sem mudar nada, já muda estes números assim.
                low(L"1% low", &BenchResult::phaseLow1, 12, y + 160);
                low(L"0,1% low", &BenchResult::phaseLow01, 40, y + 180);
            }
            y += 228;
        }
        // Gargalo
        const BenchResult* r = b[PartGame] ? b[PartGame] : a[PartGame];
        ui.text(L"Gargalo do sistema", {x, y, w, 26}, 18, TEXT, Left, HEAD, 700);
        y += 34;
        if (!r) y += finding({Severity::Info, L"Ainda sem diagnóstico", L"Teste com \"Jogo completo\" marcado para descobrir o gargalo: só essa cena compara CPU e GPU fazendo o mesmo trabalho."}, x, y, w) + 8;
        else {
            auto dg = busy ? std::vector<Finding>{} : diagnose(gameOnly(*r), systemInfo());
            for (auto& f : dg) y += finding(f, x, y, w) + 8;
            float topCap = r->cpuFps;
            for (auto& q : r->caps) topCap = std::max(topCap, q.fps);
            ui.panel({x, y, w, 158});
            ui.text(L"Quanto cada parte sustenta na cena \"jogo completo\"", {x + 20, y + 8, w - 40, 22}, 14, TEXT, Left, HEAD, 600);
            auto cap = [&](int k, const std::wstring& n, float v, UINT32 col) {
                float yy = y + 36 + k * 28;
                ui.text(n, {x + 20, yy, 210, 24}, 13, DIM);
                if (v > 0) ui.fill({x + 236, yy + 5, std::max(2.f, (w - 340) * v / topCap), 14}, col);
                ui.text(v > 0 ? fmt(L"%.0f FPS", v) : L"não medido", {x + w - 96, yy, 80, 24}, 14, TEXT, Right, HEAD, 600);
            };
            cap(0, L"CPU, em qualquer resolução", r->cpuFps, CYAN);
            for (int i = 0; i < 3; i++) cap(i + 1, fmt(L"GPU em %d x %d", r->caps[i].w, r->caps[i].h) + (i == r->nativeCap ? L" (monitor)" : L""), r->caps[i].fps, i == r->nativeCap ? VOLT : VOLT2);
            y += 172;
        }
        // Medidas isoladas, antes e depois
        if (a[PartCpu] || b[PartCpu] || a[PartRam] || b[PartRam] || a[PartDisk] || b[PartDisk]) {
            ui.text(L"CPU, RAM e discos", {x, y, w, 26}, 18, TEXT, Left, HEAD, 700);
            y += 32;
            auto line = [&](const std::wstring& n, float va, float vb, const wchar_t* f, bool lower, float mg, bool head = false) {
                if (!head && va <= 0 && vb <= 0) return;
                ui.text(n, {x, y, w * .44f, 24}, 13.5f, head ? DIM : TEXT);
                ui.text(head ? L"Antes" : va > 0 ? fmt(f, va) : L"", {x + w * .46f, y, w * .17f, 24}, 13.5f, head ? DIM : TEXT, Right);
                ui.text(head ? L"Depois" : vb > 0 ? fmt(f, vb) : L"", {x + w * .64f, y, w * .17f, 24}, 13.5f, head ? DIM : TEXT, Right);
                float dv = va > 0 && vb > 0 ? (vb / va - 1) * 100 : 0;
                bool in = std::fabs(dv) <= mg;
                ui.text(head ? L"Diferença" : va > 0 && vb > 0 ? in ? std::wstring(L"igual") : fmt(L"%+.1f%%", dv) : L"", {x + w * .82f, y, w * .18f, 24}, 13.5f, head || in ? DIM : (dv > 0) != lower ? VOLT : BAD, Right);
                y += 26;
            };
            line(L"", 0, 0, L"", false, 0, true);
            auto part = [&](int k, const wchar_t* n, float PartScores::*v, const wchar_t* f, bool lower) {
                const BenchResult *p = a[k], *q = b[k];
                line(n, p ? p->parts.*v : 0, q ? q->parts.*v : 0, f, lower, margin(p ? p->parts.noise : 0, q ? q->parts.noise : 0, plannedRounds(opt, k), 3));
            };
            part(PartCpu, L"CPU, um núcleo (tarefas/s)", &PartScores::cpu1, L"%.0f", false);
            part(PartCpu, L"CPU, todos os núcleos (tarefas/s)", &PartScores::cpuN, L"%.0f", false);
            part(PartRam, L"RAM, leitura", &PartScores::ramGBs, L"%.1f GB/s", false);
            part(PartRam, L"RAM, resposta (menor é melhor)", &PartScores::ramNs, L"%.0f ns", true);
            PartScores latest;  // o último resultado de cada componente, para as observações abaixo
            if (auto* q = b[PartRam] ? b[PartRam] : a[PartRam]) { latest.ramGBs = q->parts.ramGBs; latest.ramNs = q->parts.ramNs; }
            for (wchar_t c = L'A'; c <= L'Z'; c++) {
                auto of = [&](bool after) { const BenchResult* q = pickResult(bench, PartDisk, after, opt, c); if (q) for (auto& d : q->parts.disks) if (d.letter == c) return d; return DiskScore{}; };
                const DiskScore p = of(false), q = of(true);
                if (!p.letter && !q.letter) continue;
                latest.disks.push_back(q.letter ? q : p);
                auto three = [&](const wchar_t* n, float DiskScore::*v, const wchar_t* f) { line(fmt(L"Disco %c, ", c) + n, p.*v, q.*v, f, false, 10); };
                three(L"leitura contínua", &DiskScore::seq, L"%.0f MB/s"); three(L"blocos pequenos", &DiskScore::rnd, L"%.1f MB/s"); three(L"carregamento de jogo", &DiskScore::stream, L"%.0f MB/s");
            }
            y += 10;
            BenchResult only;
            only.parts = latest;
            if (!busy) for (auto& f : diagnose(only, systemInfo())) y += finding(f, x, y, w) + 8;
            y += 8;
        }
        // Gráfico das cenas
        std::vector<int> sc;
        for (int s = 0; s < 3; s++) if (a[s] || b[s]) sc.push_back(s);
        if (sc.empty()) return y;
        std::wstring us;
        auto pct = [](int v) { return v < 0 ? std::wstring(L"--") : fmt(L"%d%%", v); };
        const wchar_t* ph[] = {L"Placa de vídeo", L"Processador", L"Jogo completo"};
        for (int s : sc) { auto* q = b[s] ? b[s] : a[s]; us += (us.empty() ? L"Uso médio de GPU e CPU: " : L"; ") + std::wstring(ph[s]) + L" " + pct(q->gpuLoad[s]) + L" e " + pct(q->cpuLoad[s]); }
        ui.text(us + L".", {x, y, w, 22}, 12.5f, DIM);
        y += 30;
        ui.panel({x, y, w, 190});
        ui.text(L"FPS ao longo do teste", {x + 20, y + 10, 300, 22}, 14, TEXT, Left, HEAD, 600);
        ui.fill({x + w - 160, y + 17, 12, 4}, VIOLET); ui.text(L"Antes", {x + w - 142, y + 10, 50, 18}, 12, DIM);
        ui.fill({x + w - 84, y + 17, 12, 4}, VOLT); ui.text(L"Depois", {x + w - 66, y + 10, 50, 18}, 12, DIM);
        float mxv = 1;
        for (int s : sc) for (auto* q : {a[s], b[s]}) if (q) for (float v : phaseSeries(*q, s)) mxv = std::max(mxv, v);
        R pl{x + 58, y + 40, w - 78, 116};
        for (int i = 0; i <= 2; i++) { float yy = pl.y + pl.h * i / 2; ui.line(pl.x, yy, pl.x + pl.w, yy, LINE); ui.text(fmt(L"%.0f", mxv * (1 - i / 2.f)), {x + 8, yy - 9, 42, 18}, 11.5f, DIM, Right); }
        const float each = pl.w / sc.size();
        for (size_t i = 0; i < sc.size(); i++) {
            const int s = sc[i];
            const float gx = pl.x + each * i;
            ui.text(ph[s], {gx, pl.y + pl.h + 6, each, 18}, 12, DIM, Center);
            if (i) ui.line(gx, pl.y, gx, pl.y + pl.h, LINE);
            for (auto* q : {a[s], b[s]}) {
                if (!q) continue;
                auto v = phaseSeries(*q, s);
                std::vector<D2D1_POINT_2F> pt;
                for (size_t j = 0; j < v.size(); j++) pt.push_back({gx + each * (j + .5f) / v.size(), pl.y + pl.h * (1 - v[j] / mxv)});
                ui.poly(pt, q == a[s] ? VIOLET : VOLT, 1, false, false, 1.8f);
            }
        }
        return y + 208;
    }
    // Diferença mínima que conta como real: a incerteza dos dois testes, com um piso para a variação entre execuções.
    static float margin(float na, float nb, int rounds, float base) { return std::max(rounds >= 5 ? base * 2 / 3 : base, std::hypot(na, nb)); }
    // RAM e discos aparecem em seção própria.
    static BenchResult gameOnly(BenchResult r) { r.parts = {}; return r; }
    void askDelete(std::set<std::wstring> which, bool all) {
        int used = 0;
        for (auto& r : bench) used += which.count(r.when) && inComparison(bench, r);
        std::wstring body = which.size() == 1 ? L"O teste será apagado definitivamente." : fmt(L"%zu testes serão apagados definitivamente.", which.size());
        if (all) body += L" As comparações de antes e depois recomeçam do zero.";
        else if (used) body += (which.size() == 1 ? std::wstring(L" Ele está") : used == 1 ? std::wstring(L" Um deles está") : fmt(L" %d deles estão", used)) + L" em uso na comparação de antes e depois. No lugar entra o teste anterior equivalente, se houver.";
        body += L"\n\nOs ajustes aplicados e o backup do sistema não mudam.";
        ask({all ? L"Excluir todo o histórico?" : L"Excluir os testes selecionados?", body, L"Excluir", L"Cancelar", [this, which] {
                 if (deleteBench(which)) { benchSeen = -1; picked.clear(); benchNote.clear(); }
                 else benchNote = L"Não foi possível gravar o histórico em disco. Nada foi excluído.";
             }, nullptr, 0, true});
    }
    float benchLog(float x, float y, float w) {
        const bool free = !locked();
        std::erase_if(picked, [&](auto& p) { return std::none_of(bench.begin(), bench.end(), [&](auto& r) { return r.when == p; }); });
        ui.text(L"Histórico", {x, y, 200, 30}, 18, TEXT, Left, HEAD, 700);
        if (ui.button("delall", {x + w - 130, y, 130, 30}, L"Excluir todos", Secondary, free, 13)) { std::set<std::wstring> every; for (auto& r : bench) every.insert(r.when); askDelete(every, true); }
        if (ui.button("delsel", {x + w - 330, y, 190, 30}, picked.empty() ? L"Excluir selecionados" : fmt(L"Excluir selecionados (%zu)", picked.size()), Secondary, free && !picked.empty(), 13)) askDelete(picked, false);
        y += 38;
        if (!benchNote.empty()) { ui.text(benchNote, {x, y, w, 22}, 13, BAD); y += 26; }
        const float cx = x + 34, cw = w - 34;
        auto row = [&](std::initializer_list<std::wstring> v, UINT32 col) { float xs[] = {0, .17f, .27f, .43f, .59f, .85f, 1}; int i = 0; for (auto& s : v) { ui.text(s, {cx + cw * xs[i], y, cw * (xs[i + 1] - xs[i]) - 8, 24}, 13, col); i++; } y += 28; };
        if (ui.check("pickall", x, y + 1, picked.size() == bench.size(), free)) { const bool clear = picked.size() == bench.size(); picked.clear(); if (!clear) for (auto& r : bench) picked.insert(r.when); }
        row({L"Data", L"Nível", L"Carga", L"Duração", L"FPS: GPU / CPU / jogo", L"GPU e CPU, máx."}, DIM);
        for (auto i = bench.rbegin(); i != bench.rend(); ++i) {
            // Fora da tela só conta a altura: o histórico pode ser longo.
            if (y + 28 < ui.clip.y || y > ui.clip.y + ui.H) { y += 28; continue; }
            const bool on = picked.count(i->when) > 0;
            if (ui.check("pick" + toUtf8(i->when), x, y + 1, on, free)) { if (on) picked.erase(i->when); else picked.insert(i->when); }
            int lo = 99, hi = 0;
            for (int k = 0; k < PartDisk; k++) if (i->rounds[k]) { lo = std::min(lo, i->rounds[k]); hi = std::max(hi, i->rounds[k]); }
            if (!hi) lo = hi = i->rounds[PartDisk];
            std::wstring dur = i->version < 2 ? L"cena antiga" : i->minutes && std::any_of(i->endure.begin(), i->endure.end(), [](auto& e) { return !e.circuit && (e.part == PartGpu || e.part == PartGame); }) ? fmt(L"%d min, cena antiga", i->minutes) : i->minutes ? fmt(L"Resistência, %d min", i->minutes) : (lo == hi ? fmt(L"%d %s", hi, hi == 1 ? L"rodada" : L"rodadas") : fmt(L"%d a %d rodadas", lo, hi)) + (i->rounds[PartGame] && !i->flow ? L", antiga" : L""), fps;
            if (i->minutes) for (auto& e : i->endure) fps += (fps.empty() ? L"" : L"; ") + std::wstring(partName(e.part)) + fmt(L" %+.0f%%", e.first > 0 ? (e.last / e.first - 1) * 100 : 0);
            else if (i->phase[0] + i->phase[1] + i->phase[2] <= 0) fps = i->rounds[PartRam] && i->rounds[PartDisk] ? L"só RAM e discos" : i->rounds[PartRam] ? L"só RAM" : L"só discos";
            else for (int s = 0; s < 3; s++) fps += (s ? L" / " : L"") + (i->phase[s] > 0 ? fmt(L"%.0f", i->phase[s]) : std::wstring(L"--"));
            auto deg = [](int v) { return v < 0 ? std::wstring(L"--") : fmt(L"%d °C", v); };
            row({i->when.substr(0, 16), levelName(i->level), presetName(i->preset), dur, fps, deg(i->gpuTemp) + L" / " + deg(i->cpuTemp)}, TEXT);
        }
        return y;
    }
    void ladder(R r, const wchar_t* title, const std::vector<Point>& p) {
        ui.panel(r);
        ui.text(title, {r.x + 16, r.y + 8, r.w - 32, 22}, 14, TEXT, Left, HEAD, 600);
        if (p.empty()) { ui.text(L"Sem busca nesta sessão", {r.x, r.y + r.h / 2 - 6, r.w, 22}, 13, DIM, Center); return; }
        int lo = p[0].offset, hi = lo + 1;
        for (auto& q : p) { lo = std::min(lo, q.offset); hi = std::max(hi, q.offset); }
        float bw = std::min(34.f, (r.w - 32) / p.size());
        for (size_t i = 0; i < p.size(); i++) {
            float h = 12 + (r.h - 84) * (p[i].offset - lo) / (float)(hi - lo), bx = r.x + 16 + i * bw;
            ui.fill({bx, r.y + r.h - 28 - h, bw - 4, h}, p[i].ok ? VOLT : BAD);
            if (bw > 24 || i + 1 == p.size() || !p[i].ok) ui.text(fmt(L"%+d", p[i].offset), {bx - 8, r.y + r.h - 25, bw + 12, 18}, 10.5f, DIM, Center);
        }
    }
    void pageLab(float x, float w) {
        LabState st = labState();
        if (labWas != st.running) { labWas = st.running; if (!st.running) labs = labHistory(); lastOffsets = -100; }
        if (nowSeconds() - lastOffsets > 5) {
            nv::Offset c, m;
            auto& g = systemInfo().gpus;
            hasOffsets = !g.empty() && g[0].vendor == 0x10DE && nv::getOffset(nv::Clock::Core, c) && nv::getOffset(nv::Clock::Memory, m);
            offCore = c.current; offMem = m.current; lastOffsets = nowSeconds();
        }
        heading(L"Overclock", L"Encontra o ponto ideal sem alterar tensão. O limite é o primeiro erro; depois o app recua até os erros pararem.", x, w);
        bool lock = locked();
        float cw = (w - 28) / 3, y = 96;
        R c1{x, y, cw, 206}, c2{x + cw + 14, y, cw, 206}, c3{x + 2 * (cw + 14), y, cw, 206};
        for (auto& c : {c1, c2, c3}) ui.panel(c);
        auto title = [&](R c, const wchar_t* t, const std::wstring& s) { ui.text(t, {c.x + 16, c.y + 12, cw - 32, 24}, 17, TEXT, Left, HEAD, 700); ui.para(s, c.x + 16, c.y + 40, cw - 32, 12.5f, DIM); };
        title(c1, L"GPU e VRAM", hasOffsets ? fmt(L"Busca automática, de 6 a 12 minutos. Teto de +225 MHz na GPU e +1000 na VRAM. Agora: %+d e %+d MHz.", offCore, offMem) : L"A busca automática exige placa NVIDIA. O teste de estabilidade funciona em qualquer placa.");
        title(c2, L"CPU", L"Carga em todos os núcleos e depois em um por vez. Aponta qual núcleo errou. O clock é ajustado na BIOS; repita o teste após cada passo.");
        title(c3, L"RAM", L"Grava e confere padrões em 70% da memória livre, e mede banda e latência. Frequência e tempos são ajustados na BIOS.");
        const double mins[] = {1, 5, 30};
        auto start = [&](Test t) { labStart(t, mins[minutes]); };
        if (ui.button("ocgpu", {c1.x + 16, c1.y + 116, cw - 32, 36}, L"Buscar ponto ideal", Primary, !lock && hasOffsets))
            ask({L"Iniciar a busca de overclock?", L"O app vai subir o clock da GPU e da VRAM em pequenos passos até aparecer um erro. A tensão e o limite de energia não mudam.\n\nPerto do limite a tela pode piscar ou o PC pode travar. Salve seus trabalhos, feche os jogos e pause o MSI Afterburner. Um reinício sempre volta ao clock de fábrica.", L"Começar", L"Agora não", [this] { labStart(Test::Gpu, 1); }});
        if (ui.button("chkgpu", {c1.x + 16, c1.y + 158, cw - 32, 34}, L"Testar estabilidade atual", Secondary, !lock)) start(Test::GpuCheck);
        if (ui.button("chkcpu", {c2.x + 16, c2.y + 158, cw - 32, 34}, L"Testar CPU", Secondary, !lock)) start(Test::Cpu);
        if (ui.button("chkram", {c3.x + 16, c3.y + 158, cw - 32, 34}, L"Testar RAM", Secondary, !lock)) start(Test::Ram);
        y += 220;
        ui.text(L"Duração dos testes", {x, y, 140, 34}, 13.5f, DIM);
        minutes = ui.segments("mins", {x + 140, y, 330, 34}, {L"1 min", L"5 min", L"30 min"}, minutes, !lock);
        int sc, sm;
        if (!st.running && hasOffsets && labSavedClocks(sc, sm)) {
            bool act = sc == offCore && sm == offMem;
            if (ui.button("apply", {x + w - 300, y - 2, 300, 38}, act ? L"Ponto ideal ativo" : fmt(L"Aplicar GPU %+d e VRAM %+d MHz", sc, sm), Primary, !lock && !act)) {
                std::wstring e;
                if (labApplyClocks(sc, sm, e)) setNote(1, L"Clocks aplicados até o próximo reinício. \"Reverter tudo\" também os desfaz.");
                else setNote(3, L"Clocks não aplicados: " + e);
                lastOffsets = -100;
                run([] {});
            }
        }
        y += 50;
        if (st.running) {
            ui.text(st.step, {x, y, w - 130, 24}, 14, TEXT);
            ui.bar({x, y + 30, w - 130, 6}, st.progress, VOLT);
            if (ui.button("stop", {x + w - 110, y, 110, 38}, L"Parar", Danger)) labCancel();
            y += 54;
        } else {
            std::wstring v = st.verdict;
            int sev = st.severity;
            if (v.empty()) { std::lock_guard l(mx); v = note; sev = noteSev; }
            if (!v.empty()) {
                UINT32 c = sev == 1 ? VOLT : sev == 2 ? WARN : sev == 3 ? BAD : DIM;
                float h = ui.para(v, 0, 0, w - 40, 14, TEXT, false) + 24;
                ui.panel({x, y, w, h}, PANEL, c, 10);
                ui.para(v, x + 20, y + 12, w - 40, 14, TEXT);
                y += h + 14;
            }
        }
        if (!st.coreScore.empty()) {
            ui.panel({x, y, w, 150});
            ui.text(L"Desempenho por núcleo em boost", {x + 16, y + 8, w, 22}, 14, TEXT, Left, HEAD, 600);
            float top = std::max(1.f, *std::max_element(st.coreScore.begin(), st.coreScore.end())), bw = std::min(90.f, (w - 32) / st.coreScore.size());
            for (size_t i = 0; i < st.coreScore.size(); i++) {
                float h = 74 * st.coreScore[i] / top, bx = x + 16 + i * bw;
                bool bad = st.coreErrors[i] > 0;
                ui.fill({bx, y + 122 - h, bw - 6, h}, bad ? BAD : CYAN);
                ui.text(bad ? fmt(L"%zu: erro", i) : fmt(L"%zu", i), {bx, y + 125, bw - 6, 18}, 11.5f, bad ? BAD : DIM, Center);
            }
            y += 164;
        } else {
            ladder({x, y, (w - 14) / 2, 170}, L"Passos da GPU (MHz)", st.core);
            ladder({x + (w + 14) / 2, y, (w - 14) / 2, 170}, L"Passos da VRAM (MHz)", st.mem);
            y += 184;
        }
        if (!labs.empty()) {
            ui.text(L"Histórico para comparar configurações", {x, y, w, 26}, 18, TEXT, Left, HEAD, 700);
            y += 32;
            int n = 0;
            for (auto& r : labs) {
                if (n++ == 10) break;
                float h = std::max(22.f, ui.para(r.result, 0, 0, w * .56f, 13, TEXT, false));
                ui.text(r.when.substr(0, 16), {x, y, w * .15f, 20}, 13, DIM);
                ui.text(r.test + L", " + r.config, {x + w * .16f, y, w * .26f, 20}, 13, DIM);
                ui.para(r.result, x + w * .44f, y + 1, w * .56f, 13, TEXT);
                y += h + 10;
            }
        }
        content = y;
    }
    void pageOverlay(float x, float w) {
        heading(L"Overlay", L"FPS e temperaturas sobre o jogo, sem injetar nada nele. Funciona em janela, sem borda e na tela cheia moderna.", x, w);
        ui.panel({x, 96, w, 74}, PANEL, ov.enabled ? VOLT : LINE);
        ui.text(ov.enabled ? L"Overlay ligado" : L"Overlay desligado", {x + 76, 108, w - 100, 26}, 18, TEXT, Left, HEAD, 700);
        std::wstring e = overlayError();
        ui.text(e.empty() ? L"Atalho em qualquer lugar: Ctrl + Shift + F10" : e, {x + 76, 134, w - 100, 22}, 13, e.empty() ? DIM : BAD);
        bool ch = false;
        if (ui.toggle("ov", x + 20, 122, ov.enabled)) { ov.enabled = !ov.enabled; ch = true; }
        float y = 186;
        const Sensors s = sensorsNow();
        ui.text(L"O que mostrar", {x, y, w, 26}, 18, TEXT, Left, HEAD, 700);
        y += 34;
        // Três colunas de mesma altura; a última reúne os grupos menores.
        const float cw = (w - 28) / 3;
        const int column[] = {0, 1, 2, 2, 2};
        float yy[3];
        for (int c = 0; c < 3; c++) { ui.panel({x + c * (cw + 14), y, cw, 366}); yy[c] = y + 14; }
        int group = -1;
        for (size_t i = 0; i < overlayItems().size(); i++) {
            const OverlayItem& t = overlayItems()[i];
            const int c = column[t.group];
            const float ix = x + c * (cw + 14) + 20;
            if (t.group != group) {
                if (group >= 0 && column[group] == c) yy[c] += 8;
                group = t.group;
                ui.text(kOverlayGroups[group], {ix, yy[c], cw - 40, 22}, 13, DIM, Left, HEAD, 600);
                yy[c] += 28;
            }
            const bool can = t.available(s);
            if (ui.toggle("o" + std::to_string(i), ix, yy[c], ov.*t.on)) { ov.*t.on = !(ov.*t.on); ch = true; }
            ui.text(t.name, {ix + 52, yy[c] - 2, cw - 92, 26}, 14, can ? TEXT : DIM);
            if (!can) ui.text(L"sem leitura", {ix, yy[c] - 2, cw - 40, 26}, 11.5f, DIM, Right);
            yy[c] += c == 2 ? 34 : 38;
        }
        y += 366;
        ui.text(L"\"Sem leitura\": este PC não informa o dado agora, e a linha não aparece no overlay ou fica sem valor.", {x, y + 6, w, 20}, 12.5f, DIM);
        y += 40;
        ui.text(L"Posição e aparência", {x, y, w, 26}, 18, TEXT, Left, HEAD, 700);
        y += 34;
        ui.panel({x, y, w, 92});
        const float rw = (w - 40 - 28) / 3, wide = 24;  // o primeiro seletor tem opções mais longas
        auto seg = [&](int c, const char* id, const wchar_t* n, std::vector<std::wstring> o, int cur) {
            const float rx = x + 20 + c * (rw + 14) + (c ? wide * (3 - c) / 2 : 0), rw2 = rw + (c ? -wide / 2 : wide);
            ui.text(n, {rx, y + 12, rw2, 20}, 13, DIM);
            int r = ui.segments(id, {rx, y + 38, rw2, 36}, o, cur);
            if (r != cur) ch = true;
            return r;
        };
        ov.corner = seg(0, "corner", L"Canto da tela", {L"Sup. esq.", L"Sup. dir.", L"Inf. esq.", L"Inf. dir."}, ov.corner);
        const int sc[] = {80, 100, 125, 150}, op[] = {40, 60, 80, 100};
        auto idx = [](const int* v, int n) { int b = 0; for (int i = 0; i < 4; i++) if (std::abs(v[i] - n) < std::abs(v[b] - n)) b = i; return b; };
        ov.scale = sc[seg(1, "scale", L"Tamanho", {L"80%", L"100%", L"125%", L"150%"}, idx(sc, ov.scale))];
        ov.opacity = op[seg(2, "opac", L"Opacidade do fundo", {L"40%", L"60%", L"80%", L"100%"}, idx(op, ov.opacity))];
        y += 106;
        y += ui.para(s.cpuTemp >= 0 ? L"Temperatura da CPU lida por " + s.cpuTempSource + L"." : L"O Windows não informa a temperatura da CPU sozinho. Abra o MSI Afterburner, HWiNFO ou Core Temp, ou instale o PawnIO com o módulo da sua CPU na pasta \"modules\".", x, y, w, 13, DIM);
        if (ch) { overlayConfigure(ov); save(); }
        content = y + 10;
    }

    void pageTheme(float x, float w) {
        heading(L"Aparência", L"As cores do aplicativo. O overlay mantém o fundo escuro em todos os temas, para ser legível sobre o jogo.", x, w);
        const float cw = (w - 28) / 3, ch = 214;
        for (int i = 0; i <= kThemeWindows; i++) {
            const R c{x + i % 3 * (cw + 14), 96 + i / 3 * (ch + 14), cw, ch};
            bool over;
            if (ui.hit("theme" + std::to_string(i), c, true, &over) && theme != i) { theme = i; paintTheme(); save(); }
            const bool sel = theme == i;
            ui.panel(c, sel ? PICK : PANEL, sel ? VOLT : over ? VIOLET : LINE);
            // Miniatura com as cores do próprio tema; "Seguir o Windows" mostra metade de cada.
            const R p{c.x + 16, c.y + 16, cw - 32, 112};
            const int halves = i == kThemeWindows ? 2 : 1;
            for (int h = 0; h < halves; h++) {
                const Theme& t = kThemes[i == kThemeWindows ? (h ? 2 : 1) : i];
                const R q{p.x + h * p.w / halves, p.y, p.w / halves, p.h};
                ui.fill(q, t.bg);
                ui.fill({q.x, q.y, q.w * .24f, q.h}, t.side);
                for (int k = 0; k < 3; k++) ui.fill({q.x + 8, q.y + 14 + k * 14.f, q.w * .24f - 16, 4}, k ? t.dim : t.accent);
                const R b{q.x + q.w * .24f + 10, q.y + 12, q.w * .76f - 20, q.h - 24};
                ui.fill(b, t.panel);
                ui.fill({b.x + 10, b.y + 12, b.w * .5f, 6}, t.text);
                ui.fill({b.x + 10, b.y + 26, b.w * .7f, 4}, t.dim);
                ui.fill({b.x + 10, b.y + b.h - 28, b.w * .4f, 16}, t.accent);
                ui.fill({b.x + 16 + b.w * .4f, b.y + b.h - 28, b.w * .25f, 16}, t.violet);
            }
            ui.poly({{p.x, p.y}, {p.x + p.w, p.y}, {p.x + p.w, p.y + p.h}, {p.x, p.y + p.h}}, LINE, 1, false);
            ui.text(i == kThemeWindows ? L"Seguir o Windows" : kThemes[i].name, {c.x + 16, c.y + 138, cw - 110, 24}, 17, TEXT, Left, HEAD, 700);
            if (sel) ui.text(L"Em uso", {c.x + 16, c.y + 138, cw - 32, 24}, 13, VOLT, Right, HEAD, 600);
            ui.para(i == kThemeWindows ? L"Alterna entre Claro e Escuro junto com o sistema." : kThemes[i].desc, c.x + 16, c.y + 166, cw - 32, 12.5f, DIM);
        }
        content = 96 + 2 * (ch + 14);
    }

    // ---------- diálogo ----------
    void ask(Modal m) { modal = std::make_unique<Modal>(std::move(m)); ui.focus.clear(); }
    void closeModal(bool yes) {
        auto m = std::move(modal);
        if (yes && m->onYes) m->onYes();
        if (!yes && m->onNo) m->onNo();
    }
    void drawModal() {
        if (!modal) return;
        ui.inModal = true;
        ui.fill({0, 0, ui.W, ui.H}, SHADE, .78f);
        std::wstring body = modal->body;
        if (modal->deadline > 0) {
            int left = (int)std::ceil(modal->deadline - nowSeconds());
            if (left <= 0) { ui.inModal = false; closeModal(false); return; }
            body += fmt(L"\n\nVoltando sozinho em %d s.", left);
        }
        float w = 540, bh = ui.para(body, 0, 0, w - 56, 14, DIM, false), h = bh + 142;
        R r{(ui.W - w) / 2, (ui.H - h) / 2, w, h};
        ui.panel(r, PANEL, modal->danger ? BAD : VIOLET, 18);
        ui.text(modal->title, {r.x + 28, r.y + 20, w - 56, 30}, 20, TEXT, Left, HEAD, 700);
        ui.para(body, r.x + 28, r.y + 58, w - 56, 14, SOFT);
        float by = r.y + h - 62;
        bool no = ui.button("mno", {r.x + 28, by, (w - 70) / 2, 40}, modal->no, modal->danger ? Primary : Secondary);
        bool yes = ui.button("myes", {r.x + 42 + (w - 70) / 2, by, (w - 70) / 2, 40}, modal->yes, modal->danger ? Danger : Primary);
        ui.inModal = false;
        if (yes || no) closeModal(yes);
    }

    void frame() {
        if (!ui.ensure()) return;
        auto sz = ui.rt->GetSize();
        ui.W = sz.width; ui.H = sz.height;
        ui.lastOrder.swap(ui.order);
        ui.order.clear();
        ui.hand = false; ui.moving = false; ui.modal = modal != nullptr;
        double now = nowSeconds();
        if (now - lastSample > 1) {
            lastSample = now;
            Sensors s = sensorsNow();
            float v[] = {(float)s.gpuTemp, s.vramTemp >= 0 ? (float)s.vramTemp : s.vramTotal ? 110.f * s.vramUsed / s.vramTotal : -1, (float)s.cpuTemp, s.ramTotal ? 100.f * s.ramUsed / s.ramTotal : -1};
            for (int i = 0; i < 4; i++) { hist[i].push_back(v[i]); if (hist[i].size() > 60) hist[i].pop_front(); }
        }
        bool wantAsk = false;
        { std::lock_guard l(mx); if (askDisplay && !busy) { askDisplay = false; wantAsk = true; } }
        if (wantAsk && !modal)
            ask({L"A imagem está correta?", L"A taxa de atualização do monitor foi alterada. Se a tela piscar ou ficar preta, espere: a taxa anterior volta sozinha.", L"Manter", L"Desfazer", nullptr,
                 [this] { run([this] { finishJob(revertTweak(L"refresh"), L"Taxa de atualização anterior restaurada."); }); }, nowSeconds() + 15});

        ui.rt->BeginDraw();
        ui.rt->Clear(D2D1::ColorF(BG));
        // Piso em perspectiva: ambientação discreta, atrás do conteúdo.
        float hy = ui.H * .62f, vx = (ui.W + 216) / 2;
        for (int i = -14; i <= 14; i++) ui.line(vx + i * 26.f, hy, vx + i * 150.f, ui.H, VIOLET, 1, .07f);
        for (int i = 0; i < 9; i++) { float t = i / 9.f; ui.line(216, hy + (ui.H - hy) * t * t, ui.W, hy + (ui.H - hy) * t * t, VIOLET, 1, .07f); }
        float x = 244, w = ui.W - x - 28;
        // Roda do mouse e teclas de rolagem.
        float maxS = std::max(0.f, content + 28 - ui.H);
        int pg = page;
        if (!modal) scroll[pg] = std::clamp(scroll[pg] - ui.wheel, 0.f, maxS);
        ui.wheel = 0;
        float s = scroll[pg];
        ui.my += s;
        ui.clip = {216, s, ui.W, ui.H};
        ui.rt->PushAxisAlignedClip(D2D1::RectF(217, 0, ui.W, ui.H), D2D1_ANTIALIAS_MODE_ALIASED);
        ui.rt->SetTransform(D2D1::Matrix3x2F::Translation(0, -s));
        switch (pg) {
            case 0: pageHome(x, w); break;
            case 1: pageAnalysis(x, w); break;
            case 2: pageTweaks(x, w); break;
            case 3: pageBench(x, w); break;
            case 4: pageLab(x, w); break;
            case 5: pageOverlay(x, w); break;
            case 6: pageTheme(x, w); break;
        }
        ui.rt->SetTransform(D2D1::Matrix3x2F::Identity());
        ui.rt->PopAxisAlignedClip();
        ui.my -= s;
        ui.clip = {0, 0, 1e6f, 1e6f};
        if (maxS > 0) { float th = ui.H * ui.H / (content + 28); ui.fill({ui.W - 7, (ui.H - th) * s / maxS, 4, th}, EDGE); }
        sidebar(ui.H);
        drawModal();
        if (ui.rt->EndDraw() == D2DERR_RECREATE_TARGET) { ui.br.Reset(); ui.rt.Reset(); }
        ui.click = ui.activate = false;
        SetCursor(LoadCursorW(nullptr, ui.hand ? IDC_HAND : IDC_ARROW));
    }
    void tab(bool back) {
        auto& o = ui.order;
        if (o.empty()) return;
        // Com diálogo aberto só os botões dele entram na lista.
        auto it = std::find(o.begin(), o.end(), ui.focus);
        int n = (int)o.size(), i = it == o.end() ? (back ? n - 1 : 0) : ((int)(it - o.begin()) + (back ? n - 1 : 1)) % n;
        ui.focus = o[i];
        ui.showFocus = true;
    }
};

App* g_app;

LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    App* a = g_app;
    if (!a) return DefWindowProcW(h, m, w, l);
    float k = GetDpiForWindow(h) / 96.f;
    auto redraw = [&] { InvalidateRect(h, nullptr, FALSE); };
    switch (m) {
        case WM_PAINT: a->frame(); ValidateRect(h, nullptr); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_SETTINGCHANGE:
            if (l && a->theme == kThemeWindows && !wcscmp((const wchar_t*)l, L"ImmersiveColorSet")) { a->paintTheme(); redraw(); }
            return 0;
        case WM_SIZE: if (a->ui.rt) a->ui.rt->Resize(D2D1::SizeU(LOWORD(l), HIWORD(l))); redraw(); return 0;
        case WM_DPICHANGED: {
            auto* r = (RECT*)l;
            if (a->ui.rt) a->ui.rt->SetDpi(LOWORD(w), LOWORD(w));
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER);
            return 0;
        }
        case WM_GETMINMAXINFO: ((MINMAXINFO*)l)->ptMinTrackSize = {(LONG)(1120 * k), (LONG)(700 * k)}; return 0;
        case WM_TIMER: {
            // Economia: o próprio app não deve pesar enquanto o jogo roda.
            static double last = 0;
            bool fg = GetForegroundWindow() == h;
            double due = !fg ? 1.0 : a->ui.moving || a->busy ? 0.016 : 0.25;
            if (!IsIconic(h) && nowSeconds() - last >= due) { last = nowSeconds(); redraw(); }
            return 0;
        }
        case WM_MOUSEMOVE: {
            a->ui.mx = GET_X_LPARAM(l) / k; a->ui.my = GET_Y_LPARAM(l) / k;
            TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h, 0};
            TrackMouseEvent(&t);
            redraw();
            return 0;
        }
        case WM_MOUSELEAVE: a->ui.mx = a->ui.my = -1; redraw(); return 0;
        case WM_LBUTTONDOWN: a->ui.mx = GET_X_LPARAM(l) / k; a->ui.my = GET_Y_LPARAM(l) / k; a->ui.click = true; redraw(); return 0;
        case WM_MOUSEWHEEL: a->ui.wheel += GET_WHEEL_DELTA_WPARAM(w) * .6f; redraw(); return 0;
        case WM_SETCURSOR: if (LOWORD(l) == HTCLIENT) return TRUE; break;
        case WM_KEYDOWN:
            if (w == VK_TAB) a->tab(GetKeyState(VK_SHIFT) < 0);
            else if (w == VK_RETURN || w == VK_SPACE) a->ui.activate = true;
            else if (w == VK_ESCAPE && a->modal) a->closeModal(false);
            else if (w == VK_NEXT || w == VK_DOWN) a->ui.wheel -= w == VK_DOWN ? 60.f : 400.f;
            else if (w == VK_PRIOR || w == VK_UP) a->ui.wheel += w == VK_UP ? 60.f : 400.f;
            else if (GetKeyState(VK_CONTROL) < 0 && w >= '1' && w <= '7') a->page = (int)w - '1';
            redraw();
            return 0;
        case WM_HOTKEY: a->ov.enabled = !a->ov.enabled; overlayConfigure(a->ov); a->save(); redraw(); return 0;
        case WM_CLOSE:
            if (a->busy) { MessageBeep(MB_ICONWARNING); return 0; }  // nunca interrompe uma alteração no meio
            DestroyWindow(h);
            return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
}  // namespace
}  // namespace vf

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, [[maybe_unused]] PWSTR args, int show) {
    using namespace vf;
    // DLLs só das pastas do sistema: o app roda elevado.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    HANDLE one = CreateMutexW(nullptr, FALSE, L"Local\\GameTuneSingle" VF_SUFFIX);
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND w = FindWindowW(L"GameTuneMain", nullptr)) {
            // Depois de uma atualização, a cópia aberta pode ser de outro arquivo, mais antigo.
            wchar_t mine[MAX_PATH * 2]{}, theirs[MAX_PATH * 2]{};
            DWORD pid = 0, n = _countof(theirs);
            GetModuleFileNameW(nullptr, mine, _countof(mine));
            GetWindowThreadProcessId(w, &pid);
            if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
                QueryFullProcessImageNameW(h, 0, theirs, &n);
                CloseHandle(h);
            }
            ShowWindow(w, SW_RESTORE);
            SetForegroundWindow(w);
            if (_wcsicmp(mine, theirs))
                MessageBoxW(nullptr, fmt(L"Outra cópia do GameTune está aberta:\n%s\n\nFeche-a e abra este arquivo de novo para usar a versão %s.", theirs, kVersion).c_str(),
                            L"GameTune", MB_ICONWARNING | MB_SETFOREGROUND);
        }
        return 0;
    }
    // Nome antigo do app: as duas versões não podem alterar o sistema ao mesmo tempo.
    HANDLE old = CreateMutexW(nullptr, FALSE, L"Local\\VoltFrameSingle" VF_SUFFIX);
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"O VoltFrame, versão anterior deste aplicativo, está aberto. Feche-o e abra o GameTune de novo.", L"GameTune", MB_ICONWARNING | MB_SETFOREGROUND);
        return 0;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (!initDataDir()) {
        MessageBoxW(nullptr, L"Não foi possível preparar a pasta de backup em ProgramData ou trazer o backup da versão anterior. Sem backup o GameTune não altera nada.", L"GameTune", MB_ICONERROR);
        return 1;
    }
    App app;
    g_app = &app;
    app.load();
    useTheme(app.theme);
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = proc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"GameTuneMain";
    RegisterClassExW(&wc);
    float k = GetDpiForSystem() / 96.f;
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int W = std::min((int)(1280 * k), (int)(wa.right - wa.left)), H = std::min((int)(860 * k), (int)(wa.bottom - wa.top));
    app.ui.wnd = CreateWindowExW(0, wc.lpszClassName, L"GameTune", WS_OVERLAPPEDWINDOW, wa.left + (wa.right - wa.left - W) / 2, wa.top + (wa.bottom - wa.top - H) / 2, W, H, nullptr, nullptr, inst, nullptr);
    app.paintTheme();
    app.run([&app] {
        std::wstring r = labRecover();
        if (!r.empty()) app.setNote(2, r);
    });
    startSensors();
    overlayStart();
    overlayConfigure(app.ov);
    RegisterHotKey(app.ui.wnd, 1, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_F10);
    ShowWindow(app.ui.wnd, show);
    SetTimer(app.ui.wnd, 1, 15, nullptr);
#ifdef VF_DEV
    if (wcsstr(args, L"--bench")) startBench({});
    if (const wchar_t* p = wcsstr(args, L"--page=")) app.page = std::clamp(_wtoi(p + 7), 0, 6);
#endif
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    labJoin();  // restaura os clocks originais se um teste estiver em andamento
    joinBench();
    overlayStop();
    stopSensors();
    if (app.worker.joinable()) app.worker.join();
    g_app = nullptr;
    CoUninitialize();
    if (old) CloseHandle(old);
    if (one) CloseHandle(one);
    return 0;
}
