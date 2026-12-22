// Testes do motor. O registro é redirecionado para uma área isolada, e os ajustes que agem
// fora do registro (energia, driver, serviços, monitor, mouse) só são lidos ou simulados.
#include "../src/bench.h"
#include "../src/fps.h"
#include "../src/lab.h"
#include "../src/nvidia.h"
#include "../src/overlay.h"
#include "../src/people.h"
#include "../src/sensors.h"
#include "../src/system.h"
#include "../src/scene.h"
#include "../src/theme.h"
#include "../src/tweaks.h"
#include <algorithm>
#include <cstdio>
#include <io.h>
#include <fcntl.h>
#include <thread>

using namespace vf;

static int g_fail = 0;
static void out(const std::wstring& s) { printf("%s\n", toUtf8(s).c_str()); fflush(stdout); }
#define CHECK(c, ...) do { bool ok_ = (c); if (!ok_) g_fail++; out((ok_ ? L"  ok    " : L"  FALHA ") + fmt(__VA_ARGS__)); } while (0)

static std::map<std::wstring, std::wstring> dump(const std::wstring& path) {
    std::map<std::wstring, std::wstring> r;
    r[path] = L"<chave>";
    for (auto& n : regValueNames(path)) { RegValue v; regRead(path, n, v); r[path + L"|" + n] = fmt(L"%lu:", v.type) + hexEncode(v.data); }
    for (auto& k : regSubkeys(path)) r.merge(dump(path + L"\\" + k));
    return r;
}
static auto snapshot() { auto a = dump(L"HKLM\\SOFTWARE"); a.merge(dump(L"HKLM\\SYSTEM")); a.merge(dump(L"HKCU\\Software")); a.merge(dump(L"HKCU\\System")); a.merge(dump(L"HKCU\\Control Panel")); return a; }

// Só as três cenas, sem as medidas isoladas de RAM e disco.
static BenchOptions scenes(int preset, double secs, bool hud) {
    BenchOptions o;
    o.preset = preset; o.secs = secs; o.hud = hud;
    o.parts[PartRam] = o.parts[PartDisk] = false;
    return o;
}

static std::vector<Tweak> registryOnly() {
    auto c = buildCatalog();
    for (auto& t : c) {
        bool pure = !t.ops.empty();
        for (auto& o : t.ops) { Entry e; pure &= dynamic_cast<Op*>(o.get()) && o->capture(e) && e.kind == L"reg"; }
        if (!pure) t.blocked = L"fora do teste";
        else t.blocked.clear();
    }
    return c;
}

