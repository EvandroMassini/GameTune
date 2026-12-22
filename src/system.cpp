#include "system.h"
#include "nvidia.h"
#include <winternl.h>
#include <winsock2.h>
#include <d3dkmthk.h>
#include <iphlpapi.h>
#include <tlhelp32.h>
#include <winioctl.h>
#include <psapi.h>
#include <shlobj.h>
#include <algorithm>
#include <atomic>

namespace vf {

std::wstring sizeText(uint64_t b) {
    double g = b / 1073741824.0;
    return g >= 1000 ? fmt(L"%.1f TB", g / 1024) : g >= 10 ? fmt(L"%.0f GB", g) : fmt(L"%.1f GB", g);
}

Microsoft::WRL::ComPtr<IDXGIAdapter1> bestAdapter(IDXGIFactory1* f) {
    Microsoft::WRL::ComPtr<IDXGIAdapter1> a;
    Microsoft::WRL::ComPtr<IDXGIFactory6> f6;
    auto real = [&] { DXGI_ADAPTER_DESC1 d; return SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE); };
    if (SUCCEEDED(f->QueryInterface(IID_PPV_ARGS(&f6))))
        for (UINT i = 0; f6->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(a.ReleaseAndGetAddressOf())) == S_OK; i++)
            if (real()) return a;
    for (UINT i = 0; f->EnumAdapters1(i, a.ReleaseAndGetAddressOf()) == S_OK; i++)
        if (real()) return a;
    return nullptr;
}

