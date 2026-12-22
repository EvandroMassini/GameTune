#include "tweaks.h"
#include "nvidia.h"
#include "system.h"
#include <powrprof.h>
#include <taskschd.h>
#include <wrl/client.h>
#include <srrestoreptapi.h>
#include <algorithm>

namespace vf {

const wchar_t* levelName(int l) {
    static const wchar_t* n[] = {L"Original", L"Mínimo", L"Médio", L"Máximo", L"Opcional"};
    return n[std::clamp(l, 0, 4)];
}

bool Tweak::active() const {
    return !ops.empty() && std::all_of(ops.begin(), ops.end(), [](auto& o) { return o->active(); });
}

namespace {

std::wstring winError(DWORD e) {
    wchar_t b[256]{};
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, b, 256, nullptr);
    std::wstring s = b;
    while (!s.empty() && (s.back() == L'\r' || s.back() == L'\n')) s.pop_back();
    return s.empty() ? fmt(L"erro %lu", e) : s;
}

// ---------- registro ----------
struct RegOp : Op {
    std::wstring path, name;
    RegValue target;
    RegOp(std::wstring p, std::wstring n, RegValue v) : path(std::move(p)), name(std::move(n)), target(std::move(v)) {}
    virtual RegValue wanted() { return target; }
    bool active() override {
        RegValue v;
        return regRead(path, name, v) && v == wanted();
    }
    bool capture(Entry& e) override {
        RegValue v;
        if (!regRead(path, name, v)) return false;
        e.kind = L"reg";
        e.a = path;
        e.b = name;
        e.c = v.exists ? std::to_wstring(v.type) : L"-";
        e.d = hexEncode(v.data);
        // Primeira chave inexistente do caminho: serve para não deixar chaves vazias ao reverter.
        for (size_t p = path.find(L'\\', 5); ; p = path.find(L'\\', p + 1)) {
            std::wstring k = path.substr(0, p);
            if (!regKeyExists(k)) { e.e = k; break; }
            if (p == std::wstring::npos) break;
        }
        return true;
    }
    bool apply(std::wstring& err) override {
        LSTATUS s = regWrite(path, name, wanted());
        if (s) err = winError(s);
        return s == 0;
    }
};

bool restoreReg(const Entry& e, std::wstring& err) {
    LSTATUS s;
    if (e.c == L"-") {
        s = regDeleteValue(e.a, e.b);
    } else {
        RegValue v;
        v.exists = true;
        v.type = wcstoul(e.c.c_str(), nullptr, 10);
        if (!hexDecode(e.d, v.data)) { err = L"backup ilegível"; return false; }
        s = regWrite(e.a, e.b, v);
    }
    if (s) { err = winError(s); return false; }
    if (!e.e.empty())
        for (std::wstring k = e.a; k.size() >= e.e.size(); k = k.substr(0, k.find_last_of(L'\\'))) regDeleteKeyIfEmpty(k);
    return true;
}

// Valor "a=1;b=0;" usado pelo DirectX: altera só as opções pedidas e mantém as demais.
struct DxSettingsOp : RegOp {
    std::vector<std::pair<std::wstring, std::wstring>> want;
    DxSettingsOp(std::vector<std::pair<std::wstring, std::wstring>> w)
        : RegOp(L"HKCU\\Software\\Microsoft\\DirectX\\UserGpuPreferences", L"DirectXUserGlobalSettings", {}), want(std::move(w)) {}
    RegValue wanted() override {
        std::wstring out;
        auto left = want;
        for (auto& part : split(regGetString(path, name), L';')) {
            size_t eq = part.find(L'=');
            if (eq == std::wstring::npos) continue;
            std::wstring k = part.substr(0, eq), v = part.substr(eq + 1);
            for (auto it = left.begin(); it != left.end(); ++it)
                if (it->first == k) { v = it->second; left.erase(it); break; }
            out += k + L"=" + v + L";";
        }
        for (auto& [k, v] : left) out += k + L"=" + v + L";";
        return regString(out);
    }
};

// Teclas de aderência, de filtro e de alternância: tira só o bit do atalho e mantém o resto.
struct HotkeyOp : RegOp {
    HotkeyOp(const wchar_t* key) : RegOp(std::wstring(L"HKCU\\Control Panel\\Accessibility\\") + key, L"Flags", {}) {}
    RegValue wanted() override {
        std::wstring now = regGetString(path, name);
        return regString(std::to_wstring((now.empty() ? 0u : wcstoul(now.c_str(), nullptr, 10)) & ~4ul));
    }
};

// ---------- tarefas agendadas ----------
struct Bstr {
    BSTR b;
    explicit Bstr(const std::wstring& s) : b(SysAllocString(s.c_str())) {}
    Bstr(const Bstr&) = delete;
    ~Bstr() { SysFreeString(b); }
};
Microsoft::WRL::ComPtr<IRegisteredTask> findTask(const std::wstring& path) {
    Microsoft::WRL::ComPtr<ITaskService> s;
    Microsoft::WRL::ComPtr<ITaskFolder> f;
    Microsoft::WRL::ComPtr<IRegisteredTask> t;
    VARIANT none{};
    size_t cut = path.find_last_of(L'\\');
    if (FAILED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&s))) || FAILED(s->Connect(none, none, none, none)) ||
        FAILED(s->GetFolder(Bstr(path.substr(0, cut)).b, &f)) || FAILED(f->GetTask(Bstr(path.substr(cut + 1)).b, &t))) return nullptr;
    return t;
}
struct TaskOp : Op {
    std::wstring path;
    explicit TaskOp(std::wstring p) : path(std::move(p)) {}
    static bool set(const std::wstring& path, bool on, std::wstring& err) {
        auto t = findTask(path);
        HRESULT hr = t ? t->put_Enabled(on ? VARIANT_TRUE : VARIANT_FALSE) : HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
        if (FAILED(hr)) err = winError((DWORD)hr);
        return SUCCEEDED(hr);
    }
    static bool enabled(const std::wstring& path, bool& on) {
        auto t = findTask(path);
        VARIANT_BOOL v = VARIANT_FALSE;
        if (!t || FAILED(t->get_Enabled(&v))) return false;
        on = v != VARIANT_FALSE;
        return true;
    }
    bool active() override { bool on; return enabled(path, on) && !on; }
    bool capture(Entry& e) override {
        bool on;
        if (!enabled(path, on)) return false;
        e.kind = L"task"; e.a = path; e.b = on ? L"1" : L"0";
        return true;
    }
    bool apply(std::wstring& err) override { return set(path, false, err); }
};