static void engine() {
    systemInfo();
    HKEY lm, cu, base;
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\GameTuneTest");
    RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\GameTuneTest", 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &base, nullptr);
    RegCreateKeyExW(base, L"LM", 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &lm, nullptr);
    RegCreateKeyExW(base, L"CU", 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &cu, nullptr);
    regGetDword(L"HKCU\\x", L"x", *new DWORD);  // resolve a raiz do usuário antes de redirecionar
    RegOverridePredefKey(HKEY_LOCAL_MACHINE, lm);
    RegOverridePredefKey(HKEY_CURRENT_USER, cu);
    // Estado inicial variado: valores diferentes, tipos inesperados, chaves ausentes e vazias.
    const std::wstring mm = L"HKLM\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Multimedia\\SystemProfile";
    regWrite(mm, L"SystemResponsiveness", regDword(20));
    regWrite(mm + L"\\Tasks\\Games", L"Priority", regDword(2));
    regWrite(mm + L"\\Tasks\\Games", L"SFIO Priority", regString(L"Normal"));
    regWrite(L"HKLM\\SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers", L"HwSchMode", regDword(1));
    regWrite(L"HKCU\\Software\\Microsoft\\DirectX\\UserGpuPreferences", L"DirectXUserGlobalSettings", regString(L"AutoHDREnable=1;SwapEffectUpgradeEnable=0;"));
    regWrite(L"HKCU\\Software\\Microsoft\\GameBar", L"AutoGameModeEnabled", regString(L"texto"));
    regWrite(L"HKCU\\System\\GameConfigStore", L"GameDVR_Enabled", regDword(1));
    HKEY tmp;
    RegCreateKeyW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Policies\\Microsoft\\Edge", &tmp);
    RegCloseKey(tmp);
    auto before = snapshot();
    DeleteFileW((g_dataDir + L"\\backup.dat").c_str());

    int prev = 0;
    for (int lvl = 1; lvl <= 3; lvl++) {
        auto c = registryOnly();
        Report r = applyLevel(c, lvl, {}, {}, nullptr);
        CHECK(settleSeconds() > 80, L"depois de aplicar, o benchmark espera %.0f s", settleSeconds());
        CHECK(r.ok() && r.applied > prev, L"nível %s: %d ajustes aplicados, %zu erros", levelName(lvl), r.applied, r.errors.size());
        prev = r.applied;
        for (auto& t : registryOnly())
            if (t.blocked.empty() && t.level <= lvl && !t.active()) CHECK(false, L"%s deveria estar ativo", t.name.c_str());
            else if (t.blocked.empty() && t.level > lvl && t.active()) CHECK(false, L"%s não deveria estar ativo", t.name.c_str());
    }
    std::wstring dx = regGetString(L"HKCU\\Software\\Microsoft\\DirectX\\UserGpuPreferences", L"DirectXUserGlobalSettings");
    CHECK(dx == L"AutoHDREnable=1;SwapEffectUpgradeEnable=1;VRROptimizeEnable=1;", L"DirectX preserva outras opções: %s", dx.c_str());
    DWORD hv = 9;
    CHECK(!regGetDword(L"HKLM\\SYSTEM\\CurrentControlSet\\Control\\DeviceGuard\\Scenarios\\HypervisorEnforcedCodeIntegrity", L"Enabled", hv), L"1 clique não mexe na integridade de memória");
    { auto c = registryOnly(); Report r = applyLevel(c, 1, {}, {}, nullptr); CHECK(r.ok(), L"descer de Máximo para Mínimo"); }
    CHECK(regGetDword(mm, L"SystemResponsiveness", hv) && hv == 20, L"descer de nível desfaz o que não pertence a ele");
    { auto c = registryOnly(); Report r = applyLevel(c, 3, {L"gamedvr"}, {L"hvci"}, nullptr); CHECK(r.ok(), L"exclusão e opcional"); }
    CHECK(regGetDword(L"HKCU\\System\\GameConfigStore", L"GameDVR_Enabled", hv) && hv == 1, L"ajuste excluído pelo usuário não é tocado");
    CHECK(regGetDword(L"HKLM\\SYSTEM\\CurrentControlSet\\Control\\DeviceGuard\\Scenarios\\HypervisorEnforcedCodeIntegrity", L"Enabled", hv) && hv == 0, L"opcional só com escolha explícita");
    Report r = revertAll(nullptr);
    auto after = snapshot();
    CHECK(r.ok() && r.reverted > 0, L"reverter tudo: %d itens", r.reverted);
    CHECK(before == after, L"registro idêntico ao original (%zu itens comparados)", before.size());
    for (auto& [k, v] : after) if (!before.count(k) || before[k] != v) out(L"     sobrou: " + k + L" = " + v);
    for (auto& [k, v] : before) if (!after.count(k)) out(L"     faltou: " + k);
    Backup b;
    CHECK(loadBackup(b) == LoadResult::None, L"backup arquivado após reverter");
    CHECK(revertAll(nullptr).ok(), L"reverter sem backup é inofensivo");

    // Interrupção no meio: o backup já contém os itens alterados até ali.
    { auto c = registryOnly(); c.resize(4); applyLevel(c, 3, {}, {}, nullptr); }
    CHECK(revertAll(nullptr).ok() && snapshot() == before, L"aplicação parcial é revertida por completo");
    // Backup danificado não pode dirigir alterações.
    { auto c = registryOnly(); applyLevel(c, 2, {}, {}, nullptr); }
    std::string raw;
    readFile(g_dataDir + L"\\backup.dat", raw);
    writeFileAtomic(g_dataDir + L"\\backup.dat", raw.substr(0, raw.size() / 2));
    auto mid = snapshot();
    CHECK(!revertAll(nullptr).ok() && snapshot() == mid, L"backup truncado é recusado sem alterar nada");
    { auto c = registryOnly(); CHECK(!applyLevel(c, 3, {}, {}, nullptr).ok() && snapshot() == mid, L"não aplica por cima de backup inválido"); }
    writeFileAtomic(g_dataDir + L"\\backup.dat", raw);
    CHECK(revertAll(nullptr).ok() && snapshot() == before, L"backup íntegro restaura o original");
    {
        // Inicialização: desligar guarda o original, sobrevive à troca de nível e volta com Reverter tudo.
        const std::wstring key = L"HKCU\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
        std::wstring e;
        Startup a{L"Programa", L"", key, L"Programa", true, false}, st{L"Programa", L"", L"HKCU\\Software\\TesteLoja", L"State", true, true};
        CHECK(setStartup(a, false, e) && setStartup(st, false, e), L"inicialização: dois itens de mesmo nome desligados %s", e.c_str());
        RegValue v;
        CHECK(regRead(key, L"Programa", v) && v.data.size() == 12 && v.data[0] == 3, L"inicialização: formato do Gerenciador de Tarefas");
        auto c = registryOnly();
        applyLevel(c, 1, {}, {}, nullptr);
        CHECK(regRead(key, L"Programa", v) && v.data.size() == 12 && v.data[0] == 3, L"inicialização: trocar de nível não religa o programa");
        CHECK(revertAll(nullptr).ok() && snapshot() == before, L"inicialização: Reverter tudo restaura o original");
    }
    {
        // Serviços de terceiros com nomes inventados: o registro é o simulado e o Windows não os conhece.
        const std::wstring key = L"HKLM\\SYSTEM\\CurrentControlSet\\Services\\GameTuneTeste";
        const std::wstring key2 = key + L"2";
        std::wstring e;
        bool pending;
        Service v{L"GameTuneTeste", L"Teste"}, w{L"GameTuneTeste2", L"Teste 2"};
        w.windows = true;
        regWrite(key, L"Start", regDword(2));
        regWrite(key2, L"Start", regDword(2));
        Backup sb;
        auto held = [&] { loadBackup(sb); return heldServices(sb); };
        auto start = [](const std::wstring& k) { DWORD d = 0; regGetDword(k, L"Start", d); return d; };
        CHECK(!holdService(v, Hold::Off, pending, e) && loadBackup(sb) == LoadResult::None, L"serviço: falha ao desligar não deixa backup (%s)", e.c_str());
        Service locked = v;
        locked.risk = ServiceRisk::Locked;
        CHECK(!holdService(locked, Hold::Off, pending, e) && loadBackup(sb) == LoadResult::None, L"serviço protegido é recusado");

        std::set<std::wstring> run{v.name, w.name};
        fakeServices(&run);
        auto c = registryOnly();
        applyLevel(c, 1, {}, {}, nullptr);
        Report q = pauseServices({v, w}, {v.name, w.name}, nullptr);
        CHECK(q.ok() && q.paused == 2 && !q.pending && run.empty() && start(key) == 3 && start(key2) == 4 && held().size() == 2, L"pausa: os dois param; o de terceiros fica manual e o do Windows, desativado");
        run.insert(L"sentinela");
        applyLevel(c, 3, {}, {}, nullptr);
        q = pauseServices({v, w}, {v.name, w.name}, nullptr);
        CHECK(q.ok() && run.size() == 1 && start(key) == 3 && held().size() == 2 && sb.level == 3, L"pausa: trocar de nível não religa nada");
        q = pauseServices({v, w}, {w.name}, nullptr);
        CHECK(q.ok() && q.reverted == 1 && run.count(v.name) && start(key) == 2 && held().size() == 1, L"pausa: quem foi desmarcado volta na otimização seguinte");
        CHECK(holdService(w, Hold::Off, pending, e) && held()[w.name] == Hold::Off && !run.count(w.name), L"pausado vira desligado sem religar no caminho");
        q = pauseServices({v, w}, {}, nullptr);
        CHECK(q.ok() && !q.reverted && !run.count(w.name), L"Religar agora não mexe no que foi desligado de vez");
        CHECK(releaseService(w.name, e) && run.count(w.name) && start(key2) == 2 && held().empty(), L"desligado volta à configuração original");
        CHECK(loadBackup(sb) == LoadResult::Ok && sb.level == 3, L"religar serviços não tira o PC do nível otimizado");
        run.erase(v.name);
        pauseServices({v}, {v.name}, nullptr);
        CHECK(revertAll(nullptr).ok() && start(key) == 2 && !run.count(v.name) && loadBackup(sb) == LoadResult::None, L"Reverter tudo restaura o início, sem iniciar quem já estava parado");
        pauseServices({locked}, {v.name}, nullptr);
        CHECK(start(key) == 2, L"pausa: serviço protegido é ignorado mesmo se estiver na lista");

        holdService(v, Hold::Off, pending, e);
        fakeServices(nullptr);
        for (auto& k : {key, key2}) { regDeleteValue(k, L"Start"); regDeleteKeyIfEmpty(k); }
        regDeleteKeyIfEmpty(L"HKLM\\SYSTEM\\CurrentControlSet\\Services");
        CHECK(revertAll(nullptr).ok() && loadBackup(sb) == LoadResult::None, L"serviço de programa desinstalado não trava Reverter tudo");
    }
    {
        const std::wstring key = L"HKCU\\Control Panel\\Accessibility\\StickyKeys";
        regWrite(key, L"Flags", regString(L"511"));
        auto c = registryOnly();
        applyLevel(c, 2, {}, {}, nullptr);
        CHECK(regGetString(key, L"Flags") == L"507", L"teclas de aderência: só o atalho sai, o recurso continua ligado (%s)", regGetString(key, L"Flags").c_str());
        CHECK(revertAll(nullptr).ok() && regGetString(key, L"Flags") == L"511", L"teclas de aderência restauradas");
        regDeleteValue(key, L"Flags"); regDeleteKeyIfEmpty(key); regDeleteKeyIfEmpty(L"HKCU\\Control Panel\\Accessibility"); regDeleteKeyIfEmpty(L"HKCU\\Control Panel");
    }
    CHECK(rememberOriginal({L"gpuoc", L"x", L"10", L"20"}) && rememberOriginal({L"gpuoc", L"x", L"99", L"99"}) && loadBackup(b) == LoadResult::Ok && b.entries.size() == 1 && b.entries[0].a == L"10", L"clocks: só o primeiro estado é o original");
    DeleteFileW((g_dataDir + L"\\backup.dat").c_str());

    RegOverridePredefKey(HKEY_LOCAL_MACHINE, nullptr);
    RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
    RegCloseKey(lm); RegCloseKey(cu); RegCloseKey(base);
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\GameTuneTest");
}

// GPU simulada com limite conhecido.
static TuneResult sim(int start, int cap, int step, int margin, std::function<Stress(int, double)> behave, bool regress, int* finalOffset, int* maxSet) {
    int cur = start;
    *maxSet = start;
    TunePort p;
    p.set = [&](int m, std::wstring&) { cur = m; *maxSet = std::max(*maxSet, m); return true; };
    p.stress = [&](double s) { return behave(cur, s); };
    TuneResult r = tune(start, {step, cap, margin}, regress, p, 8, 40);
    *finalOffset = cur;
    return r;
}