namespace {

// Serviços do Windows que podem parar sem afetar rede, som, login ou jogos. Os demais ficam de fora de propósito.
// SysMain e telemetria também: já fazem parte do nível Máximo.
const std::pair<const wchar_t*, const wchar_t*> kSpareServices[] = {
    {L"Spooler", L"Impressão: nenhuma impressora funciona, nem \"Imprimir em PDF\"."},
    {L"WSearch", L"Indexação: procurar arquivos fica lento, e a pesquisa do Outlook, limitada."},
    {L"stisvc", L"Scanners e câmeras: digitalizar deixa de funcionar."},
    {L"Fax", L"Envio e recebimento de fax."},
    {L"MapsBroker", L"Mapas offline: deixam de se atualizar."},
    {L"TrkWks", L"Atalhos para arquivos movidos entre discos ou pela rede podem se perder."},
    {L"PcaSvc", L"Assistente de compatibilidade: não sugere correções para programas antigos."}};

std::wstring trim(std::wstring s) {
    while (!s.empty() && (s.back() == L' ' || s.back() == 0)) s.pop_back();
    size_t p = s.find_first_not_of(L' ');
    return p == std::wstring::npos ? L"" : s.substr(p);
}

void readCpu(SystemInfo& s) {
    s.cpu = trim(regGetString(L"HKLM\\HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString"));
    DWORD n = 0;
    GetLogicalProcessorInformationEx(RelationAll, nullptr, &n);
    Bytes buf(n);
    auto base = (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*)buf.data();
    if (!GetLogicalProcessorInformationEx(RelationAll, base, &n)) return;
    int minC = 255, maxC = 0, l3count = 0;
    for (DWORD o = 0; o < n;) {
        auto* p = (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*)(buf.data() + o);
        if (p->Relationship == RelationProcessorCore) {
            s.cores++;
            minC = std::min<int>(minC, p->Processor.EfficiencyClass);
            maxC = std::max<int>(maxC, p->Processor.EfficiencyClass);
            for (int g = 0; g < p->Processor.GroupCount; g++) s.threads += (unsigned)__popcnt64(p->Processor.GroupMask[g].Mask);
        } else if (p->Relationship == RelationCache && p->Cache.Level == 3) {
            s.l3MB += p->Cache.CacheSize >> 20;
            l3count++;
        }
        o += p->Size;
    }
    s.hybrid = maxC > minC;
    s.x3d = s.cpu.find(L"X3D") != std::wstring::npos;
    s.dualCcdX3d = s.x3d && l3count > 1;
}

void readSmbios(SystemInfo& s) {
    DWORD n = GetSystemFirmwareTable('RSMB', 0, nullptr, 0);
    Bytes b(n);
    if (n < 8 || GetSystemFirmwareTable('RSMB', 0, b.data(), n) != n) return;
    const uint8_t *p = b.data() + 8, *end = b.data() + n;
    auto str = [&](const uint8_t* t, int i) -> std::wstring {
        const char* q = (const char*)t + t[1];
        while (i > 1 && q < (const char*)end && *q) { q += strnlen(q, (const char*)end - q) + 1; i--; }
        return i < 1 || q >= (const char*)end ? L"" : trim(fromUtf8(std::string(q, strnlen(q, (const char*)end - q))));
    };
    while (p + 4 <= end && p[1] >= 4 && p + p[1] <= end) {
        uint8_t len = p[1];
        auto w = [&](int o) { return o + 2 <= len ? *(const uint16_t*)(p + o) : 0; };
        if (p[0] == 0 && len > 8) s.bios = str(p, p[5]) + L" (" + str(p, p[8]) + L")";
        else if (p[0] == 2 && len > 5 && s.board.empty()) s.board = str(p, p[4]) + L" " + str(p, p[5]);
        else if (p[0] == 17 && len >= 0x17) {
            RamModule m;
            unsigned sz = w(0x0C);
            if (sz == 0x7FFF && len >= 0x20) m.bytes = (uint64_t)*(const uint32_t*)(p + 0x1C) << 20;
            else if (sz && sz != 0xFFFF) m.bytes = (uint64_t)(sz & 0x7FFF) << (sz & 0x8000 ? 10 : 20);
            if (m.bytes) {
                m.slot = str(p, p[0x10]);
                m.speed = w(0x15);
                m.maker = str(p, p[0x17]);
                m.part = len > 0x1A ? str(p, p[0x1A]) : L"";
                m.configured = w(0x20) ? w(0x20) : m.speed;
                switch (p[0x12]) {
                    case 0x18: s.ramType = L"DDR3"; break;
                    case 0x1A: s.ramType = L"DDR4"; break;
                    case 0x1E: s.ramType = L"LPDDR4"; break;
                    case 0x22: s.ramType = L"DDR5"; break;
                    case 0x23: s.ramType = L"LPDDR5"; break;
                }
                s.ram.push_back(m);
            }
        }
        const uint8_t* q = p + len;
        while (q + 1 < end && (q[0] || q[1])) q++;
        p = q + 2;
    }
}

void readGpus(SystemInfo& s) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory1> f;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return;
    // A mais rápida vem primeiro; ela aparece de novo na enumeração e é ignorada.
    std::vector<ComPtr<IDXGIAdapter1>> list;
    if (auto best = bestAdapter(f.Get())) list.push_back(best);
    ComPtr<IDXGIAdapter1> next;
    for (UINT i = 0; f->EnumAdapters1(i, next.ReleaseAndGetAddressOf()) == S_OK; i++) list.push_back(next);
    const std::wstring cls = L"HKLM\\SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";
    for (auto& a : list) {
        DXGI_ADAPTER_DESC1 d;
        if (FAILED(a->GetDesc1(&d)) || d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        if (std::any_of(s.gpus.begin(), s.gpus.end(), [&](auto& g) { return g.luid.LowPart == d.AdapterLuid.LowPart && g.luid.HighPart == d.AdapterLuid.HighPart; })) continue;
        Gpu g;
        g.name = d.Description;
        g.vram = d.DedicatedVideoMemory;
        g.vendor = d.VendorId;
        g.luid = d.AdapterLuid;
        for (auto& k : regSubkeys(cls)) {
            if (regGetString(cls + L"\\" + k, L"DriverDesc") != g.name) continue;
            g.driver = regGetString(cls + L"\\" + k, L"DriverVersion");
            g.driverDate = regGetString(cls + L"\\" + k, L"DriverDate");
        }
        auto dt = split(g.driverDate, L'-');
        if (dt.size() == 3) {
            SYSTEMTIME st{}, now;
            st.wMonth = (WORD)_wtoi(dt[0].c_str()); st.wDay = (WORD)_wtoi(dt[1].c_str()); st.wYear = (WORD)_wtoi(dt[2].c_str());
            GetSystemTime(&now);
            FILETIME x, y;
            if (SystemTimeToFileTime(&st, &x) && SystemTimeToFileTime(&now, &y))
                g.driverAgeDays = (int)((((int64_t)y.dwHighDateTime << 32 | y.dwLowDateTime) - ((int64_t)x.dwHighDateTime << 32 | x.dwLowDateTime)) / 864000000000ll);
        }
        // 32.0.16.2147 -> 621.47
        if (g.vendor == 0x10DE) {
            std::wstring digits;
            for (wchar_t c : g.driver) if (iswdigit(c)) digits += c;
            if (digits.size() > 5) { digits = digits.substr(digits.size() - 5); g.driver = digits.substr(0, 3) + L"." + digits.substr(3); }
        }
        if (s.gpus.empty()) {
            D3DKMT_OPENADAPTERFROMLUID o{g.luid};
            if (D3DKMTOpenAdapterFromLuid(&o) >= 0) {
                D3DKMT_WDDM_2_7_CAPS caps{};
                D3DKMT_QUERYADAPTERINFO q{o.hAdapter, KMTQAITYPE_WDDM_2_7_CAPS, &caps, sizeof caps};
                if (D3DKMTQueryAdapterInfo(&q) >= 0) { s.hagsSupported = caps.HwSchSupported; s.hagsEnabled = caps.HwSchEnabled; }
                D3DKMT_CLOSEADAPTER c{o.hAdapter};
                D3DKMTCloseAdapter(&c);
            }
        }
        s.gpus.push_back(g);
    }
    nv::Link l;
    if (nv::readLink(l)) { s.bar1 = l.bar1; s.pcieWidth = l.width; s.pcieMaxWidth = l.maxWidth; s.pcieMaxGen = l.maxGen; }
}

void readMonitors(SystemInfo& s) {
    DISPLAY_DEVICEW d{sizeof d};
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &d, 0); i++) {
        if (!(d.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
        DEVMODEW c{}, m{};
        c.dmSize = m.dmSize = sizeof(DEVMODEW);
        if (!EnumDisplaySettingsW(d.DeviceName, ENUM_CURRENT_SETTINGS, &c)) continue;
        Monitor o{d.DeviceName, L"Monitor", c.dmPelsWidth, c.dmPelsHeight, c.dmDisplayFrequency, c.dmDisplayFrequency};
        DISPLAY_DEVICEW md{sizeof md};
        if (EnumDisplayDevicesW(d.DeviceName, 0, &md, 0)) o.name = md.DeviceString;
        for (DWORD k = 0; EnumDisplaySettingsW(d.DeviceName, k, &m); k++)
            if (m.dmPelsWidth == o.w && m.dmPelsHeight == o.h && m.dmBitsPerPel == c.dmBitsPerPel && !(m.dmDisplayFlags & DM_INTERLACED))
                o.maxHz = std::max(o.maxHz, m.dmDisplayFrequency);
        s.monitors.push_back(o);
    }
}

void readDisks(SystemInfo& s) {
    wchar_t win[MAX_PATH];
    GetWindowsDirectoryW(win, MAX_PATH);
    std::wstring drive(win, 2);
    DWORD sysDisk = ~0u, n;
    HANDLE v = CreateFileW((L"\\\\.\\" + drive).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (v != INVALID_HANDLE_VALUE) {
        STORAGE_DEVICE_NUMBER sn;
        if (DeviceIoControl(v, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &sn, sizeof sn, &n, nullptr)) sysDisk = sn.DeviceNumber;
        CloseHandle(v);
    }
    ULARGE_INTEGER fr, tot;
    if (GetDiskFreeSpaceExW((drive + L"\\").c_str(), nullptr, &tot, &fr)) { s.systemFree = fr.QuadPart; s.systemSize = tot.QuadPart; }
    for (DWORD i = 0; i < 16; i++) {
        HANDLE h = CreateFileW(fmt(L"\\\\.\\PhysicalDrive%lu", i).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        Disk d;
        d.number = i;
        BYTE buf[1024]{};
        STORAGE_PROPERTY_QUERY q{StorageDeviceProperty, PropertyStandardQuery};
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, buf, sizeof buf - 1, &n, nullptr)) {
            auto* x = (STORAGE_DEVICE_DESCRIPTOR*)buf;
            if (x->ProductIdOffset) d.model = trim(fromUtf8((char*)buf + x->ProductIdOffset));
            d.bus = x->BusType == BusTypeNvme ? L"NVMe" : x->BusType == BusTypeSata ? L"SATA" : x->BusType == BusTypeUsb ? L"USB" : L"";
        }
        DEVICE_SEEK_PENALTY_DESCRIPTOR sp{};
        q.PropertyId = StorageDeviceSeekPenaltyProperty;
        d.ssd = d.bus == L"NVMe" ||
                (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &sp, sizeof sp, &n, nullptr) && !sp.IncursSeekPenalty);
        DISK_GEOMETRY_EX g{};
        if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0, &g, sizeof g, &n, nullptr)) d.bytes = g.DiskSize.QuadPart;
        d.system = i == sysDisk;
        if (d.system) s.systemOnSsd = d.ssd;
        CloseHandle(h);
        s.disks.push_back(d);
    }
}

