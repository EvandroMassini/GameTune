#include "util.h"
#include <aclapi.h>
#include <sddl.h>
#include <shlobj.h>
#include <wtsapi32.h>
#include <algorithm>
#include <cstdarg>
#include <cwctype>

namespace vf {

std::wstring g_dataDir;

std::string toUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string o(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), o.data(), n, nullptr, nullptr);
    return o;
}

std::wstring fromUtf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring o(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), o.data(), n);
    return o;
}

std::wstring fmt(const wchar_t* f, ...) {
    wchar_t buf[1024];
    va_list ap;
    va_start(ap, f);
    _vsnwprintf_s(buf, _TRUNCATE, f, ap);
    va_end(ap);
    return buf;
}

std::wstring hexEncode(const Bytes& b) {
    static const wchar_t* d = L"0123456789ABCDEF";
    std::wstring s;
    for (uint8_t c : b) { s += d[c >> 4]; s += d[c & 15]; }
    return s;
}

bool hexDecode(const std::wstring& s, Bytes& out) {
    out.clear();
    if (s.size() % 2) return false;
    auto v = [](wchar_t c) {
        if (c >= L'0' && c <= L'9') return c - L'0';
        if (c >= L'A' && c <= L'F') return c - L'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < s.size(); i += 2) {
        int a = v(s[i]), b = v(s[i + 1]);
        if (a < 0 || b < 0) return false;
        out.push_back((uint8_t)(a * 16 + b));
    }
    return true;
}

std::vector<std::wstring> split(const std::wstring& s, wchar_t sep) {
    std::vector<std::wstring> r;
    size_t p = 0;
    for (;;) {
        size_t q = s.find(sep, p);
        r.push_back(s.substr(p, q == std::wstring::npos ? q : q - p));
        if (q == std::wstring::npos) return r;
        p = q + 1;
    }
}

bool containsI(const std::wstring& hay, const std::wstring& needle) {
    return std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
                       [](wchar_t a, wchar_t b) { return towlower(a) == towlower(b); }) != hay.end();
}

std::wstring exeDir() {
    wchar_t p[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, p, _countof(p));
    std::wstring s = p;
    return s.substr(0, s.find_last_of(L'\\'));
}

bool isElevated() {
    HANDLE t;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return false;
    TOKEN_ELEVATION e{};
    DWORD n;
    bool ok = GetTokenInformation(t, TokenElevation, &e, sizeof e, &n) && e.TokenIsElevated;
    CloseHandle(t);
    return ok;
}

bool adoptOldData(const std::wstring& from, const std::wstring& to) {
    DWORD a = GetFileAttributesW(from.c_str());
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY) || (a & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((from + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    do {
        std::wstring src = from + L"\\" + fd.cFileName, dst = to + L"\\" + fd.cFileName;
        if ((fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) || !isTrustedFile(src)) continue;
        // Com backup nas duas pastas, o antigo espera: entra quando o atual for revertido e arquivado.
        if (!MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_WRITE_THROUGH) && !_wcsicmp(fd.cFileName, L"backup.dat") &&
            GetFileAttributesW(dst.c_str()) == INVALID_FILE_ATTRIBUTES)
            ok = false;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    RemoveDirectoryW(from.c_str());  // só sai se ficou vazia
    return ok;
}

bool initDataDir() {
#ifdef VF_DEV
    g_dataDir = exeDir() + L"\\dev-data";
    CreateDirectoryW(g_dataDir.c_str(), nullptr);
    return true;
#else
    PWSTR p = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &p))) return false;
    g_dataDir = std::wstring(p) + L"\\GameTune";
    const std::wstring old = std::wstring(p) + L"\\VoltFrame";
    CoTaskMemFree(p);
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"O:BAD:PAI(A;OICI;FA;;;BA)(A;OICI;FA;;;SY)(A;OICI;0x1200a9;;;BU)", SDDL_REVISION_1, &sd, nullptr))
        return false;
    SECURITY_ATTRIBUTES sa{sizeof sa, sd, FALSE};
    bool ok = CreateDirectoryW(g_dataDir.c_str(), &sa) != 0;
    if (!ok && GetLastError() == ERROR_ALREADY_EXISTS) {
        DWORD a = GetFileAttributesW(g_dataDir.c_str());
        ok = (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT) &&
             SetFileSecurityW(g_dataDir.c_str(),
                              OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, sd);
    }
    LocalFree(sd);
    return ok && adoptOldData(old, g_dataDir);