static void tuning() {
    int fin, mx;
    auto edge = [](int lim) { return [lim](int o, double) { Stress s; s.score = 1000.f + o; if (o >= lim) s.errors = 12; return s; }; };
    auto r = sim(0, 225, 15, 15, edge(100), false, &fin, &mx);
    CHECK(r.ok && r.limit == 105 && r.offset == 75 && fin == 0 && mx == 105, L"para no 1o erro (+%d), recua para +%d, restaura o original (%d)", r.limit, r.offset, fin);
    r = sim(0, 225, 15, 15, [](int o, double s) { Stress x; x.score = 1; x.errors = o >= 150 || (o >= 60 && s > 20) ? 1 : 0; return x; }, false, &fin, &mx);
    CHECK(r.ok && r.offset == 45, L"erros só em teste longo: continua recuando até +%d", r.offset);
    r = sim(0, 225, 15, 15, [](int, double) { Stress s; s.score = 1; return s; }, false, &fin, &mx);
    CHECK(r.ok && r.offset == 225 && mx == 225, L"sem erros: nunca passa do teto (+%d)", mx);
    r = sim(0, 1000, 100, 100, [](int o, double) { Stress s; s.score = o <= 600 ? 800.f + o * .1f : 860.f - (o - 600) * .4f; return s; }, true, &fin, &mx);
    CHECK(r.ok && r.limit == 700 && r.offset == 500, L"VRAM: perda de desempenho conta como erro (limite +%d, final +%d)", r.limit, r.offset);
    int calls = 0;
    r = sim(-300, 1000, 100, 100, [&](int o, double) { Stress s; s.score = 800.f + o * .1f - (++calls % 3 == 0 ? 90.f : 0.f); return s; }, true, &fin, &mx);
    CHECK(r.ok && !r.limit && r.offset == 1000 && fin == -300, L"VRAM: queda isolada por outro programa não é limite (final +%d, restaurado %d)", r.offset, fin);
    r = sim(0, 225, 15, 15, [](int o, double) { Stress s; s.score = 1; s.lost = o >= 45; return s; }, false, &fin, &mx);
    CHECK(r.ok && r.limit == 45 && r.offset == 15, L"reinício do driver conta como limite (final +%d)", r.offset);
    r = sim(0, 225, 15, 15, [](int o, double) { Stress s; s.score = 1; s.hot = o >= 60; return s; }, false, &fin, &mx);
    CHECK(r.ok && r.hot && mx == 60 && r.offset == 45, L"temperatura encerra a subida (parou em +%d, final +%d)", mx, r.offset);
    r = sim(0, 225, 15, 15, edge(0), false, &fin, &mx);
    CHECK(!r.ok && mx == 0, L"instável no clock atual: não sobe nada");
    r = sim(0, 225, 15, 15, [](int o, double) { Stress s; s.score = 1; s.cancelled = o >= 30; return s; }, false, &fin, &mx);
    CHECK(!r.ok && r.cancelled && fin == 0, L"cancelar restaura o original");
    CHECK(lowFps(std::vector<float>(99, 10.f), .01f) == 100.f, L"1%% low de ritmo constante = FPS");
    std::vector<float> v(990, 10.f);
    v.insert(v.end(), 10, 50.f);
    CHECK(std::abs(lowFps(v, .01f) - 20) < .01f && findDrops(v).size() == 10 && [] { std::vector<float> w(300, 10.f); w.insert(w.end(), 300, 50.f); return findDrops(w).size() <= 16; }(), L"1%% low e quedas bruscas com engasgos conhecidos");
}

// Diagnóstico de gargalo com máquinas inventadas e formato do histórico.
static void verdict() {
    SystemInfo s;
    s.monitors = {{L"", L"", 3440, 1440, 165, 165}};
    s.ram = {{L"", L"", L"", 8ull << 30, 3200, 3200}, {L"", L"", L"", 8ull << 30, 3200, 3200}};
    s.ramTotal = 32ull << 30;
    auto mk = [](float cpu, float gpu) { BenchResult r; r.cpuFps = cpu; r.nativeCap = 1; r.caps[0] = {1920, 1080, gpu * 1.6f}; r.caps[1] = {3440, 1440, gpu}; r.caps[2] = {3840, 2160, gpu * .6f}; return r; };
    auto first = [&](const BenchResult& r) { auto f = diagnose(r, s); return f.empty() ? std::wstring() : f[0].title; };
    CHECK(containsI(first(mk(80, 150)), L"processador"), L"%s", first(mk(80, 150)).c_str());
    CHECK(containsI(first(mk(150, 80)), L"placa de vídeo"), L"%s", first(mk(150, 80)).c_str());
    CHECK(containsI(first(mk(100, 103)), L"equilibradas"), L"%s", first(mk(100, 103)).c_str());
    CHECK(containsI(first(mk(400, 300)), L"monitor"), L"%s", first(mk(400, 300)).c_str());
    BenchResult r = mk(150, 80);
    r.parts.cpu1 = 1000; r.parts.cpuN = 7000; r.parts.ramGBs = 20; r.parts.ramNs = 80;
    r.parts.disks = {{L'C', true, 3000, 60, 1500}, {L'D', false, 150, .7f, 2}};
    auto has = [&](const wchar_t* t) { for (auto& f : diagnose(r, s)) if (containsI(f.title, t) && f.sev == Severity::Warn) return true; return false; };
    CHECK(has(L"Memória abaixo") && has(L"Disco D: lento") && !has(L"Disco C"), L"memória a 39%% do teórico e HD são apontados; SSD não");
    s.ram.pop_back();
    CHECK(has(L"um só módulo"), L"módulo único é apontado");
    r.when = L"2026-01-01 10:00:00"; r.gpu = L"Placa"; r.level = 2; r.avg = 123.4f; r.series = {1, 2, 3}; r.gpuLoad[2] = 97; r.cpuLoad[1] = 88;
    BenchResult q;
    CHECK(parseBenchLine(benchLine(r), q) && q.version == 2 && benchLine(q) == benchLine(r) && q.parts.disks.size() == 2 && q.caps[2].w == 3840 && q.cpuLoad[1] == 88, L"histórico novo gravado e lido sem perda");
    CHECK(parseBenchLine(L"2026-12-21 22:47:00\tRTX\t0\t1\t471.2\t196\t100\t9\t1\t2\t3\t2.0\t3.0\t60\t-1\t1,2,", q) && q.version == 1 && q.avg > 471 && benchLine(q).find(L"\t471.20\t") != std::wstring::npos, L"resultado antigo continua legível e é marcado como antigo");
    CHECK(diagnose(q, s).empty(), L"resultado antigo não gera diagnóstico");
}

// CPU, RAM e disco: valores plausíveis, cancelamento e nenhum arquivo deixado para trás.
static void parts() {
    PartScores p;
    std::atomic<bool> stop{false};
    double t0 = nowSeconds();
    bool ok = measureParts(p, {}, stop, [](const std::wstring& s, float f) { out(fmt(L"  %3.0f%% ", f * 100) + s); });
    out(fmt(L"  %.1f s | CPU %.0f / %.0f | RAM %.1f GB/s %.0f ns | variação %.1f%%", nowSeconds() - t0, p.cpu1, p.cpuN, p.ramGBs, p.ramNs, p.noise));
    for (auto& d : p.disks) out(fmt(L"  %c: ssd=%d contínua %.0f, 4 KB %.1f, 64 KB %.0f MB/s", d.letter, d.ssd, d.seq, d.rnd, d.stream));
    CHECK(ok && p.cpuN > p.cpu1 && p.ramGBs > 5 && p.ramNs > 40 && p.ramNs < 300, L"CPU e RAM medidas");
    CHECK(!p.disks.empty() && p.disks[0].seq > p.disks[0].rnd && p.disks[0].seq > 0, L"%zu disco(s) medido(s)", p.disks.size());
    stop = true;
    PartScores c;
    CHECK(!measureParts(c, {}, stop, [](const std::wstring&, float) {}), L"cancelamento respeitado");
    int left = 0;
    for (wchar_t d = L'C'; d <= L'Z'; d++) for (std::wstring dir : {std::wstring(1, d) + L":", g_dataDir}) { WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((dir + L"\\GameTune-teste-*").c_str(), &fd); if (h != INVALID_HANDLE_VALUE) { left++; FindClose(h); } }
    CHECK(!left, L"nenhum arquivo de teste restante");
}

// Classificação de serviços de vários fabricantes, não só dos presentes neste PC.
static void services() {
    struct Case { const wchar_t *name, *display, *path; ServiceRisk want; } cases[] = {
        {L"AVP21.27", L"Kaspersky Service 21.27", L"\"C:\\Program Files (x86)\\Kaspersky Lab\\avp.exe\" -r", ServiceRisk::Locked},
        {L"ekrn", L"ESET Service", L"C:\\Program Files\\ESET\\ekrn.exe", ServiceRisk::Locked},
        {L"MBAMService", L"Malwarebytes Service", L"C:\\Program Files\\Malwarebytes\\MBAMService.exe", ServiceRisk::Locked},
        {L"CorsairService", L"Corsair Service", L"C:\\Program Files\\Corsair\\iCUE\\x.exe", ServiceRisk::Ask},
        {L"ArmouryCrateService", L"ARMOURY CRATE Service", L"C:\\Program Files\\ASUS\\x.exe", ServiceRisk::Ask},
        {L"LenovoVantageService", L"Lenovo Vantage Service", L"C:\\Program Files (x86)\\Lenovo\\x.exe", ServiceRisk::Ask},
        {L"MSSQLSERVER", L"SQL Server (MSSQLSERVER)", L"C:\\Program Files\\x\\sqlservr.exe", ServiceRisk::Ask},
        {L"vgc", L"vgc", L"C:\\Program Files\\Riot Vanguard\\vgc.exe", ServiceRisk::Ask},
        {L"AMD Crash Defender Service", L"AMD Crash Defender Service", L"C:\\Program Files\\AMD\\x.exe", ServiceRisk::Ask},
        {L"igccservice", L"Intel(R) Graphics Command Center Service", L"C:\\Program Files\\x.exe", ServiceRisk::Ask},
        {L"Tailscale", L"Tailscale", L"C:\\Program Files\\Tailscale\\x.exe", ServiceRisk::Ask},
        {L"MsvcRedist", L"Redist Service", L"C:\\Program Files\\x\\x.exe", ServiceRisk::Common},
        {L"Redis", L"Redis", L"C:\\Program Files\\x.exe", ServiceRisk::Ask},
        {L"NordVPNService", L"NordVPNService", L"C:\\x.exe", ServiceRisk::Ask},
        {L"DellClientManagementService", L"DellClientManagementService", L"C:\\x.exe", ServiceRisk::Ask},
        {L"gupdate", L"Google Update", L"C:\\Program Files (x86)\\Google\\Update\\x.exe /svc", ServiceRisk::Common},
        {L"Generico", L"Algum Programa", L"C:\\Program Files\\Algum\\amd64\\x.exe", ServiceRisk::Common}};
    for (auto& c : cases) {
        Service v{c.name, c.display, c.path};
        classifyService(v, false);
        CHECK(v.risk == c.want, L"%s: %d %s", c.display, (int)v.risk, v.note.c_str());
    }
    Service p{L"desconhecido", L"Desconhecido", L"C:\\x.exe"};
    classifyService(p, true);
    CHECK(p.risk == ServiceRisk::Locked, L"serviço protegido pelo Windows é bloqueado mesmo sem nome conhecido");
    for (auto& v : systemInfo().services) out(fmt(L"  [%d] auto=%d ativo=%d ", (int)v.risk, v.automatic, v.running) + v.display + L" | " + v.note);
}