void readNetwork(SystemInfo& s) {
    ULONG n = 32768;
    Bytes b(n);
    auto* a = (IP_ADAPTER_ADDRESSES*)b.data();
    ULONG r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_GATEWAYS, nullptr, a, &n);
    if (r == ERROR_BUFFER_OVERFLOW) { b.resize(n); a = (IP_ADAPTER_ADDRESSES*)b.data(); r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_GATEWAYS, nullptr, a, &n); }
    if (r) return;
    for (; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || !a->FirstGatewayAddress || (a->IfType != IF_TYPE_ETHERNET_CSMACD && a->IfType != IF_TYPE_IEEE80211)) continue;
        s.netInterfaces.push_back(L"HKLM\\SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters\\Interfaces\\" + fromUtf8(a->AdapterName));
        if (!s.netName.empty()) s.netName += L", ";
        s.netName += std::wstring(a->Description) + (a->IfType == IF_TYPE_IEEE80211 ? L" (Wi-Fi)" : L"");
    }
}

void readSoftware(SystemInfo& s) {
    const std::wstring nt = L"HKLM\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    s.build = (unsigned)_wtoi(regGetString(nt, L"CurrentBuildNumber").c_str());
    DWORD ubr = 0;
    regGetDword(nt, L"UBR", ubr);
    // O registro ainda informa "Windows 10" no Windows 11.
    std::wstring name = regGetString(nt, L"ProductName");
    size_t p = name.find(L"Windows 10");
    if (s.build >= 22000 && p != std::wstring::npos) name.replace(p, 10, L"Windows 11");
    s.os = name + L" " + regGetString(nt, L"DisplayVersion") + fmt(L" (%u.%lu)", s.build, ubr);

    struct { ULONG len, options; } ci{8, 0};
    ULONG ret;
    if (NtQuerySystemInformation((SYSTEM_INFORMATION_CLASS)103, &ci, sizeof ci, &ret) >= 0) s.hvciRunning = ci.options & 0x400;
    for (auto svc : {L"vgk", L"vgc", L"FACEITService", L"FACEIT"})
        s.kernelAntiCheat |= regKeyExists(std::wstring(L"HKLM\\SYSTEM\\CurrentControlSet\\Services\\") + svc);

    std::set<std::wstring> seen;
    const wchar_t* gameApps[] = {L"Steam", L"Epic Games Launcher", L"GOG GALAXY", L"EA app", L"Ubisoft Connect", L"Battle.net", L"Riot Client"};
    for (std::wstring root : {L"HKLM\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", L"HKLM\\SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall",
                              L"HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall"})
        for (auto& k : regSubkeys(root)) {
            std::wstring key = root + L"\\" + k, n = trim(regGetString(key, L"DisplayName"));
            DWORD sysc = 0;
            regGetDword(key, L"SystemComponent", sysc);
            if (n.empty() || sysc || !seen.insert(n).second) continue;
            s.programs.push_back({n, regGetString(key, L"DisplayVersion"), regGetString(key, L"Publisher")});
            for (auto g : gameApps) if (n == g) s.launchers.push_back(n);
        }
    std::sort(s.programs.begin(), s.programs.end(), [](auto& a, auto& b) { return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; });

    // Itens desativados pelo usuário no Gerenciador de Tarefas têm o primeiro byte ímpar.
    const std::wstring approved = L"\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\";
    auto startupOn = [](const std::wstring& key, const std::wstring& n) { RegValue st; regRead(key, n, st); return !st.exists || st.data.empty() || !(st.data[0] & 1); };
    for (std::wstring h : {L"HKLM", L"HKCU"})
        for (auto [run, app] : {std::pair{L"\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run", L"Run"}, std::pair{L"\\SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run", L"Run32"}})
            for (auto& n : regValueNames(h + run)) {
                if (n.empty()) continue;
                s.startup.push_back({n, regGetString(h + run, n), h + approved + app, n, startupOn(h + approved + app, n), false});
            }
    for (auto [id, h] : {std::pair{FOLDERID_Startup, L"HKCU"}, std::pair{FOLDERID_CommonStartup, L"HKLM"}}) {
        PWSTR dir = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &dir))) {
            WIN32_FIND_DATAW fd;
            HANDLE find = FindFirstFileW((std::wstring(dir) + L"\\*").c_str(), &fd);
            if (find != INVALID_HANDLE_VALUE) {
                do {
                    std::wstring n = fd.cFileName, key = h + approved + L"StartupFolder";
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY || !_wcsicmp(n.c_str(), L"desktop.ini")) continue;
                    s.startup.push_back({n.substr(0, n.find_last_of(L'.')), L"Atalho na pasta Inicializar", key, n, startupOn(key, n), false});
                } while (FindNextFileW(find, &fd));
                FindClose(find);
            }
        }
        CoTaskMemFree(dir);
    }
    const std::wstring apps = L"HKCU\\Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\SystemAppData";
    for (auto& pkg : regSubkeys(apps))
        for (auto& t : regSubkeys(apps + L"\\" + pkg)) {
            DWORD st;
            std::wstring key = apps + L"\\" + pkg + L"\\" + t, n = pkg.substr(0, pkg.find(L'_'));
            if (!regGetDword(key, L"State", st) || !st) continue;  // 0: o próprio app não pede para iniciar
            s.startup.push_back({n.substr(n.find_last_of(L'.') + 1), L"App da Microsoft Store", key, L"State", st == 2 || st == 4, true});
        }
    std::stable_sort(s.startup.begin(), s.startup.end(), [](auto& a, auto& b) { return a.enabled > b.enabled; });

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe{sizeof pe};
    std::map<std::wstring, uint64_t> mem;
    wchar_t win[MAX_PATH]{};
    GetWindowsDirectoryW(win, MAX_PATH);
    const std::pair<const wchar_t*, const wchar_t*> ov[] = {{L"RTSS.exe", L"RivaTuner"}, {L"MSIAfterburner.exe", L"MSI Afterburner"}, {L"Discord.exe", L"Discord"},
        {L"GameBar.exe", L"Xbox Game Bar"}, {L"NVIDIA Overlay.exe", L"NVIDIA Overlay"}, {L"GameOverlayUI.exe", L"Steam Overlay"}, {L"obs64.exe", L"OBS Studio"}, {L"Overwolf.exe", L"Overwolf"}};
    std::set<std::wstring> on;
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        s.processes++;
        if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID)) {
            wchar_t img[MAX_PATH * 2]{};
            DWORD len = _countof(img);
            PROCESS_MEMORY_COUNTERS pm{sizeof pm};
            if (pe.th32ProcessID != GetCurrentProcessId() && QueryFullProcessImageNameW(h, 0, img, &len) && _wcsnicmp(img, win, wcslen(win)) && K32GetProcessMemoryInfo(h, &pm, sizeof pm)) {
                std::wstring n = pe.szExeFile;
                mem[n.substr(0, n.find_last_of(L'.'))] += pm.WorkingSetSize;
            }
            CloseHandle(h);
        }
        for (auto& [exe, nm] : ov) if (!_wcsicmp(pe.szExeFile, exe) && on.insert(nm).second) s.overlays.push_back(nm);
    }
    CloseHandle(snap);
    for (auto& m : mem) if (m.second > 400ull << 20) s.heavy.push_back(m);
    std::sort(s.heavy.begin(), s.heavy.end(), [](auto& a, auto& b) { return a.second > b.second; });
    if (SC_HANDLE m = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE)) {
        DWORD need = 0, cnt = 0, res = 0;
        EnumServicesStatusExW(m, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL, nullptr, 0, &need, &cnt, &res, nullptr);
        Bytes b(need + 4096);
        res = 0;
        if (EnumServicesStatusExW(m, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL, b.data(), (DWORD)b.size(), &need, &cnt, &res, nullptr)) {
            auto* e = (ENUM_SERVICE_STATUS_PROCESSW*)b.data();
            for (DWORD i = 0; i < cnt; i++) {
                const auto& st = e[i].ServiceStatusProcess;
                const bool active = st.dwCurrentState != SERVICE_STOPPED;
                s.servicesRunning += active;
                if (st.dwServiceType & (SERVICE_USER_SERVICE | SERVICE_USERSERVICE_INSTANCE)) continue;
                const std::wstring key = std::wstring(L"HKLM\\SYSTEM\\CurrentControlSet\\Services\\") + e[i].lpServiceName;
                wchar_t path[1024]{};
                ExpandEnvironmentStringsW(regGetString(key, L"ImagePath").c_str(), path, _countof(path));
                DWORD start = 0, prot = 0;
                const wchar_t* extra = nullptr;
                for (auto& [n, note] : kSpareServices) if (!_wcsicmp(n, e[i].lpServiceName)) extra = note;
                // Drivers de vídeo, som e rede ficam na pasta do Windows e não entram na lista.
                if (!extra && (!path[0] || containsI(path, std::wstring(win) + L"\\") || containsI(path, L"\\Windows Defender") || !_wcsnicmp(path, L"\\SystemRoot", 11) || !_wcsnicmp(path, L"system32", 8))) continue;
                if (!regGetDword(key, L"Start", start)) continue;
                regGetDword(key, L"LaunchProtected", prot);
                Service v;
                v.name = e[i].lpServiceName; v.display = e[i].lpDisplayName; v.path = path;
                v.automatic = start == SERVICE_AUTO_START; v.running = active;
                if (extra) { v.windows = true; v.note = extra; }
                else classifyService(v, prot != 0);
                s.services.push_back(v);
            }
        }
        CloseServiceHandle(m);
    }
}