#endif
}

bool isTrustedFile(const std::wstring& path) {
#ifdef VF_DEV
    (void)path;
    return true;
#else
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr, nullptr, nullptr, &sd))
        return false;
    bool ok = IsWellKnownSid(owner, WinBuiltinAdministratorsSid) || IsWellKnownSid(owner, WinLocalSystemSid);
    HANDLE t;
    if (!ok && OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) {
        BYTE buf[256];
        DWORD n;
        // Com o UAC desligado o dono padrão é o próprio usuário administrador.
        if (GetTokenInformation(t, TokenOwner, buf, sizeof buf, &n)) ok = EqualSid(((TOKEN_OWNER*)buf)->Owner, owner);
        CloseHandle(t);
    }
    LocalFree(sd);
    return ok;
#endif
}

bool readFile(const std::wstring& path, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    GetFileSizeEx(h, &sz);
    bool ok = sz.QuadPart < 64ll * 1024 * 1024;
    if (ok) {
        out.resize((size_t)sz.QuadPart);
        DWORD n = 0;
        ok = ReadFile(h, out.data(), (DWORD)out.size(), &n, nullptr) && n == out.size();
    }
    CloseHandle(h);
    return ok;
}

bool writeFileAtomic(const std::wstring& path, const std::string& data) {
    std::wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    bool ok = WriteFile(h, data.data(), (DWORD)data.size(), &n, nullptr) && n == data.size() && FlushFileBuffers(h);
    CloseHandle(h);
    return ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

RegValue regDword(DWORD v) {
    RegValue r{true, REG_DWORD, Bytes(4)};
    memcpy(r.data.data(), &v, 4);
    return r;
}

RegValue regString(const std::wstring& s) {
    RegValue r{true, REG_SZ, Bytes((s.size() + 1) * 2)};
    memcpy(r.data.data(), s.c_str(), r.data.size());
    return r;
}

std::wstring regToString(const RegValue& v) {
    if (!v.exists || (v.type != REG_SZ && v.type != REG_EXPAND_SZ)) return {};
    std::wstring s((const wchar_t*)v.data.data(), v.data.size() / 2);
    size_t z = s.find(L'\0');
    if (z != std::wstring::npos) s.resize(z);
    return s;
}

// Usuário da sessão interativa, se for diferente do usuário do processo.
static HKEY userRoot() {
    static HKEY root = [] {
        LPWSTR name = nullptr, dom = nullptr;
        DWORD n = 0;
        HKEY result = HKEY_CURRENT_USER;
        if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSUserName, &name, &n) &&
            WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSDomainName, &dom, &n) && *name) {
            BYTE sid[SECURITY_MAX_SID_SIZE], tu[256];
            DWORD cs = sizeof sid, cd = 256, cb;
            wchar_t rd[256];
            SID_NAME_USE use;
            HANDLE t;
            std::wstring acct = std::wstring(dom) + L"\\" + name;
            if (LookupAccountNameW(nullptr, acct.c_str(), sid, &cs, rd, &cd, &use) &&
                OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) {
                if (GetTokenInformation(t, TokenUser, tu, sizeof tu, &cb) && !EqualSid(((TOKEN_USER*)tu)->User.Sid, sid)) {
                    LPWSTR ss = nullptr;
                    HKEY k;
                    if (ConvertSidToStringSidW(sid, &ss)) {
                        if (!RegOpenKeyExW(HKEY_USERS, ss, 0, KEY_ALL_ACCESS, &k)) result = k;
                        LocalFree(ss);
                    }
                }
                CloseHandle(t);
            }
        }
        if (name) WTSFreeMemory(name);
        if (dom) WTSFreeMemory(dom);
        return result;
    }();
    return root;
}

static bool parsePath(const std::wstring& path, HKEY& root, std::wstring& sub) {
    if (path.rfind(L"HKLM\\", 0) == 0) root = HKEY_LOCAL_MACHINE;
    else if (path.rfind(L"HKCU\\", 0) == 0) root = userRoot();
    else return false;
    sub = path.substr(5);
    return true;
}

static HKEY openKey(const std::wstring& path, REGSAM sam) {
    HKEY root, k;
    std::wstring sub;
    if (!parsePath(path, root, sub)) return nullptr;
    return RegOpenKeyExW(root, sub.c_str(), 0, sam | KEY_WOW64_64KEY, &k) ? nullptr : k;
}