static void info() {
    auto& s = systemInfo();
    out(s.os); out(s.board + L" | BIOS " + s.bios);
    out(s.cpu + fmt(L" | %u/%u L3 %u MB hibrida=%d x3d2=%d", s.cores, s.threads, s.l3MB, s.hybrid, s.dualCcdX3d));
    for (auto& r : s.ram) out(r.slot + L" " + r.maker + L" " + r.part + fmt(L" %u/%u ", r.configured, r.speed) + sizeText(r.bytes));
    for (auto& g : s.gpus) out(g.name + L" " + g.driver + fmt(L" %d dias ", g.driverAgeDays) + sizeText(g.vram));
    for (auto& m : s.monitors) out(m.device + fmt(L" %lux%lu %lu/%lu Hz", m.w, m.h, m.hz, m.maxHz));
    for (auto& d : s.disks) out(d.model + L" " + d.bus + L" " + sizeText(d.bytes) + (d.ssd ? L" SSD" : L" HD") + (d.system ? L" sistema" : L""));
    out(fmt(L"HAGS sup=%d on=%d HVCI=%d BAR1=%llu PCIe x%u/x%u programas=%zu inicializacao=%zu processos=%u servicos=%u ", s.hagsSupported, s.hagsEnabled, s.hvciRunning, s.bar1 >> 20, s.pcieWidth, s.pcieMaxWidth, s.programs.size(), s.startup.size(), s.processes, s.servicesRunning) + s.netName);
    CHECK(s.cores && s.threads >= s.cores && !s.gpus.empty() && !s.ram.empty() && !s.monitors.empty() && !s.disks.empty(), L"hardware detectado");
    for (auto& f : analyze(s)) out(fmt(L"  [%d] ", (int)f.sev) + f.title);
    for (auto& t : buildCatalog()) out(fmt(L"  N%d %s ", t.level, t.active() ? L"ATIVO" : L"-----") + t.name + (t.blocked.empty() ? L"" : L"  (n/a: " + t.blocked + L")"));
    for (auto& i : s.startup) out(fmt(L"  inicia[%d%d] ", i.enabled, i.store) + i.name + L" | " + i.value);
    startSensors();
    Sleep(2300);
    auto x = sensorsNow();
    stopSensors();
    out(fmt(L"GPU %d hotspot %d VRAM %d CPU %d (%s) uso %d/%d clock %d %d W", x.gpuTemp, x.gpuHotspot, x.vramTemp, x.cpuTemp, x.cpuTempSource.c_str(), x.gpuLoad, x.cpuLoad, x.gpuClock, x.gpuPower));
    CHECK(x.gpuTemp > 0 && x.cpuLoad >= 0, L"sensores básicos");
    if (nv::drsAvailable()) {
        for (uint32_t id : {0x1057EB71u, 0x00AC8497u, 0x007BA09Eu, 0x00CE2691u}) { nv::Setting q; bool ok = nv::drsGet(id, q); out(fmt(L"  DRS %08X ok=%d origem=%d valor=%u", id, ok, (int)q.origin, q.value)); }
        CHECK(nv::drsDryRun(0x1057EB71, 1) && nv::drsDryRun(0x00AC8497, 0x19000) && nv::drsDryRun(0x007BA09E, 1) && nv::drsDryRun(0x00CE2691, 0x14), L"driver NVIDIA aceita e desfaz os 4 ajustes (sem salvar)");
        nv::Offset c, m;
        bool ok = nv::getOffset(nv::Clock::Core, c) && nv::getOffset(nv::Clock::Memory, m);
        CHECK(ok, L"clocks: GPU %d [%d..%d], VRAM %d [%d..%d]", c.current, c.min, c.max, m.current, m.min, m.max);
    }
}

static void gpu() {
    startSensors();
    {
        // O contador do Windows deve acompanhar o da NVIDIA, em repouso e com carga.
        int idle = windowsGpuLoad(2), idleNv = sensorsNow().gpuLoad;
        int busy = -1, busyNv = -1;
        std::thread t([&] { Sleep(1500); busy = windowsGpuLoad(3); busyNv = sensorsNow().gpuLoad; });
        stressGpuCore(6);
        t.join();
        CHECK(idle >= 0 && busy > 80 && busy > idle, L"uso da GPU pelo Windows: %d%% e %d%% com carga (NVIDIA: %d%% e %d%%)", idle, busy, idleNv, busyNv);
    }
    Stress a = stressGpuCore(8);
    CHECK(a.stable() && !a.hot && a.score > 0, L"GPU sem erros no clock atual: %.0f Mcalc/s %s", a.score, a.note.c_str());
    Stress v = stressVram(8, 4ull << 30);
    CHECK(v.stable() && !v.hot && v.score > 0, L"VRAM sem erros no clock atual: %.0f GB/s %s", v.score, v.note.c_str());
    // A busca trata queda de 1,5% como sinal de erro: a medida precisa variar menos que isso.
    float lo = 1e9f, hi = 0;
    for (int i = 0; i < 5; i++) { float x = stressVram(4, 4ull << 30).score; lo = std::min(lo, x); hi = std::max(hi, x); }
    CHECK((hi - lo) / hi < .015f, L"medida da VRAM repetível: variação de %.2f%%", (hi - lo) / hi * 100);
    labInjectFault(true);
    CHECK(stressGpuCore(2).errors > 0, L"detector da GPU acusa erro injetado");
    CHECK(stressVram(2, 1ull << 30).errors > 0, L"detector da VRAM acusa erro injetado");
    stopSensors();
}

static void cpu() {
    startSensors();
    std::vector<int> e;
    std::vector<float> s;
    Stress r = stressCpu(12, e, s, nullptr);
    CHECK(r.stable() && !r.hot && r.score > 0, L"CPU sem erros: %.0f pontos em %zu núcleos %s", r.score, s.size(), r.note.c_str());
    labInjectFault(true);
    r = stressCpu(3, e, s, nullptr);
    CHECK(r.errors > 0 && e[0] > 0 && e[1] == 0, L"detector aponta o núcleo com erro injetado");
    stopSensors();
}

static void ram() {
    double lat = 0;
    Stress r = stressRam(6, 2ull << 30, nullptr, &lat);
    CHECK(r.stable() && r.score > 0 && lat > 10, L"RAM sem erros: %.1f GB/s, %.0f ns", r.score, lat);
    labInjectFault(true);
    r = stressRam(2, 512ull << 20, nullptr, nullptr);
    CHECK(r.errors > 0, L"detector da RAM acusa erro injetado");
}