std::mutex g_mx;
std::shared_ptr<SystemInfo> g_info;
std::vector<std::shared_ptr<SystemInfo>> g_old;  // mantém válidas as referências já entregues

std::shared_ptr<SystemInfo> collect() {
    auto s = std::make_shared<SystemInfo>();
    SYSTEM_POWER_STATUS ps;
    s->laptop = GetSystemPowerStatus(&ps) && !(ps.BatteryFlag & 128) && ps.BatteryFlag != 255;
    s->power = !s->laptop ? L"Desktop" : ps.ACLineStatus == 1 ? L"Notebook na tomada" : L"Notebook na bateria";
    MEMORYSTATUSEX ms{sizeof ms};
    GlobalMemoryStatusEx(&ms);
    s->ramTotal = ms.ullTotalPhys;
    s->ramFree = ms.ullAvailPhys;
    readCpu(*s);
    readSmbios(*s);
    readGpus(*s);
    readMonitors(*s);
    readDisks(*s);
    readNetwork(*s);
    readSoftware(*s);
    return s;
}
}  // namespace

const SystemInfo& systemInfo() {
    std::lock_guard l(g_mx);
    if (!g_info) g_info = collect();
    return *g_info;
}

void refreshSystemInfo() {
    auto n = collect();
    std::lock_guard l(g_mx);
    if (g_info) g_old.push_back(g_info);
    g_info = n;
}