// ---------- serviços ----------
struct ScHandle {
    SC_HANDLE h;
    ~ScHandle() { if (h) CloseServiceHandle(h); }
    operator SC_HANDLE() const { return h; }
};

std::set<std::wstring>* g_fake = nullptr;  // só nos testes

struct ServiceOp : Op {
    std::wstring name;
    explicit ServiceOp(std::wstring n) : name(std::move(n)) {}
    std::wstring key() const { return L"HKLM\\SYSTEM\\CurrentControlSet\\Services\\" + name; }
    static bool running(const std::wstring& n) {
        if (g_fake) return g_fake->count(n) > 0;
        ScHandle m{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
        ScHandle s{m ? OpenServiceW(m, n.c_str(), SERVICE_QUERY_STATUS) : nullptr};
        SERVICE_STATUS st{};
        return s && QueryServiceStatus(s, &st) && st.dwCurrentState == SERVICE_RUNNING;
    }
    bool active() override {
        DWORD v = 0;
        return regGetDword(key(), L"Start", v) && v == SERVICE_DISABLED;
    }
    bool capture(Entry& e) override {
        DWORD v = 0, delayed = 0;
        if (!regGetDword(key(), L"Start", v)) return false;
        regGetDword(key(), L"DelayedAutostart", delayed);
        e.kind = L"svc";
        e.a = name;
        e.b = std::to_wstring(v);
        e.c = std::to_wstring(delayed);
        e.d = running(name) ? L"1" : L"0";
        return true;
    }
    static bool configure(const std::wstring& n, DWORD start, bool delayed, bool run, std::wstring& err) {
        if (g_fake) {
            if (run) g_fake->insert(n); else g_fake->erase(n);
            return regWrite(ServiceOp(n).key(), L"Start", regDword(start)) == ERROR_SUCCESS;
        }
        ScHandle m{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
        ScHandle s{m ? OpenServiceW(m, n.c_str(), SERVICE_CHANGE_CONFIG | SERVICE_START | SERVICE_STOP | SERVICE_QUERY_STATUS)
                     : nullptr};
        if (!s || !ChangeServiceConfigW(s, SERVICE_NO_CHANGE, start, SERVICE_NO_CHANGE, nullptr, nullptr, nullptr, nullptr,
                                        nullptr, nullptr, nullptr)) {
            err = winError(GetLastError());
            return false;
        }
        if (start == SERVICE_AUTO_START) {
            SERVICE_DELAYED_AUTO_START_INFO d{delayed};
            ChangeServiceConfig2W(s, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &d);
        }
        // Parar/iniciar é melhor esforço: a configuração já garante o estado no próximo boot.
        SERVICE_STATUS st{};
        if (run) StartServiceW(s, 0, nullptr);
        else ControlService(s, SERVICE_CONTROL_STOP, &st);
        return true;
    }
    bool apply(std::wstring& err) override { return configure(name, SERVICE_DISABLED, false, false, err); }
};

// ---------- energia ----------
// GUID fixo: se o programa for interrompido no meio, o plano criado ainda pode ser localizado.
const GUID kPlan = {0x5f0e6d1a, 0x7c42, 0x4b8e, {0x9a, 0x31, 0x56, 0x4f, 0x4c, 0x54, 0x46, 0x52}};
const GUID kHighPerf = {0x8c5e7fda, 0xe8bf, 0x4a96, {0x9a, 0x85, 0xa6, 0xe2, 0x3a, 0x8c, 0x63, 0x5c}};
const GUID kBalanced = {0x381b4222, 0xf694, 0x41f0, {0x96, 0x85, 0xff, 0x5b, 0xb2, 0x60, 0xdf, 0x2e}};
const GUID kSubProc = {0x54533251, 0x82be, 0x4824, {0x96, 0xc1, 0x47, 0xb6, 0x0b, 0x74, 0x0d, 0x00}};
const GUID kMinState = {0x893dee8e, 0x2bef, 0x41e0, {0x89, 0xc6, 0xb5, 0x5d, 0x09, 0x29, 0x96, 0x4c}};
const GUID kParkMin = {0x0cc5b647, 0xc1df, 0x4637, {0x89, 0x1a, 0xde, 0xc3, 0x5c, 0x31, 0x85, 0x83}};
const GUID kSubUsb = {0x2a737441, 0x1930, 0x4402, {0x8d, 0x77, 0xb2, 0xbe, 0xbb, 0xa3, 0x08, 0xa3}};
const GUID kUsbSuspend = {0x48e6b7a6, 0x50f5, 0x4782, {0xa5, 0xd4, 0x53, 0xbb, 0x8f, 0x07, 0xe2, 0x26}};
const GUID kSubPcie = {0x501a4d13, 0x42af, 0x4429, {0x9f, 0xd1, 0xa8, 0x21, 0x8c, 0x26, 0x8e, 0x20}};
const GUID kAspm = {0xee12f906, 0xd277, 0x404b, {0xb6, 0xda, 0xe5, 0xfa, 0x1a, 0x57, 0x6d, 0xf5}};

const GUID kBoostMode = {0xbe337238, 0x0d82, 0x4146, {0xa9, 0x60, 0x4f, 0x37, 0x49, 0xd4, 0x70, 0xc7}};
const GUID kEpp = {0x36687f9e, 0xe3a5, 0x4dbf, {0xb1, 0xdc, 0x15, 0xeb, 0x38, 0x1c, 0x68, 0x63}};
const GUID kSubDisk = {0x0012ee47, 0x9041, 0x4b5d, {0x9b, 0x77, 0x53, 0x5f, 0xba, 0x8b, 0x14, 0x42}};
const GUID kDiskIdle = {0x6738e2c4, 0xe8a5, 0x4a42, {0xb1, 0x6a, 0xe0, 0x40, 0xe7, 0x69, 0x75, 0x6e}};
const GUID kSubWifi = {0x19cbb8fa, 0x5279, 0x450e, {0x9f, 0xac, 0x8a, 0x3d, 0x5f, 0xed, 0xd0, 0xc1}};
const GUID kWifiSaving = {0x12bbebe6, 0x58d6, 0x4636, {0x95, 0xbb, 0x32, 0x17, 0xef, 0x86, 0x7c, 0x1a}};

std::wstring guidText(const GUID& g) { wchar_t b[64]; StringFromGUID2(g, b, 64); return b; }

bool activeScheme(GUID& out) {
    GUID* p = nullptr;
    if (PowerGetActiveScheme(nullptr, &p)) return false;
    out = *p;
    LocalFree(p);
    return true;
}

struct PowerOp : Op {
    bool active() override { GUID g; return activeScheme(g) && g == kPlan; }
    bool capture(Entry& e) override {
        GUID g;
        if (!activeScheme(g)) return false;
        e.kind = L"power";
        e.a = guidText(g == kPlan ? kBalanced : g);
        return true;
    }
    bool apply(std::wstring& err) override {
        GUID dst = kPlan, *pd = &dst;
        PowerDeleteScheme(nullptr, &kPlan);
        DWORD r = PowerDuplicateScheme(nullptr, &kHighPerf, &pd);
        if (r) { pd = &dst; r = PowerDuplicateScheme(nullptr, &kBalanced, &pd); }
        if (r) { err = winError(r); return false; }
        const wchar_t name[] = L"GameTune Gaming";
        PowerWriteFriendlyName(nullptr, &kPlan, nullptr, nullptr, (UCHAR*)name, sizeof name);
        // Só valores "na tomada": em notebook, a bateria mantém o comportamento original.
        auto set = [](const GUID& sub, const GUID& s, DWORD v) { PowerWriteACValueIndex(nullptr, &kPlan, &sub, &s, v); };
        set(kSubProc, kMinState, 100);
        set(kSubProc, kParkMin, 100);
        set(kSubUsb, kUsbSuspend, 0);
        set(kSubPcie, kAspm, 0);
        set(kSubProc, kBoostMode, 2);
        set(kSubProc, kEpp, 0);
        set(kSubDisk, kDiskIdle, 0);
        set(kSubWifi, kWifiSaving, 0);
        r = PowerSetActiveScheme(nullptr, &kPlan);
        if (r) err = winError(r);
        return r == 0;
    }
};

bool restorePower(const Entry& e, std::wstring& err) {
    GUID g;
    if (FAILED(CLSIDFromString(e.a.c_str(), &g))) { err = L"backup ilegível"; return false; }
    GUID now;
    // Se o usuário trocou de plano depois do ajuste, a escolha dele prevalece.
    if (activeScheme(now) && now == kPlan) {
        DWORD r = PowerSetActiveScheme(nullptr, &g);
        if (r) r = PowerSetActiveScheme(nullptr, &kBalanced);
        if (r) { err = winError(r); return false; }
    }
    PowerDeleteScheme(nullptr, &kPlan);
    return true;
}

// ---------- NVIDIA ----------
struct NvOp : Op {
    uint32_t id, value;
    NvOp(uint32_t i, uint32_t v) : id(i), value(v) {}
    bool active() override {
        nv::Setting s;
        return nv::drsGet(id, s) && s.origin != nv::Origin::Absent && s.value == value;
    }
    bool capture(Entry& e) override {
        nv::Setting s;
        if (!nv::drsGet(id, s)) return false;
        e.kind = L"nvdrs";
        e.a = std::to_wstring(id);
        e.b = std::to_wstring((int)s.origin);
        e.c = std::to_wstring(s.value);
        return true;
    }
    bool apply(std::wstring& err) override {
        if (nv::drsSet(id, value)) return true;
        err = L"o driver NVIDIA recusou a alteração";
        return false;
    }
};

// ---------- mouse ----------
struct MouseOp : Op {
    static bool get(int (&v)[3]) { return SystemParametersInfoW(SPI_GETMOUSE, 0, v, 0); }
    static bool set(int (&v)[3]) { return SystemParametersInfoW(SPI_SETMOUSE, 0, v, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE); }
    bool active() override { int v[3]; return get(v) && !v[0] && !v[1] && !v[2]; }
    bool capture(Entry& e) override {
        int v[3];
        if (!get(v)) return false;
        e.kind = L"mouse";
        e.a = std::to_wstring(v[0]); e.b = std::to_wstring(v[1]); e.c = std::to_wstring(v[2]);
        return true;
    }
    bool apply(std::wstring& err) override {
        int v[3]{};
        if (set(v)) return true;
        err = winError(GetLastError());
        return false;
    }
};

// ---------- monitor ----------
struct DisplayOp : Op {
    std::wstring device;
    DWORD hz;
    DisplayOp(std::wstring d, DWORD h) : device(std::move(d)), hz(h) {}
    static bool mode(const std::wstring& dev, DEVMODEW& m) {
        m = {};
        m.dmSize = sizeof m;
        return EnumDisplaySettingsW(dev.c_str(), ENUM_CURRENT_SETTINGS, &m);
    }
    static bool setHz(const std::wstring& dev, DWORD hz, std::wstring& err) {
        DEVMODEW m;
        if (!mode(dev, m)) { err = L"monitor desconectado"; return false; }
        m.dmDisplayFrequency = hz;
        m.dmFields = DM_DISPLAYFREQUENCY | DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
        if (ChangeDisplaySettingsExW(dev.c_str(), &m, nullptr, CDS_TEST, nullptr) != DISP_CHANGE_SUCCESSFUL ||
            ChangeDisplaySettingsExW(dev.c_str(), &m, nullptr, CDS_UPDATEREGISTRY, nullptr) != DISP_CHANGE_SUCCESSFUL) {
            err = L"o monitor recusou a taxa de atualização";
            return false;
        }
        return true;
    }
    bool active() override { DEVMODEW m; return mode(device, m) && m.dmDisplayFrequency >= hz; }
    bool capture(Entry& e) override {
        DEVMODEW m;
        if (!mode(device, m)) return false;
        e.kind = L"display";
        e.a = device;
        e.b = std::to_wstring(m.dmDisplayFrequency);
        return true;
    }
    bool apply(std::wstring& err) override { return setHz(device, hz, err); }
};

bool restoreEntry(const Entry& e, std::wstring& err) {
    auto num = [](const std::wstring& s) { return wcstoul(s.c_str(), nullptr, 10); };
    if (e.kind == L"reg") return restoreReg(e, err);
    if (e.kind == L"svc" && !regKeyExists(ServiceOp(e.a).key())) return true;  // o programa foi desinstalado: não há o que restaurar
    if (e.kind == L"svc") return ServiceOp::configure(e.a, num(e.b), num(e.c) != 0, e.d == L"1", err);
    if (e.kind == L"task") return TaskOp::set(e.a, e.b == L"1", err);
    if (e.kind == L"power") return restorePower(e, err);
    if (e.kind == L"nvdrs") {
        if (nv::drsRestore(num(e.a), {(nv::Origin)num(e.b), (uint32_t)num(e.c)})) return true;
        err = L"o driver NVIDIA recusou a restauração";
        return false;
    }
    if (e.kind == L"mouse") {
        int v[3] = {_wtoi(e.a.c_str()), _wtoi(e.b.c_str()), _wtoi(e.c.c_str())};
        return MouseOp::set(v);
    }
    if (e.kind == L"display") return DisplayOp::setHz(e.a, num(e.b), err);
    if (e.kind == L"gpuoc")
        return nv::setOffset(nv::Clock::Core, _wtoi(e.a.c_str()), &err) & nv::setOffset(nv::Clock::Memory, _wtoi(e.b.c_str()), &err);
    err = L"tipo de backup desconhecido";
    return false;
}

void broadcast() {
    DWORD_PTR r;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"ImmersiveColorSet", SMTO_ABORTIFHUNG, 300, &r);
}

std::wstring backupPath() { return g_dataDir + L"\\backup.dat"; }

bool archiveBackup() {
    std::wstring t = timestamp();
    std::replace(t.begin(), t.end(), L':', L'-');
    std::replace(t.begin(), t.end(), L' ', L'_');
    return MoveFileExW(backupPath().c_str(), (g_dataDir + L"\\backup-" + t + L".revertido").c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

bool isStartup(const Entry& e) { return e.tweak.rfind(L"startup:", 0) == 0; }
bool isPause(const Entry& e) { return e.tweak.rfind(L"pause:", 0) == 0; }
bool isService(const Entry& e) { return isPause(e) || e.tweak.rfind(L"service:", 0) == 0; }

// keepLevel: o PC segue otimizado mesmo que não reste nada no backup.
std::atomic<double> g_changed{-1e9};
struct Changing { ~Changing() { g_changed = nowSeconds(); } };

Report revertWhere(const std::function<bool(const Entry&)>& pick, const Progress& progress, bool keepLevel = false) {
    Changing mark;
    Report r;
    Backup b;
    LoadResult lr = loadBackup(b);
    if (lr == LoadResult::Invalid) r.errors.push_back(L"O arquivo de backup está danificado ou não é confiável; nada foi alterado.");
    if (lr != LoadResult::Ok) return r;
    auto catalog = buildCatalog();
    std::vector<Entry> kept;
    size_t total = b.entries.size(), n = 0;
    for (size_t i = total; i-- > 0;) {
        const Entry e = b.entries[i];
        if (!pick(e)) { kept.insert(kept.begin(), e); continue; }
        std::wstring name = isStartup(e) ? L"Inicialização de " + e.tweak.substr(8) : isService(e) ? L"Serviço " + e.a : e.tweak, err;
        for (auto& t : catalog)
            if (t.id == e.tweak) { name = t.name; r.reboot |= t.reboot; }
        if (progress) progress(L"Revertendo: " + name, (float)n / total);
        n++;
        if (restoreEntry(e, err)) r.reverted++;
        else { r.errors.push_back(name + L": " + err); kept.insert(kept.begin(), e); }
    }
    b.entries = kept;
    if (kept.empty() && !(keepLevel && b.level != Original)) {
        if (!archiveBackup()) r.errors.push_back(L"Tudo foi revertido, mas o arquivo de backup não pôde ser arquivado.");
    } else if (!saveBackup(b)) {
        r.errors.push_back(L"Não foi possível atualizar o arquivo de backup.");
    }
    broadcast();
    return r;
}

std::shared_ptr<Op> reg(const std::wstring& p, const std::wstring& n, DWORD v) { return std::make_shared<RegOp>(p, n, regDword(v)); }

}  // namespace

LoadResult loadBackup(Backup& b) {
    b = {};
    if (GetFileAttributesW(backupPath().c_str()) == INVALID_FILE_ATTRIBUTES) return LoadResult::None;
    std::string raw;
    if (!isTrustedFile(backupPath()) || !readFile(backupPath(), raw)) return LoadResult::Invalid;
    auto lines = split(fromUtf8(raw), L'\n');
    auto head = split(lines[0], L'\t');
    // Identificador do formato, mantido do nome antigo do app para aceitar os backups já feitos.
    if (head.size() != 4 || head[0] != L"VOLTFRAME1") return LoadResult::Invalid;
    b.level = _wtoi(head[1].c_str());
    b.created = head[2];
    size_t count = _wtoi(head[3].c_str());
    for (size_t i = 1; i < lines.size(); i++) {
        if (lines[i].empty()) continue;
        auto f = split(lines[i], L'\t');
        if (f.size() != 7) return LoadResult::Invalid;
        b.entries.push_back({f[0], f[1], f[2], f[3], f[4], f[5], f[6]});
    }
    return b.entries.size() == count ? LoadResult::Ok : LoadResult::Invalid;
}

bool saveBackup(const Backup& b) {
    std::wstring s = fmt(L"VOLTFRAME1\t%d\t%s\t%zu\n", b.level, b.created.c_str(), b.entries.size());
    for (auto& e : b.entries)
        s += e.kind + L"\t" + e.tweak + L"\t" + e.a + L"\t" + e.b + L"\t" + e.c + L"\t" + e.d + L"\t" + e.e + L"\n";
    return writeFileAtomic(backupPath(), toUtf8(s));
}

bool rememberOriginal(const Entry& e) {
    Backup b;
    LoadResult r = loadBackup(b);
    if (r == LoadResult::Invalid) return false;
    if (r == LoadResult::None) b.created = timestamp();
    // O primeiro estado registrado é o original; os seguintes já são ajustes.
    for (auto& x : b.entries)
        if (x.kind == e.kind && x.tweak == e.tweak && (e.kind != L"reg" || (x.a == e.a && x.b == e.b))) return true;
    b.entries.push_back(e);
    return saveBackup(b);
}

double secondsSinceChange() { return nowSeconds() - g_changed; }
Report revertAll(const Progress& p) { return revertWhere([](const Entry&) { return true; }, p); }
Report revertTweak(const std::wstring& id) { return revertWhere([&](const Entry& e) { return e.tweak == id; }, nullptr); }

bool setStartup(const Startup& s, bool enable, std::wstring& err) {
    if (s.key.empty() || (s.name + s.key + s.value).find_first_of(L"\t\n") != std::wstring::npos) { err = L"este item não pode ser alterado aqui"; return false; }
    RegValue v;
    if (s.store) v = regDword(enable ? 2 : 1);
    else {
        // Mesmo formato do Gerenciador de Tarefas: estado e, se desativado, o momento.
        v.exists = true;
        v.type = REG_BINARY;
        v.data.assign(12, 0);
        v.data[0] = enable ? 2 : 3;
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        if (!enable) memcpy(v.data.data() + 4, &now, 8);
    }
    RegOp op(s.key, s.value, v);
    Entry e;
    e.tweak = L"startup:" + s.name;
    if (!op.capture(e) || !rememberOriginal(e)) { err = L"não foi possível gravar o backup; nada foi alterado"; return false; }
    return op.apply(err);
}

bool holdService(const Service& s, Hold why, bool& pending, std::wstring& err) {
    pending = false;
    const std::wstring id = (why == Hold::Pause ? L"pause:" : L"service:") + s.name;
    ServiceOp op(s.name);
    DWORD start = 0;
    regGetDword(op.key(), L"Start", start);
    Backup b;
    if (loadBackup(b) == LoadResult::Invalid) { err = L"o arquivo de backup está danificado; nada foi alterado"; return false; }
    auto held = std::find_if(b.entries.begin(), b.entries.end(), [&](const Entry& x) { return isService(x) && x.a == s.name; });
    const bool known = held != b.entries.end();
    if (known && held->tweak != id) {
        held->tweak = id;
        if (!saveBackup(b)) { err = L"não foi possível gravar o backup; nada foi alterado"; return false; }
    }
    if (start != SERVICE_AUTO_START) {
        if (known) return true;
        err = L"o serviço não inicia com o Windows; não há o que parar";
        return false;
    }
    if (s.risk == ServiceRisk::Locked || s.name.find_first_of(L"\t\n,") != std::wstring::npos) { err = L"este serviço não pode ser alterado aqui"; return false; }
    if (!known) {
        Entry e;
        e.tweak = id;
        if (!op.capture(e) || !rememberOriginal(e)) { err = L"não foi possível gravar o backup; nada foi alterado"; return false; }
    }
    // Manual nos programas, que podem iniciar o serviço quando precisarem. Os do Windows voltariam sozinhos.
    if (!ServiceOp::configure(s.name, s.windows ? SERVICE_DISABLED : SERVICE_DEMAND_START, false, false, err)) {
        // Nada mudou: um registro no backup faria Reverter tudo falhar sempre neste item.
        if (!known && loadBackup(b) == LoadResult::Ok) {
            std::erase_if(b.entries, [&](const Entry& x) { return x.tweak == id; });
            if (b.entries.empty() && b.level == Original) DeleteFileW(backupPath().c_str());
            else saveBackup(b);
        }
        return false;
    }
    for (int i = 0; i < 50 && ServiceOp::running(s.name); i++) Sleep(100);
    pending = ServiceOp::running(s.name);
    return true;
}

bool releaseService(const std::wstring& name, std::wstring& err) {
    Report r = revertWhere([&](const Entry& e) { return isService(e) && e.a == name; }, nullptr, true);
    if (!r.ok()) err = r.errors[0];
    return r.ok();
}

Report pauseServices(const std::vector<Service>& all, const std::set<std::wstring>& names, const Progress& progress) {
    Changing mark;
    Report r = revertWhere([&](const Entry& e) { return isPause(e) && !names.count(e.a); }, progress, true);
    Backup b;
    if (loadBackup(b) == LoadResult::Invalid) return r;
    auto held = heldServices(b);
    size_t n = 0;
    for (auto& s : all) {
        DWORD start = 0;
        if (!names.count(s.name)) continue;
        if (progress) progress(L"Pausando: " + s.display, (float)n++ / names.size());
        // Relê o registro: a otimização que acabou de rodar pode ter mudado o serviço.
        if (s.risk == ServiceRisk::Locked || !regGetDword(ServiceOp(s.name).key(), L"Start", start) || (start != SERVICE_AUTO_START && !held.count(s.name))) continue;
        bool pending;
        std::wstring err;
        if (!holdService(s, Hold::Pause, pending, err)) { r.errors.push_back(s.display + L": " + err); continue; }
        r.paused++;
        r.pending += pending;
    }
    return r;
}

std::map<std::wstring, Hold> heldServices(const Backup& b) {
    std::map<std::wstring, Hold> m;
    for (auto& e : b.entries) if (isService(e)) m[e.a] = isPause(e) ? Hold::Pause : Hold::Off;
    return m;
}

#ifdef VF_DEV
void fakeServices(std::set<std::wstring>* running) { g_fake = running; }
#endif

Report applyLevel(std::vector<Tweak>& catalog, int level, const std::set<std::wstring>& excluded,
                  const std::set<std::wstring>& optIn, const Progress& progress) {
    Changing mark;
    // Parte sempre do original para que trocar de nível nunca acumule ajustes nem perca o backup.
    // Overclock, programas da inicialização e serviços parados são escolhas à parte e permanecem como estão.
    Report r = revertWhere([](const Entry& e) { return e.kind != L"gpuoc" && !isStartup(e) && !isService(e); }, progress);
    if (!r.ok()) return r;
    r.reverted = 0;
    Backup b;
    if (loadBackup(b) == LoadResult::None) b.created = timestamp();
    b.level = level;
    for (size_t i = 0; i < catalog.size(); i++) {
        Tweak& t = catalog[i];
        bool wanted = t.level == Opcional ? optIn.count(t.id) > 0 : t.level <= level && !excluded.count(t.id);
        if (!wanted || !t.blocked.empty()) continue;
        if (progress) progress(L"Aplicando: " + t.name, (float)i / catalog.size());
        bool changed = false;
        for (auto& op : t.ops) {
            if (op->active()) continue;
            Entry e;
            e.tweak = t.id;
            if (!op->capture(e)) { r.errors.push_back(t.name + L": não foi possível ler o estado atual; ajuste ignorado"); break; }
            b.entries.push_back(e);
            if (!saveBackup(b)) { r.errors.push_back(L"Falha ao gravar o backup; otimização interrompida."); return r; }
            std::wstring err;
            if (!op->apply(err)) { r.errors.push_back(t.name + L": " + err); continue; }
            changed = true;
            if (e.kind == L"display") r.displayChanged = true;
        }
        if (changed) { r.applied++; r.reboot |= t.reboot; }
        else if (t.active()) r.already++;
    }
    // Registra o nível mesmo quando o PC já estava todo ajustado.
    if (!saveBackup(b)) r.errors.push_back(L"Falha ao gravar o backup.");
    broadcast();
    return r;
}

std::vector<Tweak> buildCatalog() {
    const SystemInfo& si = systemInfo();
    std::vector<Tweak> c;
    auto add = [&](const wchar_t* id, int level, int impact, bool reboot, const wchar_t* name, const wchar_t* desc,
                   std::wstring blocked, std::vector<std::shared_ptr<Op>> ops) {
        c.push_back({id, name, desc, level, impact, reboot, std::move(blocked), std::move(ops)});
    };
    const std::wstring gb = L"HKCU\\Software\\Microsoft\\GameBar", cv = L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion",
                       pol = L"HKLM\\SOFTWARE\\Policies\\Microsoft", mm = L"HKLM\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Multimedia\\SystemProfile";

    // ----- mínimo: sem efeito colateral perceptível -----
    add(L"gamemode", Minimo, 2, false, L"Modo de Jogo do Windows", L"Prioriza o jogo na CPU e segura tarefas do Windows Update.", L"",
        {reg(gb, L"AutoGameModeEnabled", 1), reg(gb, L"AllowAutoGameMode", 1)});
    add(L"gamedvr", Minimo, 2, false, L"Gravação em segundo plano desligada", L"Desativa a captura contínua da Xbox Game Bar, que ocupa GPU e disco.", L"",
        {reg(L"HKCU\\System\\GameConfigStore", L"GameDVR_Enabled", 0), reg(cv + L"\\GameDVR", L"AppCaptureEnabled", 0),
         reg(cv + L"\\GameDVR", L"HistoricalCaptureEnabled", 0)});
    add(L"windowed", Minimo, 2, false, L"Otimização de jogos em janela", L"Usa o modo de apresentação flip e VRR em jogos DX10/11 sem borda: menos latência.",
        si.build >= 22000 ? L"" : L"exige Windows 11",
        {std::make_shared<DxSettingsOp>(std::vector<std::pair<std::wstring, std::wstring>>{{L"SwapEffectUpgradeEnable", L"1"}, {L"VRROptimizeEnable", L"1"}})});
    add(L"power", Minimo, 2, false, L"Plano de energia GameTune Gaming", L"Plano próprio sem estacionamento de núcleos nem economia em PCIe, USB, disco e Wi-Fi. Seus planos não são alterados.",
        si.dualCcdX3d ? L"em Ryzen X3D de dois CCDs o estacionamento de núcleos é necessário" : si.hybrid ? L"em CPU híbrida o plano padrão distribui melhor os núcleos P/E" : L"",
        {std::make_shared<PowerOp>()});
    if (nv::drsAvailable())
        add(L"nvpower", Minimo, 2, false, L"NVIDIA: desempenho máximo", L"Evita que a placa reduza o clock no meio da partida. Aumenta o consumo com carga leve.", L"",
            {std::make_shared<NvOp>(0x1057EB71, 1)});

    // ----- médio: mudanças perceptíveis, porém seguras -----
    std::vector<std::shared_ptr<Op>> hz;
    for (auto& m : si.monitors)
        if (m.maxHz > m.hz + 1) hz.push_back(std::make_shared<DisplayOp>(m.device, m.maxHz));
    add(L"refresh", Medio, 3, false, L"Taxa máxima do monitor", L"Usa a maior taxa de atualização disponível na resolução atual.",
        hz.empty() ? L"todos os monitores já estão na taxa máxima" : L"", hz);
    add(L"hags", Medio, 2, true, L"Agendamento de GPU por hardware (HAGS)", L"Reduz o trabalho da CPU na fila da GPU. Necessário para DLSS Frame Generation.",
        si.hagsSupported ? L"" : L"a placa ou o driver não oferece suporte",
        {reg(L"HKLM\\SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers", L"HwSchMode", 2)});
    add(L"mmcss", Medio, 1, true, L"Prioridade multimídia para jogos", L"Reserva menos CPU para tarefas de fundo e eleva a classe Games do agendador.", L"",
        {reg(mm, L"SystemResponsiveness", 10), reg(mm + L"\\Tasks\\Games", L"GPU Priority", 8), reg(mm + L"\\Tasks\\Games", L"Priority", 6),
         std::make_shared<RegOp>(mm + L"\\Tasks\\Games", L"Scheduling Category", regString(L"High")),
         std::make_shared<RegOp>(mm + L"\\Tasks\\Games", L"SFIO Priority", regString(L"High"))});
    add(L"netthrottle", Medio, 1, true, L"Sem limite de rede multimídia", L"Remove o limite de pacotes aplicado enquanto há áudio ou vídeo tocando.", L"",
        {reg(mm, L"NetworkThrottlingIndex", 0xFFFFFFFF)});
    add(L"mouse", Medio, 1, false, L"Aceleração do mouse desligada", L"Movimento 1:1, melhor para mira. Você vai notar a diferença no cursor.", L"", {std::make_shared<MouseOp>()});
    add(L"delivery", Medio, 1, false, L"Sem envio de atualizações a outros PCs", L"O Windows Update continua funcionando, mas sem usar seu upload durante o jogo.", L"",
        {reg(pol + L"\\Windows\\DeliveryOptimization", L"DODownloadMode", 0)});
    add(L"transparency", Medio, 1, false, L"Transparências desligadas", L"Reduz o trabalho de composição da área de trabalho.", L"",
        {reg(cv + L"\\Themes\\Personalize", L"EnableTransparency", 0)});
    add(L"hotkeys", Medio, 1, true, L"Atalhos de acessibilidade sem interromper o jogo", L"Apertar Shift várias vezes não abre mais o aviso das teclas de aderência. Os recursos continuam em Configurações.", L"",
        {std::make_shared<HotkeyOp>(L"StickyKeys"), std::make_shared<HotkeyOp>(L"ToggleKeys"), std::make_shared<HotkeyOp>(L"Keyboard Response")});
    if (nv::drsAvailable()) {
        add(L"nvshader", Medio, 2, false, L"NVIDIA: cache de shaders ampliado", L"Até 100 GB em disco: menos engasgos por recompilação de shaders.",
            si.systemFree < 60ull << 30 ? L"pouco espaço livre no disco do sistema" : L"",
            {std::make_shared<NvOp>(0x00AC8497, 0x19000)});
        add(L"nvlatency", Medio, 2, false, L"NVIDIA: baixa latência", L"Limita a fila a 1 quadro pré-renderizado. Reduz atraso de comando quando a GPU está no limite.", L"",
            {std::make_shared<NvOp>(0x007BA09E, 1)});
    }

    // ----- máximo: abre mão de comodidades -----
    if (nv::drsAvailable())
        add(L"nvtexture", Maximo, 1, false, L"NVIDIA: textura em alto desempenho", L"Filtragem mais rápida, com pequena perda de nitidez em texturas distantes.", L"",
            {std::make_shared<NvOp>(0x00CE2691, 0x14)});
    add(L"throttling", Maximo, 1, true, L"Economia por processo desligada", L"Impede o Windows de reduzir o clock para processos em segundo plano (voz, captura).",
        si.laptop ? L"em notebook reduziria a bateria" : L"",
        {reg(L"HKLM\\SYSTEM\\CurrentControlSet\\Control\\Power\\PowerThrottling", L"PowerThrottlingOff", 1)});
    add(L"bgapps", Maximo, 2, false, L"Apps da Loja em segundo plano bloqueados", L"Apps da Microsoft Store não atualizam nem notificam quando fechados.", L"",
        {reg(pol + L"\\Windows\\AppPrivacy", L"LetAppsRunInBackground", 2)});
    add(L"widgets", Maximo, 1, true, L"Widgets desligados", L"Remove o painel de widgets e seus processos.", si.build >= 22000 ? L"" : L"exige Windows 11",
        {reg(pol + L"\\Dsh", L"AllowNewsAndInterests", 0)});
    add(L"edge", Maximo, 1, false, L"Edge sem processos residentes", L"Desliga a pré-inicialização e a execução em segundo plano do Edge.", L"",
        {reg(pol + L"\\Edge", L"StartupBoostEnabled", 0), reg(pol + L"\\Edge", L"BackgroundModeEnabled", 0)});
    add(L"tips", Maximo, 1, false, L"Sugestões e apps promovidos desligados", L"Impede a instalação silenciosa de apps sugeridos e dicas do Windows.", L"",
        {reg(cv + L"\\ContentDeliveryManager", L"SilentInstalledAppsEnabled", 0), reg(cv + L"\\ContentDeliveryManager", L"SoftLandingEnabled", 0),
         reg(cv + L"\\ContentDeliveryManager", L"SubscribedContent-338389Enabled", 0)});
    add(L"telemetry", Maximo, 1, false, L"Serviço de telemetria desligado", L"Desativa o DiagTrack, que pode usar disco e rede durante o jogo.",
        regKeyExists(L"HKLM\\SYSTEM\\CurrentControlSet\\Services\\DiagTrack") ? L"" : L"serviço ausente", {std::make_shared<ServiceOp>(L"DiagTrack")});
    add(L"sysmain", Maximo, 1, false, L"SysMain desligado", L"Dispensa a pré-carga de programas. Só vale a pena com SSD.",
        si.systemOnSsd ? L"" : L"o Windows está em HD, onde o SysMain ajuda", {std::make_shared<ServiceOp>(L"SysMain")});
    std::vector<std::shared_ptr<Op>> tasks;
    const std::wstring tw = L"\\Microsoft\\Windows\\";
    for (std::wstring t : {L"Application Experience\\Microsoft Compatibility Appraiser", L"Application Experience\\Microsoft Compatibility Appraiser Exp", L"Application Experience\\ProgramDataUpdater",
                           L"Customer Experience Improvement Program\\Consolidator", L"Customer Experience Improvement Program\\UsbCeip", L"Feedback\\Siuf\\DmClient", L"Feedback\\Siuf\\DmClientOnScenarioDownload"})
        if (bool on; TaskOp::enabled(tw + t, on)) tasks.push_back(std::make_shared<TaskOp>(tw + t));
    add(L"tasks", Maximo, 1, false, L"Tarefas de coleta de dados desligadas", L"O inventário de compatibilidade e os relatórios de uso podem ocupar CPU e disco sem aviso.", tasks.empty() ? L"nenhuma dessas tarefas existe neste Windows" : L"", tasks);
    add(L"startsearch", Maximo, 1, false, L"Pesquisa do Iniciar sem resultados da web", L"O menu Iniciar busca só no PC, sem carregar o conteúdo do Bing.", L"",
        {reg(L"HKCU\\Software\\Policies\\Microsoft\\Windows\\Explorer", L"DisableSearchBoxSuggestions", 1)});
    if (regKeyExists(L"HKLM\\SOFTWARE\\Google\\Chrome") || regKeyExists(L"HKLM\\SOFTWARE\\WOW6432Node\\Google\\Chrome") || regKeyExists(L"HKCU\\Software\\Google\\Chrome"))
        add(L"chrome", Maximo, 1, false, L"Chrome sem processos residentes", L"O Chrome encerra de fato ao ser fechado. Ele passa a exibir \"gerenciado pela organização\".", L"",
            {reg(L"HKLM\\SOFTWARE\\Policies\\Google\\Chrome", L"BackgroundModeEnabled", 0)});
    add(L"animations", Maximo, 1, true, L"Animações de janelas desligadas", L"Janelas e barra de tarefas respondem na hora. Não muda o FPS dentro do jogo.", L"",
        {std::make_shared<RegOp>(L"HKCU\\Control Panel\\Desktop\\WindowMetrics", L"MinAnimate", regString(L"0")), reg(cv + L"\\Explorer\\Advanced", L"TaskbarAnimations", 0)});
    std::vector<std::shared_ptr<Op>> nagle;
    for (auto& i : si.netInterfaces) {
        nagle.push_back(reg(i, L"TcpAckFrequency", 1));
        nagle.push_back(reg(i, L"TCPNoDelay", 1));
    }
    add(L"nagle", Maximo, 1, true, L"Confirmação TCP imediata", L"Pode reduzir a latência em jogos que usam TCP (alguns MMOs). A maioria usa UDP e não muda.",
        nagle.empty() ? L"nenhuma rede ativa" : L"", nagle);

    // ----- opcional: tira algo que faz falta a muita gente, nunca entra no 1 clique -----
    std::wstring hv = !si.hvciRunning ? L"já está desligada" : si.kernelAntiCheat ? L"o anti-cheat instalado pode exigir este recurso" : L"";
    add(L"hvci", Opcional, 3, true, L"Integridade de memória desligada", L"REDUZ A SEGURANÇA. Remove a proteção do kernel contra drivers maliciosos. O ganho varia com o jogo.", hv,
        {reg(L"HKLM\\SYSTEM\\CurrentControlSet\\Control\\DeviceGuard\\Scenarios\\HypervisorEnforcedCodeIntegrity", L"Enabled", 0)});
    c.back().warn = L"A integridade de memória impede que drivers maliciosos assumam o controle do kernel. Desligá-la pode aumentar o FPS em alguns jogos, mas expõe o PC a esse tipo de ataque, e alguns anti-cheats exigem que ela fique ativa.";
    return c;
}

const std::vector<std::pair<const wchar_t*, const wchar_t*>>& rejectedTechniques() {
    static const std::vector<std::pair<const wchar_t*, const wchar_t*>> r = {
        {L"Desligar HPET ou mudar o timer (bcdedit)", L"Causa engasgos e dessincronia em Windows atuais."},
        {L"Forçar timer global de alta resolução", L"Os jogos já pedem a resolução de que precisam; gasta mais energia."},
        {L"Limpar a memória RAM em espera", L"Descarta cache útil; o jogo precisa ler tudo de novo do disco."},
        {L"Desativar o arquivo de paginação", L"Faz jogos fecharem por falta de memória, sem ganho de FPS."},
        {L"Desligar a compressão de memória", L"Com pouca RAM livre, troca CPU barata por leitura de disco."},
        {L"LargeSystemCache e DisablePagingExecutive", L"Herança do Windows Server e do XP; sem efeito em jogos atuais."},
        {L"Win32PrioritySeparation", L"O padrão do Windows para desktop já favorece a janela ativa."},
        {L"SystemResponsiveness = 0", L"O Windows trata valores abaixo de 10 como 20. O app usa 10."},
        {L"Desativar otimizações de tela cheia", L"Força o modo antigo de apresentação, em geral com mais latência."},
        {L"Desligar mitigações Spectre/Meltdown", L"Abre falhas graves de segurança por ganho pequeno em CPUs atuais."},
        {L"Desligar antivírus ou Windows Update", L"Risco alto. O Modo de Jogo já segura as atualizações."},
        {L"Desligar dezenas de serviços do Windows", L"Quase todos só iniciam sob demanda. Parados, não gastam CPU."},
        {L"Remover apps nativos do Windows", L"Fechados, não usam CPU, e a remoção nem sempre pode ser desfeita."},
        {L"Exceções de jogos no antivírus", L"Abre uma brecha para programas maliciosos na pasta do jogo."},
        {L"Desligar a manutenção automática", L"Ela só roda com o PC ocioso e cuida do TRIM do SSD."},
        {L"Moderação de interrupções da rede", L"Reduz microssegundos, mas aumenta o uso de CPU e derruba a conexão ao mudar."},
        {L"Limite de banda reservável (QoS)", L"O Windows não reserva 20% da internet; é um mito."},
        {L"Afinidade de interrupções e modo MSI", L"Drivers atuais já usam MSI. Mudar à mão pode impedir o Windows de iniciar."},
        {L"Forçar Resizable BAR em todos os jogos", L"A NVIDIA só o ativa onde há ganho; em outros jogos ele reduz o FPS."},
        {L"Limpeza de arquivos e do registro", L"Não aumenta FPS e não pode ser revertida."},
        {L"Aumentar a tensão de CPU ou GPU", L"Pode danificar o hardware; o app só desloca o clock."},
    };
    return r;
}

bool createRestorePoint(std::wstring& err) {
    HMODULE m = LoadLibraryExW(L"srclient.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto f = m ? (BOOL(WINAPI*)(PRESTOREPOINTINFOW, PSTATEMGRSTATUS))GetProcAddress(m, "SRSetRestorePointW") : nullptr;
    if (!f) { err = L"a Restauração do Sistema não está disponível"; return false; }
    RESTOREPOINTINFOW i{};
    STATEMGRSTATUS s{};
    i.dwEventType = BEGIN_SYSTEM_CHANGE;
    i.dwRestorePtType = MODIFY_SETTINGS;
    wcscpy_s(i.szDescription, L"Antes do GameTune");
    if (f(&i, &s)) return true;
    err = s.nStatus == ERROR_SERVICE_DISABLED ? L"a Restauração do Sistema está desligada neste PC" : winError(s.nStatus);
    return false;
}

}  // namespace vf