// Mede o próprio benchmark por ETW e compara com o contador interno.
static void bench() {
    std::wstring err;
    startSensors();
    CHECK(startFps(err), L"sessão ETW %s", err.c_str());
    startBench(scenes(1, 1.5, true));
    std::vector<float> seen;
    while (benchState().running) { Sleep(250); auto f = fpsFor(GetCurrentProcessId()); if (f.valid) { seen.push_back(f.fps); } }
    stopFps();
    stopSensors();
    auto h = benchHistory();
    CHECK(benchState().completed == 1 && !h.empty(), L"benchmark: %s", benchState().message.c_str());
    if (benchState().completed) {
        auto& r = h.back();
        out(fmt(L"  média %.0f | 1%% %.0f | 0,1%% %.0f | GPU %.0f CPU %.0f comb %.0f | pior %.1f ms", r.avg, r.low1, r.low01, r.phase[0], r.phase[1], r.phase[2], r.worstMs));
        for (float p : r.phase) {
            float best = 0;
            for (float f : seen) if (std::abs(f - p) < std::abs(best - p)) best = f;
            CHECK(std::abs(best - p) < p * .06f, L"FPS por ETW (%.0f) coincide com o contador interno (%.0f)", best, p);
        }
        out(fmt(L"  CPU sustenta %.0f | GPU %dx%d %.0f, %dx%d %.0f, %dx%d %.0f | uso GPU/CPU %d/%d %d/%d %d/%d", r.cpuFps, r.caps[0].w, r.caps[0].h, r.caps[0].fps, r.caps[1].w, r.caps[1].h, r.caps[1].fps, r.caps[2].w, r.caps[2].h, r.caps[2].fps, r.gpuLoad[0], r.cpuLoad[0], r.gpuLoad[1], r.cpuLoad[1], r.gpuLoad[2], r.cpuLoad[2]));
        for (auto& f : diagnose(r, systemInfo())) out(L"  > " + f.title + L" | " + f.detail);
        // Com a placa muito mais carregada, a estimativa da CPU deve continuar a mesma.
        float base = r.cpuFps;
        startBench(scenes(2, 1.5, false));
        while (benchState().running) Sleep(200);
        CHECK(benchState().completed == 2, L"carga pesada: %s", benchState().message.c_str());
        auto heavy = benchHistory().back();
        CHECK(std::abs(heavy.cpuFps / base - 1) < .12f, L"FPS da CPU não depende da placa: %.0f (1080p) e %.0f (1440p, jogo a %.0f FPS)", base, heavy.cpuFps, heavy.phase[2]);
    }
    joinBench();
}

// Duas execuções completas e idênticas: mede a margem de erro usada na comparação.
static void repeat() {
    startSensors();
    for (int i = 0; i < 2; i++) { BenchOptions o = scenes(1, 3.2, true); o.pace = Pace::Precise; startBench(o); while (benchState().running) Sleep(200); }
    stopSensors();
    auto h = benchHistory();
    CHECK(benchState().completed == 2, L"duas execuções completas: %s", benchState().message.c_str());
    if (benchState().completed == 2) {
        auto &a = h[h.size() - 2], &b = h.back();
        auto d = [](float x, float y) { return std::abs(y / x - 1) * 100; };
        out(fmt(L"  média %.0f/%.0f | 1%% %.0f/%.0f | 0,1%% %.0f/%.0f", a.avg, b.avg, a.low1, b.low1, a.low01, b.low01));
        for (int s = 0; s < 3; s++) CHECK(d(a.phase[s], b.phase[s]) <= std::max(2.f, std::hypot(a.phaseNoise[s], b.phaseNoise[s])), L"%s: %.1f%% entre execuções (incerteza %.1f e %.1f)", partName(s), d(a.phase[s], b.phase[s]), a.phaseNoise[s], b.phaseNoise[s]);
        CHECK(d(a.avg, b.avg) <= std::max({2.f, a.noise, b.noise}) && d(a.low1, b.low1) <= std::max({5.f, a.noiseLow, b.noiseLow}), L"dentro da margem anunciada: média %.1f%%, 1%% low %.1f%%, 0,1%% low %.1f%% (margens %.1f/%.1f e %.1f/%.1f)", d(a.avg, b.avg), d(a.low1, b.low1), d(a.low01, b.low01), a.noise, b.noise, a.noiseLow, b.noiseLow);
    }
    joinBench();
}

// Custo do painel: alterna testes com e sem ele.
static void hud() {
    startSensors();
    for (int i = 0; i < 4; i++) { startBench(scenes(1, 1, i % 2 == 1)); while (benchState().running) Sleep(100); }
    stopSensors();
    auto h = benchHistory();
    CHECK(benchState().completed == 4, L"quatro execuções: %s", benchState().message.c_str());
    if (benchState().completed == 4) {
        auto* r = &h[h.size() - 4];
        for (int i = 0; i < 4; i++) out(fmt(L"  painel %s: GPU %.0f CPU %.0f comb %.0f | média %.0f 1%% %.0f | ruído %.1f%%", i % 2 ? L"sim" : L"não", r[i].phase[0], r[i].phase[1], r[i].phase[2], r[i].avg, r[i].low1, r[i].noise));
        float off = std::max(r[0].avg, r[2].avg), on = std::max(r[1].avg, r[3].avg);
        CHECK(on > off * .97f, L"custo do painel na média: %.1f%%", (1 - on / off) * 100);
    }
    joinBench();
}

// Overlay e painel do benchmark nunca podem aparecer juntos.
static void swap() {
    auto mine = [](const wchar_t* cls) {
        for (HWND w = nullptr; (w = FindWindowExW(nullptr, w, cls, nullptr)) != nullptr;) {
            DWORD pid;
            GetWindowThreadProcessId(w, &pid);
            if (pid == GetCurrentProcessId() && IsWindowVisible(w)) return true;
        }
        return false;
    };
    startSensors();
    overlayStart();
    OverlayConfig c;
    c.enabled = true;
    overlayConfigure(c);
    Sleep(1500);
    CHECK(mine(L"GameTuneOverlay"), L"overlay visível antes do teste");
    startBench(scenes(1, .4, true));
    int both = 0, seen = 0;
    while (benchState().running) { if (mine(L"GameTuneBench")) { seen++; both += mine(L"GameTuneOverlay"); } Sleep(2); }
    CHECK(seen > 100 && !both, L"sobreposição em %d de %d leituras: %s", both, seen, benchState().message.c_str());
    Sleep(1500);
    CHECK(mine(L"GameTuneOverlay"), L"overlay volta depois do teste");
    overlayStop();
    stopSensors();
    joinBench();
}

// Execuções seguidas no mesmo processo devem ter o mesmo desempenho.
static void again() {
    startSensors();
    float lo = 1e9f, hi = 0;
    for (int i = 0; i < 3; i++) {
        startBench(scenes(1, .6, true));
        int fg = 0, n = 0;
        while (benchState().running) { Sleep(100); HWND w = FindWindowW(L"GameTuneBench", nullptr); if (w) { n++; fg += GetForegroundWindow() == w; } }
        if (benchHistory().empty()) { CHECK(false, L"%s", benchState().message.c_str()); break; }
        auto r = benchHistory().back();
        auto s = sensorsNow();
        lo = std::min(lo, r.avg); hi = std::max(hi, r.avg);
        CHECK(fg >= n - 6, L"em primeiro plano");
        out(fmt(L"  %d: média %.0f GPU %.0f CPU %.0f comb %.0f ruído %.1f%% | 1o plano %d/%d | %d °C %d MHz", i, r.avg, r.phase[0], r.phase[1], r.phase[2], r.noise, fg, n, s.gpuTemp, s.gpuClock));
    }
    CHECK(hi / lo < 1.05f, L"execuções seguidas equivalentes: diferença de %.1f%%", (hi / lo - 1) * 100);
    stopSensors();
    joinBench();
}