// Termos curtos só valem como palavra inteira ("Redis", não "Redist"), aceitando nomes como "NordVPNService".
static bool containsWord(const std::wstring& hay, const std::wstring& w) {
    if (w.size() > 5) return containsI(hay, w);
    for (size_t i = 0; i + w.size() <= hay.size(); i++) {
        if (_wcsnicmp(hay.c_str() + i, w.c_str(), w.size())) continue;
        const wchar_t first = hay[i], last = hay[i + w.size() - 1], prev = i ? hay[i - 1] : L' ', next = hay.c_str()[i + w.size()], after = next ? hay.c_str()[i + w.size() + 1] : 0;
        bool start = !iswalnum(first) || !iswalpha(prev) || (iswlower(prev) && iswupper(first));
        bool end = !iswalnum(last) || !iswalpha(next) || (iswupper(next) && (iswlower(last) || iswlower(after)));
        if (start && end) return true;
    }
    return false;
}

void classifyService(Service& s, bool protectedByWindows) {
    struct Group { ServiceRisk risk; const wchar_t* note; std::vector<const wchar_t*> words; };
    using enum ServiceRisk;
    // Vale o primeiro grupo que combinar: do mais sensível para o mais comum.
    static const std::vector<Group> groups = {
        {Locked, L"Segurança: o app não altera antivírus nem firewall.",
         {L"kaspersky", L"avast", L"avg ", L"\\avg\\", L"avira", L"bitdefender", L"eset", L"norton", L"symantec", L"mcafee", L"trend micro", L"sophos", L"malwarebytes", L"f-secure", L"withsecure", L"crowdstrike", L"sentinelone", L"sentinel agent", L"carbon black", L"cylance", L"cortex xdr", L"webroot", L"panda security", L"comodo", L"g data", L"emsisoft", L"zonealarm", L"k7 computing", L"quick heal", L"360 total", L"psafe", L"glasswire", L"antivirus", L"anti-virus", L"antimalware", L"anti-malware", L"firewall", L"endpoint", L"warsaw", L"topaz ofd", L"trusteer"}},
        {Ask, L"Ventoinhas e refrigeração: desligar pode fazer o PC esquentar.",
         {L"fancontrol", L"fan control", L"speedfan", L"argus monitor", L"icue", L"corsair", L"nzxt", L"liquidctl", L"aquacomputer", L"aquasuite", L"l-connect", L"lian li", L"cooler master", L"thermaltake", L"deepcool", L"arctic", L"ek-connect", L"fan xpert", L"cooling", L"thermal"}},
        {Ask, L"Recurso do fabricante do PC: pode controlar ventoinhas, energia, teclas especiais ou luzes.",
         {L"armoury", L"asus", L"rog live", L"lenovo", L"legion", L"dell", L"alienware", L"omen", L"hp inc", L"\\hp\\", L"hewlett", L"acer", L"predatorsense", L"nitrosense", L"\\msi\\", L"micro-star", L"msi center", L"dragon center", L"gigabyte", L"aorus", L"asrock", L"samsung", L"razer", L"logitech", L"lghub", L"steelseries", L"hyperx", L"roccat"}},
        {Ask, L"Banco de dados: sistemas que dependem dele deixam de funcionar.",
         {L"firebird", L"interbase", L"postgres", L"mysql", L"mariadb", L"sql server", L"mssql", L"sqlwriter", L"sqlbrowser", L"oracle", L"mongodb", L"redis", L"db2", L"cassandra", L"elasticsearch", L"influxdb"}},
        {Ask, L"Anti-cheat ou loja de jogos: alguns jogos podem não abrir.",
         {L"easyanticheat", L"easy anti-cheat", L"battleye", L"vanguard", L"faceit", L"punkbuster", L"anticheat", L"anti-cheat", L"gaming services", L"gamingservices", L"xbox", L"gameinput", L"steam", L"epic", L"battle.net", L"battlenet", L"electronic arts", L"origin web", L"ea desktop", L"ubisoft", L"rockstar", L"riot", L"gog"}},
        {Ask, L"Vídeo, som ou rede: recursos do painel do fabricante podem parar.",
         {L"nvidia", L"\\amd\\", L"advanced micro", L"radeon", L"intel(r)", L"\\intel\\", L"intel corporation", L"realtek", L"nahimic", L"sonic studio", L"dolby", L"\\dts", L"creative", L"sound blaster", L"focusrite", L"elgato", L"voicemeeter"}},
        {Ask, L"Rede, VPN ou acesso remoto: a conexão que usa este serviço deixa de funcionar.",
         {L"vpn", L"wireguard", L"tailscale", L"zerotier", L"hamachi", L"radmin", L"cloudflare", L"warp", L"teamviewer", L"anydesk", L"rustdesk", L"parsec", L"sunshine", L"openssh", L"killer", L"logmein", L"splashtop", L"vnc"}},
        {Ask, L"Backup ou sincronização: as cópias automáticas podem parar.",
         {L"acronis", L"veeam", L"macrium", L"easeus", L"aomei", L"paragon", L"carbonite", L"backblaze", L"backup", L"dropbox", L"synology", L"nextcloud"}},
        {Ask, L"Virtualização: máquinas virtuais e contêineres deixam de abrir.",
         {L"vmware", L"virtualbox", L"docker", L"wsl", L"hyper-v", L"bluestacks", L"ldplayer", L"noxplayer"}},
        {Common, L"Pesquisa de uso ou diagnóstico.", {L"telemetry", L"customerresearch", L"customer experience", L"diagnostic", L"crash"}},
        {Common, L"Atualizador: o programa deixa de se atualizar sozinho.", {L"update", L"updater", L"maintenance", L"adobearm", L"\\arm\\"}},
        {Common, L"Impressora ou scanner: recursos extras podem parar.", {L"epson", L"canon", L"brother", L"xerox", L"lexmark", L"kyocera", L"ricoh", L"printer", L"scanner"}},
    };
    // Só o programa, sem os parâmetros; e sem a pasta do usuário, cujo nome poderia combinar por acaso.
    std::wstring path = s.path;
    wchar_t home[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH))
        if (size_t at = path.find(home); at != std::wstring::npos) path.erase(at, wcslen(home));
    const std::wstring hay = s.name + L" | " + s.display + L" | " + path;
    if (protectedByWindows) { s.risk = Locked; s.note = groups[0].note; return; }
    for (auto& g : groups)
        for (auto* w : g.words)
            if (containsWord(hay, w)) { s.risk = g.risk; s.note = g.note; return; }
    s.risk = Common;
    s.note.clear();
}