bool regRead(const std::wstring& path, const std::wstring& name, RegValue& out) {
    out = {};
    HKEY root, k;
    std::wstring sub;
    if (!parsePath(path, root, sub)) return false;
    LSTATUS s = RegOpenKeyExW(root, sub.c_str(), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &k);
    if (s == ERROR_FILE_NOT_FOUND || s == ERROR_PATH_NOT_FOUND) return true;
    if (s) return false;
    DWORD type = 0, n = 0;
    s = RegQueryValueExW(k, name.c_str(), nullptr, &type, nullptr, &n);
    if (!s) {
        out.data.resize(n);
        s = RegQueryValueExW(k, name.c_str(), nullptr, &type, out.data.data(), &n);
        if (!s) { out.data.resize(n); out.type = type; out.exists = true; }
    }
    RegCloseKey(k);
    return !s || s == ERROR_FILE_NOT_FOUND;
}

LSTATUS regWrite(const std::wstring& path, const std::wstring& name, const RegValue& v) {
    HKEY root, k;
    std::wstring sub;
    if (!parsePath(path, root, sub)) return ERROR_INVALID_PARAMETER;
    LSTATUS s = RegCreateKeyExW(root, sub.c_str(), 0, nullptr, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &k, nullptr);
    if (s) return s;
    s = RegSetValueExW(k, name.c_str(), 0, v.type, v.data.data(), (DWORD)v.data.size());
    RegCloseKey(k);
    return s;
}

LSTATUS regDeleteValue(const std::wstring& path, const std::wstring& name) {
    HKEY root, k;
    std::wstring sub;
    if (!parsePath(path, root, sub)) return ERROR_INVALID_PARAMETER;
    LSTATUS s = RegOpenKeyExW(root, sub.c_str(), 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &k);
    if (!s) { s = RegDeleteValueW(k, name.c_str()); RegCloseKey(k); }
    return s == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : s;
}

bool regKeyExists(const std::wstring& path) {
    HKEY k = openKey(path, KEY_QUERY_VALUE);
    if (k) RegCloseKey(k);
    return k != nullptr;
}

void regDeleteKeyIfEmpty(const std::wstring& path) {
    HKEY k = openKey(path, KEY_QUERY_VALUE);
    if (!k) return;
    DWORD subs = 1, vals = 1;
    RegQueryInfoKeyW(k, nullptr, nullptr, nullptr, &subs, nullptr, nullptr, &vals, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(k);
    HKEY root;
    std::wstring sub;
    if (!subs && !vals && parsePath(path, root, sub)) RegDeleteKeyExW(root, sub.c_str(), KEY_WOW64_64KEY, 0);
}

std::vector<std::wstring> regSubkeys(const std::wstring& path) {
    std::vector<std::wstring> r;
    HKEY k = openKey(path, KEY_ENUMERATE_SUB_KEYS);
    if (!k) return r;
    wchar_t n[256];
    for (DWORD i = 0;; i++) {
        DWORD c = 256;
        if (RegEnumKeyExW(k, i, n, &c, nullptr, nullptr, nullptr, nullptr)) break;
        r.push_back(n);
    }
    RegCloseKey(k);
    return r;
}

std::vector<std::wstring> regValueNames(const std::wstring& path) {
    std::vector<std::wstring> r;
    HKEY k = openKey(path, KEY_QUERY_VALUE);
    if (!k) return r;
    std::vector<wchar_t> n(16384);
    for (DWORD i = 0;; i++) {
        DWORD c = (DWORD)n.size();
        if (RegEnumValueW(k, i, n.data(), &c, nullptr, nullptr, nullptr, nullptr)) break;
        r.push_back(n.data());
    }
    RegCloseKey(k);
    return r;
}

bool regGetDword(const std::wstring& path, const std::wstring& name, DWORD& out) {
    RegValue v;
    if (!regRead(path, name, v) || !v.exists || v.type != REG_DWORD || v.data.size() != 4) return false;
    memcpy(&out, v.data.data(), 4);
    return true;
}

std::wstring regGetString(const std::wstring& path, const std::wstring& name) {
    RegValue v;
    regRead(path, name, v);
    return regToString(v);
}

double nowSeconds() {
    static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / f.QuadPart;
}

std::wstring timestamp() {
    SYSTEMTIME t;
    GetLocalTime(&t);
    return fmt(L"%04d-%02d-%02d %02d:%02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
}

}  // namespace vf