// Escolha de componentes e durações, sem rodar cenas.
static void choice() {
    const std::vector<TestDisk> two = {{L'C', true, L""}, {L'D', false, L""}};
    BenchOptions o;
    CHECK(plannedRounds(o, PartGpu) == 3 && plannedRounds(o, PartDisk) == 1, L"Rápido mantém as 3 rodadas de antes");
    double quick = benchSeconds(o, two);
    o.pace = Pace::Precise;
    CHECK(plannedRounds(o, PartRam) == 5 && benchSeconds(o, two) > quick, L"Preciso dura mais: %.0f s contra %.0f s", benchSeconds(o, two), quick);
    o.pace = Pace::Custom;
    o.custom[PartCpu] = 99; o.custom[PartGpu] = 0;
    CHECK(plannedRounds(o, PartCpu) == kMaxRounds && plannedRounds(o, PartGpu) == kMinRounds, L"rodadas limitadas à faixa válida");
    o = {};
    for (int i = 1; i < PartCount; i++) o.parts[i] = false;
    CHECK(benchSeconds(o, two) < 20, L"só GPU: %.0f s", benchSeconds(o, two));
    o.pace = Pace::Endurance; o.minutes = 10; o.parts[PartDisk] = true;
    CHECK(!willTest(o, PartDisk, 2) && benchSeconds(o, two) == 600, L"Resistência não inclui discos");
    o.pace = Pace::Quick;
    CHECK(!willTest(o, PartDisk, 0), L"sem disco escolhido não há teste de disco");

    float na = 0, nb = 0;
    CHECK(medianOf({100, 102, 98}, na) == 100 && medianOf({100, 102, 98, 101, 99, 100, 102, 98, 101, 99}, nb) == 100 && nb < na, L"mais rodadas, menos incerteza: %.1f%% e %.1f%%", na, nb);

    // Cada componente é comparado com o último teste que o incluiu.
    auto mk = [](int level, std::initializer_list<int> parts, int rounds, float fps) {
        BenchResult r;
        r.gpu = L"Placa"; r.level = level; r.flow = true;
        for (int p : parts) { r.rounds[p] = rounds; if (p < 3) r.phase[p] = fps; }
        return r;
    };
    std::vector<BenchResult> h = {mk(0, {PartGpu, PartCpu, PartGame, PartRam}, 3, 100), mk(2, {PartGpu, PartCpu, PartGame}, 3, 110), mk(2, {PartGpu}, 3, 120), mk(2, {PartGpu}, 5, 130)};
    o = {};
    CHECK(pickResult(h, PartGpu, true, o) == &h[2] && pickResult(h, PartCpu, true, o) == &h[1] && pickResult(h, PartCpu, false, o) == &h[0], L"teste só de GPU não apaga a comparação da CPU");
    CHECK(!pickResult(h, PartRam, true, o), L"componente não testado fica sem resultado");
    o.pace = Pace::Precise;
    CHECK(pickResult(h, PartGpu, true, o) == &h[3] && !pickResult(h, PartGpu, false, o), L"durações diferentes não se misturam");
    o.pace = Pace::Quick; o.preset = 2;
    CHECK(!pickResult(h, PartGpu, true, o) && pickResult(h, PartRam, false, o) == &h[0], L"carga separa as cenas, mas não a RAM");
    h.push_back(mk(0, {PartGpu}, 3, 200)); h.back().gpu = L"Outra";
    o.preset = 1;
    CHECK(!pickResult(h, PartGame, true, o) && pickResult(h, PartGpu, false, o) == &h[4], L"placa nova recomeça a comparação das cenas");

    // Cena contínua do jogo completo.
    BenchResult was = mk(0, {PartGame, PartRam}, 3, 100);
    was.flow = false;
    o = {};
    CHECK(!pickResult({was}, PartGame, false, o) && pickResult({was}, PartRam, false, o), L"cena curta antiga não se compara com a contínua, mas a RAM sim");
    for (bool flow : {false, true}) { BenchResult now; was.flow = flow; CHECK(parseBenchLine(benchLine(was), now) && now.flow == flow, L"tipo de cena gravado e lido"); }
    std::wstring v20 = benchLine(was);
    BenchResult prior;
    CHECK(parseBenchLine(v20.substr(0, v20.rfind(L'\t')), prior) && !prior.flow && prior.rounds[PartRam] == 3, L"linha da versão 2.0 aceita");
    CHECK(flowNoise({{100, 110, 120, 130, 140}}) < 8 && flowNoise({{100, 100, 100}}) == 0 && flowNoise({{100, 130, 100, 130}}) > flowNoise({{100, 110, 120, 130}}), L"cenário que muda aos poucos pesa menos que oscilação");
    o.pace = Pace::Custom; o.custom[PartGame] = 30;
    for (int i = 0; i < PartCount; i++) o.parts[i] = i == PartGame;
    CHECK(std::fabs(benchSeconds(o, {}) - (96 + 4 * .8 + 6.3)) < .1, L"96 s de jogo em quatro voltas: %.1f s", benchSeconds(o, {}));
    CHECK(settleSeconds() == 0 || GetTickCount64() < 180000, L"sem mudança recente, sem espera");

    // Resistência: queda por calor, desempenho estável e interrupção.
    std::vector<std::pair<double, float>> laps, flat;
    for (int i = 1; i <= 75; i++) { laps.push_back({i * 4., i < 10 ? 140.f : 122.f}); flat.push_back({i * 4., 100.f + i % 3}); }
    Endure e;
    summarize(e, laps);
    e.tempMax = 84;
    CHECK(e.first == 140 && e.last == 122 && e.laps.size() == 75, L"começo %.0f e fim %.0f", e.first, e.last);
    BenchResult r;
    r.minutes = 5;
    r.endure = {e, {}};
    r.endure[1].part = PartCpu; summarize(r.endure[1], flat);
    auto f = enduranceFindings(r);
    CHECK(f.size() == 2 && f[0].sev == Severity::Warn && f[1].sev == Severity::Good, L"%s / %s", f[0].title.c_str(), f[1].title.c_str());
    r.endure[0].hot = true;
    CHECK(enduranceFindings(r)[0].sev == Severity::Critical, L"%s", enduranceFindings(r)[0].title.c_str());
    BenchResult q;
    CHECK(parseBenchLine(benchLine(r), q) && benchLine(q) == benchLine(r) && q.endure.size() == 2 && q.endure[0].hot && q.endure[1].laps.size() == 75, L"Resistência gravada e lida sem perda");
    BenchResult v = mk(0, {PartCpu}, 3, 90);
    v.series.assign(60, 7);
    CHECK(phaseSeries(v, PartCpu).size() == 60 && phaseSeries(v, PartGpu).empty(), L"gráfico só da cena medida");
    // Linha real da versão 1.5, com 39 colunas.
    auto cols = split(benchLine(mk(0, {PartGpu, PartCpu, PartGame}, 3, 50)), L'\t');
    std::wstring old;
    for (int i = 0; i < 39; i++) old += (i ? L"\t" : L"") + cols[i];
    CHECK(parseBenchLine(old, q) && q.rounds[PartGpu] == 3 && !q.rounds[PartRam], L"resultado da versão 1.5 entra como Rápido");
}

// Testes parciais e Resistência de verdade, em versão curta.
static void partial() {
    startSensors();
    auto go = [](const BenchOptions& o) { int was = benchState().completed; startBench(o); while (benchState().running) Sleep(100); return benchState().completed == was + 1; };
    auto only = [](std::initializer_list<int> parts) { BenchOptions o; for (bool& p : o.parts) p = false; for (int p : parts) o.parts[p] = true; o.secs = .8; return o; };
    double t0 = nowSeconds();
    bool ok = go(only({PartGpu}));
    CHECK(ok && benchHistory().back().phase[0] > 0 && benchHistory().back().phase[1] == 0 && benchHistory().back().cpuFps == 0 && benchHistory().back().caps[0].fps > 0 && benchHistory().back().parts.cpu1 == 0, L"só GPU em %.0f s: %s", nowSeconds() - t0, benchState().message.c_str());
    ok = go(only({PartCpu, PartRam}));
    auto r = benchHistory().back();
    CHECK(ok && r.phase[1] > 0 && r.phase[0] == 0 && r.caps[0].fps == 0 && r.parts.cpuN > 0 && r.parts.ramGBs > 0 && r.parts.disks.empty(), L"só CPU e RAM: %s", benchState().message.c_str());
    auto o = only({PartRam, PartDisk});
    auto d = testDisks();
    for (size_t i = 1; i < d.size(); i++) o.skipDisks += d[i].letter;
    ok = go(o);
    r = benchHistory().back();
    CHECK(ok && r.avg == 0 && r.parts.disks.size() == 1 && r.parts.ramGBs > 0, L"só RAM e um disco, sem cenas: %s", benchState().message.c_str());
    o = only({PartGpu, PartCpu, PartGame, PartRam, PartDisk});
    o.pace = Pace::Endurance; o.minutes = 1; o.secs = .4;
    t0 = nowSeconds();
    ok = go(o);
    r = benchHistory().back();
    CHECK(ok && r.endure.size() == 4 && r.minutes == 1 && r.parts.disks.empty(), L"Resistência nos quatro componentes em %.0f s: %s", nowSeconds() - t0, benchState().message.c_str());
    for (auto& e : r.endure) { out(fmt(L"  %s: %.0f para %.0f, %zu voltas, %d a %d °C, clock %d a %d", partName(e.part), e.first, e.last, e.laps.size(), e.temp0, e.tempMax, e.clock0, e.clock1)); CHECK(e.first > 0 && e.last > 0 && e.laps.size() > 2, L"voltas medidas"); }
    CHECK(!go(only({})), L"nada marcado: %s", benchState().message.c_str());
    stopSensors();
    joinBench();
}