std::vector<Finding> analyze(const SystemInfo& s) {
    std::vector<Finding> f;
    auto add = [&](Severity v, std::wstring t, std::wstring d) { f.push_back({v, std::move(t), std::move(d)}); };
    using enum Severity;
    // Só há leitura de BAR1 em NVIDIA; RTX 30 ou mais nova oferece Resizable BAR.
    if (auto g = std::find_if(s.gpus.begin(), s.gpus.end(), [](auto& x) { return x.vendor == 0x10DE; }); s.bar1 && g != s.gpus.end()) {
        const std::wstring& n = g->name;
        bool capable = n.find(L"RTX 30") != std::wstring::npos || n.find(L"RTX 40") != std::wstring::npos || n.find(L"RTX 50") != std::wstring::npos;
        if (s.bar1 <= 256ull << 20 && capable)
            add(Warn, L"Resizable BAR está desligado", L"A CPU acessa só 256 MB da VRAM por vez. Na BIOS, desative CSM e ative \"Above 4G Decoding\" e \"Re-Size BAR\". O Windows precisa estar instalado em modo UEFI/GPT; confira antes de desativar o CSM.");
        else if (s.bar1 > 256ull << 20) add(Good, L"Resizable BAR ativo", L"A CPU acessa toda a VRAM de uma vez.");
    }
    if (s.pcieMaxWidth && s.pcieWidth && s.pcieWidth < s.pcieMaxWidth)
        add(Warn, fmt(L"GPU em PCIe x%u (suporta x%u)", s.pcieWidth, s.pcieMaxWidth), L"Confira se a placa está no primeiro slot e bem encaixada. Algumas placas-mãe dividem pistas com o SSD.");
    if (s.ram.size() == 1) add(Warn, L"Memória em canal único", L"Um segundo módulo igual dobra a banda e costuma melhorar bastante o 1% low.");
    if (!s.ram.empty()) {
        auto& m = s.ram[0];
        bool jedec = (s.ramType == L"DDR4" && m.configured <= 2666) || (s.ramType == L"DDR5" && m.configured <= 4800);
        if (m.configured < m.speed || jedec)
            add(Warn, fmt(L"Memória a %u MT/s", m.configured), L"Pode estar abaixo do anunciado pelo fabricante. Verifique o perfil XMP/EXPO/DOCP na BIOS.");
        else add(Good, fmt(L"Memória a %u MT/s", m.configured), L"Os módulos operam na velocidade informada por eles.");
    }
    for (auto& m : s.ram)
        if (m.part != s.ram[0].part) {
            add(Info, L"Módulos de memória diferentes", s.ram[0].part + L" e " + m.part + L". Kits misturados podem limitar a frequência e causar instabilidade; vale rodar o teste de RAM em Overclock.");
            break;
        }
    if (s.ramTotal < 15ull << 30) add(Warn, L"Menos de 16 GB de memória", L"Jogos atuais podem usar o disco como memória e engasgar.");
    for (auto& m : s.monitors)
        if (m.maxHz > m.hz + 1) add(Warn, fmt(L"Monitor a %lu Hz de %lu Hz", m.hz, m.maxHz), L"O nível Médio ajusta a taxa máxima automaticamente (" + m.device + L").");
    if (s.hvciRunning) add(Info, L"Integridade de memória ativa", L"Protege o kernel, com custo variável em jogos. Desligar é opcional, em Ajustes, e reduz a segurança.");
    if (s.hagsSupported && !s.hagsEnabled) add(Info, L"HAGS desligado", L"O nível Médio ativa. É necessário para DLSS Frame Generation.");
    if (!s.gpus.empty() && s.gpus[0].driverAgeDays > 180)
        add(Warn, fmt(L"Driver de vídeo com %d dias", s.gpus[0].driverAgeDays), L"Baixe o mais recente no site do fabricante da placa.");
    else if (!s.gpus.empty() && s.gpus[0].driverAgeDays >= 0) add(Good, L"Driver de vídeo recente", s.gpus[0].driver);
    if (!s.systemOnSsd) add(Warn, L"Windows instalado em HD", L"Um SSD reduz carregamentos e engasgos por leitura de dados.");
    if (s.systemSize && s.systemFree < s.systemSize / 10) add(Warn, L"Pouco espaço no disco do sistema", L"Livre: " + sizeText(s.systemFree) + L". Mantenha ao menos 10% livres.");
    if (auto on = std::count_if(s.startup.begin(), s.startup.end(), [](auto& i) { return i.enabled; }); on > 6)
        add(Info, fmt(L"%d programas iniciam com o Windows", (int)on), L"Desligue os desnecessários na aba Inicialização, aqui em Análise. A mudança pode ser revertida.");
    auto list = [](auto& v, size_t n, auto text) { std::wstring l; for (size_t i = 0; i < v.size() && i < n; i++) l += (i ? L", " : L"") + text(v[i]); return v.size() > n ? l + fmt(L" e mais %zu", v.size() - n) : l; };
    if (!s.heavy.empty()) add(Info, L"Programas pesados abertos agora", list(s.heavy, 5, [](auto& p) { return p.first + L" (" + sizeText(p.second) + L")"; }) + L". Feche os que não usa antes de jogar: eles disputam CPU, memória e disco.");
std::vector<std::wstring> own;
    for (auto& v : s.services) if (v.automatic && v.risk != ServiceRisk::Locked) own.push_back(v.display);
    if (own.size() > 5) add(Info, fmt(L"%zu serviços de outros programas iniciam com o Windows", own.size()), list(own, 6, [](auto& n) { return n; }) + L". Desligue os que não usa na aba Serviços, aqui em Análise. A mudança pode ser revertida.");
    if (s.overlays.size() > 1) {
        std::wstring l;
        for (auto& o : s.overlays) l += (l.empty() ? L"" : L", ") + o;
        add(Info, L"Vários overlays ou monitores ativos", l + L". Cada um consome recursos; feche os que não usa ao jogar.");
    }
    if (s.netName.find(L"(Wi-Fi)") != std::wstring::npos) add(Info, L"Conexão por Wi-Fi", L"Para jogos online, cabo de rede oferece latência mais estável.");
    if (s.laptop) add(Info, L"Notebook", L"Jogue na tomada: na bateria a CPU e a GPU são limitadas pelo fabricante.");
    std::stable_sort(f.begin(), f.end(), [](auto& a, auto& b) { return a.sev > b.sev; });
    return f;
}

}  // namespace vf