// Temas legíveis, itens do overlay e exclusão do histórico.
static void looks() {
    auto lum = [](UINT32 c) { auto f = [](double v) { v /= 255; return v <= .03928 ? v / 12.92 : std::pow((v + .055) / 1.055, 2.4); }; return .2126 * f(c >> 16 & 255) + .7152 * f(c >> 8 & 255) + .0722 * f(c & 255); };
    auto ratio = [&](UINT32 a, UINT32 b) { double x = lum(a), y = lum(b); return (std::max(x, y) + .05) / (std::min(x, y) + .05); };
    for (auto& t : kThemes) {
        double text = 99, big = 99;
        for (UINT32 bg : {t.bg, t.panel, t.panel2, t.side, t.pick}) for (UINT32 c : {t.text, t.dim, t.soft}) text = std::min(text, ratio(c, bg));
        for (UINT32 c : {t.accent, t.warn, t.bad, t.cyan}) text = std::min(text, ratio(c, t.panel));
        for (auto [a, b] : {std::pair{t.ink, t.accent}, {t.ink, t.bad}}) text = std::min(text, ratio(a, b));
        big = std::min({ratio(t.onViolet, t.violet), ratio(t.violet, t.panel), ratio(t.edge, t.panel) * 2});
        CHECK(text >= 4.5 && big >= 3, L"%s: contraste mínimo %.1f no texto e %.1f nos controles", t.name, text, big);
    }
    CHECK(resolveTheme(kThemeWindows) == 1 || resolveTheme(kThemeWindows) == 2, L"Seguir o Windows: %s", kThemes[resolveTheme(kThemeWindows)].name);
    CHECK(resolveTheme(-3) == kThemeDefault && resolveTheme(77) == kThemeDefault && !wcscmp(kThemes[kThemeDefault].name, L"Escuro"), L"Escuro é o padrão, também para tema inválido");

    OverlayConfig c, d;
    CHECK(overlayFlags(c) == 0x1FF && overlayItems().size() == 19, L"os itens de antes vêm marcados e os novos não: %X", overlayFlags(c));
    for (auto& i : overlayItems()) { d = {}; overlaySetFlags(d, 0); d.*i.on = true; OverlayConfig e; overlaySetFlags(e, overlayFlags(d)); if (!(e.*i.on) || !overlayFlags(d) || (overlayFlags(d) & (overlayFlags(d) - 1))) CHECK(false, L"%s não é salvo", i.name); }
    Sensors s;
    FpsStats f;
    overlaySetFlags(d, ~0u);
    const size_t blind = overlayRows(d, f, s).size();
    s.gpuTemp = 84; s.gpuHotspot = 95; s.gpuLoad = 99; s.gpuClock = 2700; s.gpuPower = 280; s.gpuFan = 60; s.gpuLimit = 2; s.vramTemp = 80; s.vramTotal = 24ull << 30; s.vramUsed = 18ull << 30;
    s.cpuTemp = 70; s.cpuLoad = 20; s.cpuClock = 4500; s.cpuCore = 97; s.ramTotal = 32ull << 30; s.ramUsed = 15ull << 30;
    auto rows = overlayRows(d, f, s);
    CHECK(blind == 6 && rows.size() == 16, L"sem sensores, %zu linhas; com todos, %zu", blind, rows.size());
    for (auto& r : rows) out(L"    " + r.name + L" | " + r.value + fmt(L" [%d]", r.tone));
    d.cpuLoad = false;
    CHECK(overlayRows(d, f, s).size() == 16, L"uso da GPU sozinho continua em uma linha");

    // Histórico gravado como no uso real.
    std::wstring file;
    for (int i = 0; i < 5; i++) {
        BenchResult r;
        r.when = fmt(L"2026-12-22 10:0%d:00", i); r.gpu = L"Placa"; r.level = i % 2 * 2;
        r.rounds[PartGpu] = 3; r.phase[0] = 100.f + i;
        file += benchLine(r) + L"\n";
    }
    writeFileAtomic(g_dataDir + L"\\benchmarks.tsv", toUtf8(file));
    auto h = benchHistory();
    CHECK(h.size() == 5 && inComparison(h, h[4]) && inComparison(h, h[3]) && !inComparison(h, h[2]) && !inComparison(h, h[0]), L"só o último de cada lado está em uso");
    BenchOptions o;
    CHECK(deleteBench({h[4].when}) && benchHistory().size() == 4, L"um teste excluído");
    h = benchHistory();
    auto* before = pickResult(h, PartGpu, false, o);
    CHECK(before && before->phase[0] == 102, L"o teste anterior equivalente assume a comparação");
    std::string raw;
    readFile(g_dataDir + L"\\benchmarks.tsv", raw);
    CHECK(split(fromUtf8(raw), L'\n').size() == 5, L"arquivo gravado sem o teste excluído");
    HANDLE hold = CreateFileW((g_dataDir + L"\\benchmarks.tsv").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(!deleteBench({h[0].when}) && benchHistory().size() == 4, L"falha ao gravar não exclui nada");
    CloseHandle(hold);
    std::set<std::wstring> all;
    for (auto& r : h) all.insert(r.when);
    CHECK(deleteBench(all) && benchHistory().empty(), L"histórico inteiro excluído");

    s = {};
    startSensors();
    for (int i = 0; i < 12 && (s = sensorsNow()).cpuCore < 0; i++) Sleep(1000);
    Sleep(1500);
    s = sensorsNow();
    stopSensors();
    out(fmt(L"  ventoinha %d%%, limite %d, CPU %d MHz, núcleo máx. %d%%, VRAM %.1f/%.0f GB", s.gpuFan, s.gpuLimit, s.cpuClock, s.cpuCore, s.vramUsed / 1073741824., s.vramTotal / 1073741824.));
    CHECK(s.cpuClock > 400 && s.cpuClock < 7000 && s.cpuCore >= s.cpuLoad - 15 && s.vramTotal > 0, L"novas leituras plausíveis");
}

// Passeio pela cidade: nada é salvo e Esc encerra sem erro. A Resistência antiga não se mistura com a nova.
static void tour() {
    auto wait = [] { while (benchState().running) Sleep(50); };
    const size_t had = benchHistory().size();
    const int done = benchState().completed;
    BenchOptions o = scenes(0, 3.2, true);
    o.tour = true;
    CHECK(std::fabs(benchSeconds(o, {}) - kTourSecs) < .01, L"duração prevista do passeio: %.0f s", benchSeconds(o, {}));
    double t0 = nowSeconds();
    startBench(o);
    wait();
    CHECK(benchState().message == L"Passeio encerrado." && nowSeconds() - t0 >= kTourSecs, L"passeio inteiro em %.0f s: %s", nowSeconds() - t0, benchState().message.c_str());
    startBench(o);
    Sleep(2500);
    cancelBench();
    wait();
    CHECK(benchState().message == L"Passeio encerrado.", L"passeio interrompido: %s", benchState().message.c_str());
    CHECK(benchHistory().size() == had && benchState().completed == done, L"passeio não entra no histórico");
    joinBench();
}
// Ninguém se atravessa no trecho a pé do passeio, em quadros lentos ou rápidos.
static void walkers() {
    // Marcha: o pé apoiado não desliza, a sola não entra no chão e o joelho dobra como o de uma pessoa.
    for (float speed : {.6f, 1.2f, 1.5f, 1.78f}) {
        namespace pp = vf::people;
        using namespace DirectX;
        pp::Look who;
        who.toeOut = 0;
        const float length = pp::strideOf(who, speed);
        float slip = 0, sink = 0, most = 0, least = 9, rest = 0;
        for (int i = 0; i <= 400; i++) {
            const float u = i / 400.f;
            pp::Pose pose;
            pp::walk(pose, who, u * XM_2PI, length, 0, 0, 0, 0, u * length, false, 0);  // perna esquerda, desde o toque do calcanhar
            auto at = [&](int bone, float z) { XMFLOAT3 p; XMStoreFloat3(&p, XMVector3Transform(XMVectorSet(-pp::kHip, pp::kSole, z, 1), pose.bone[bone])); return p; };
            for (float z : {-.07f, pp::kBall}) sink = std::min(sink, at(pp::FOOT_B, z).y);
            sink = std::min(sink, at(pp::TOE_B, .18f).y);
            if (u >= .12f && u <= .34f) { const float z = at(pp::FOOT_B, 0).z; if (u < .1226f) rest = z; slip = std::max(slip, std::fabs(z - rest)); least = std::min(least, pose.knee[0]); }
            most = std::max(most, pose.knee[0]);
        }
        CHECK(slip < .004f && sink > -.02f, L"a %.1f m/s, pé apoiado desliza %.1f mm e entra %.1f mm no chão", speed, slip * 1000, -sink * 1000);
        CHECK(least > 0 && least < .45f && most > .7f && most < 1.3f, L"joelho de %.0f a %.0f graus", least * 57.3f, most * 57.3f);
    }
    Microsoft::WRL::ComPtr<ID3D11Device> dev;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
    CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx)), L"placa de vídeo aberta");
    Scene city;
    std::wstring err;
    const bool ready = city.init(dev.Get(), ctx.Get(), 1024, err) && city.resize(640, 360, 1, 16 / 9.f, err);
    CHECK(ready, L"cena criada %s", err.c_str());
    if (!ready) return;
    for (int fps : {30, 120}) {
        SceneLoad l;
        l.agents = 420; l.cars = 120;
        city.begin(Shot::Tour, l);
        float least = city.clearance();
        for (int i = 1; i <= 21 * fps; i++) { city.simulate((float)i / fps, 1.f / fps); least = std::min(least, city.clearance()); }
        CHECK(least > 0, L"a %d quadros por segundo, menor folga entre pessoas de %.2f m", fps, least);
    }
}
static void circuit() {
    // Medidas gravadas até a versão 1.7 têm dez campos; as novas, onze.
    BenchResult r;
    r.when = L"x"; r.gpu = L"Placa"; r.minutes = 5;
    Endure e;
    e.part = PartGpu; e.first = 100; e.last = 95; e.laps = {100, 95}; e.circuit = true;
    r.endure = {e, e};
    r.endure[1].part = PartCpu; r.endure[1].circuit = false;
    std::wstring line = benchLine(r), old = line;
    BenchResult q;
    CHECK(parseBenchLine(line, q) && q.endure.size() == 2 && q.endure[0].circuit && !q.endure[1].circuit && benchLine(q) == line, L"circuito gravado e lido");
    for (const wchar_t* tail : {L":1;", L":0;"}) old.replace(old.find(tail), 3, L";");
    CHECK(parseBenchLine(old, q) && q.endure.size() == 2 && q.endure[0].laps.size() == 2 && !q.endure[0].circuit, L"Resistência da 1.7 lida");
    BenchOptions o;
    o.pace = Pace::Endurance; o.minutes = 5;
    std::vector<BenchResult> h{q};
    h[0].gpu = L"Placa";
    CHECK(!pickResult(h, PartGpu, false, o) && pickResult(h, PartCpu, false, o), L"cena antiga fora da comparação; CPU continua valendo");
    h.push_back(r);
    CHECK(pickResult(h, PartGpu, false, o) == &h[1], L"cena nova comparável");

    // Trechos com pesos bem diferentes, queda de 10% e uma primeira volta atrapalhada por outro programa.
    std::vector<std::pair<double, float>> laps;
    const float weight[] = {1, 1.4f, .8f, 1.1f, .6f, 1.3f, .9f, .9f};
    for (int i = 0; i < 80; i++) laps.push_back({i * 3.8, 100 * weight[i % 8] * (1 - .1f * i / 79) * (i == 2 || i == 3 ? .6f : 1)});
    levelPieces(laps);
    float worst = 0;
    for (int i = 0; i < 80; i++) if (i != 2 && i != 3) worst = std::max(worst, std::fabs(laps[i].second / (100 - 10.f * i / 79) - 1) * 100);
    CHECK(worst < 1.5f && laps[2].second < 65, L"cenário descontado, com erro de até %.1f%%, e a interferência fica só onde ocorreu", worst);

    // Duas voltas em tamanho real: sem calor, trechos diferentes têm de dar perto de 100%.
    o = scenes(1, 3.2, true);
    o.pace = Pace::Endurance; o.minutes = 1;
    for (bool& p : o.parts) p = false;
    o.parts[PartGpu] = true;
    startBench(o);
    while (benchState().running) Sleep(100);
    auto all = benchHistory();
    CHECK(!all.empty() && all.back().endure.size() == 1, L"%s", benchState().message.c_str());
    if (!all.empty() && all.back().endure.size() == 1) {
        const Endure& m = all.back().endure[0];
        std::wstring s;
        std::vector<float> dev;
        for (size_t i = 0; i < m.laps.size(); i++) { s += fmt(L" %.1f", m.laps[i] / m.first * 100); dev.push_back(std::fabs(m.laps[i] / m.first - 1) * 100); }
        std::sort(dev.begin(), dev.end());
        CHECK(m.circuit && m.laps.size() >= 14 && m.laps.size() <= 17 && m.secs < 66, L"%zu trechos em %.0f s, %.0f FPS:%s", m.laps.size(), m.secs, m.first, s.c_str());
        CHECK(!dev.empty() && dev[dev.size() / 2] < 4, L"trechos comparáveis: diferença típica de %.1f%%", dev.empty() ? -1.f : dev[dev.size() / 2]);
    }
    joinBench();
}

// Dados da época em que o app se chamava VoltFrame.
static void rename() {
    const std::wstring from = g_dataDir + L"\\antiga", to = g_dataDir + L"\\nova";
    auto put = [](const std::wstring& p, const std::string& s) { writeFileAtomic(p, s); };
    auto get = [](const std::wstring& p) { std::string s; return readFile(p, s) ? s : std::string("-"); };
    auto gone = [](const std::wstring& p) { return GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES; };
    for (auto& d : {from, to}) for (auto f : {L"\\backup.dat", L"\\config.dat", L"\\benchmarks.tsv"}) DeleteFileW((d + f).c_str());
    RemoveDirectoryW(from.c_str());
    CreateDirectoryW(to.c_str(), nullptr);
    CHECK(adoptOldData(from, to), L"sem pasta antiga não há o que trazer");

    CreateDirectoryW(from.c_str(), nullptr);
    put(from + L"\\backup.dat", "VOLTFRAME1\t2\t2026-12-22 10:00:00\t1\nreg\tx\ta\tb\t1\t4\t00000000\n");
    put(from + L"\\benchmarks.tsv", "antes");
    CHECK(adoptOldData(from, to) && gone(from), L"tudo trazido e pasta antiga removida");
    CHECK(get(to + L"\\benchmarks.tsv") == "antes", L"histórico de benchmark trazido");
    const std::wstring dir = g_dataDir;
    g_dataDir = to;
    Backup b;
    CHECK(loadBackup(b) == LoadResult::Ok && b.level == 2 && b.entries.size() == 1, L"backup antigo aceito");
    g_dataDir = dir;

    CreateDirectoryW(from.c_str(), nullptr);
    put(to + L"\\config.dat", "novo");
    put(from + L"\\config.dat", "velho");
    CHECK(adoptOldData(from, to) && get(to + L"\\config.dat") == "novo" && get(from + L"\\config.dat") == "velho", L"arquivo atual não é substituído nem o antigo apagado");

    DeleteFileW((to + L"\\backup.dat").c_str());
    put(from + L"\\backup.dat", "x");
    HANDLE h = CreateFileW((from + L"\\backup.dat").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(!adoptOldData(from, to) && gone(to + L"\\backup.dat"), L"backup preso impede de continuar");
    CloseHandle(h);
    CHECK(adoptOldData(from, to) && get(to + L"\\backup.dat") == "x", L"nova tentativa traz o backup");
    put(from + L"\\backup.dat", "y");
    CHECK(adoptOldData(from, to) && get(to + L"\\backup.dat") == "x" && get(from + L"\\backup.dat") == "y", L"com dois backups, nenhum se perde");
}

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::wstring w = argc > 1 ? argv[1] : L"";
    initDataDir();
    g_dataDir += L"-" + w;
    CreateDirectoryW(g_dataDir.c_str(), nullptr);
    const std::map<std::wstring, void (*)()> all = {{L"engine", engine}, {L"tuning", tuning}, {L"info", info}, {L"verdict", verdict}, {L"services", services}, {L"rename", rename}, {L"choice", choice}, {L"looks", looks}, {L"tour", tour}, {L"walkers", walkers}, {L"circuit", circuit}, {L"partial", partial}, {L"parts", parts}, {L"gpu", gpu}, {L"cpu", cpu}, {L"ram", ram}, {L"bench", bench}, {L"repeat", repeat}, {L"hud", hud}, {L"again", again}, {L"swap", swap}};
    auto it = all.find(w);
    if (it == all.end()) { out(L"uso: tests engine|tuning|info|verdict|services|rename|choice|looks|tour|walkers|circuit|partial|parts|gpu|cpu|ram|bench|repeat|hud|again|swap"); return 2; }
    out(L"== " + w);
    it->second();
    out(g_fail ? fmt(L"== %d falha(s)", g_fail) : L"== tudo certo");
    return g_fail ? 1 : 0;
}
