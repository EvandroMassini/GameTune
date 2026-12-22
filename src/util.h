#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace vf {

using Bytes = std::vector<uint8_t>;

std::string toUtf8(const std::wstring& s);
std::wstring fromUtf8(const std::string& s);
std::wstring fmt(const wchar_t* f, ...);
std::wstring hexEncode(const Bytes& b);
bool hexDecode(const std::wstring& s, Bytes& out);
std::vector<std::wstring> split(const std::wstring& s, wchar_t sep);
bool containsI(const std::wstring& hay, const std::wstring& needle);

// Pasta de dados (ProgramData). Em produção só administradores podem gravar nela.
extern std::wstring g_dataDir;
// Distingue recursos globais do Windows, para a versão de teste conviver com a instalada.
#ifdef VF_DEV
#define VF_SUFFIX L"-dev"
#else
#define VF_SUFFIX L""
#endif
bool initDataDir();
// Traz os arquivos da pasta usada quando o app se chamava VoltFrame, sem substituir os atuais.
// Falha só se um backup ficar para trás: sem ele não há como reverter.
bool adoptOldData(const std::wstring& from, const std::wstring& to);
std::wstring exeDir();
bool readFile(const std::wstring& path, std::string& out);
// Grava em arquivo temporário, descarrega no disco e troca de forma atômica.
bool writeFileAtomic(const std::wstring& path, const std::string& data);
// Só confia em arquivos criados por administrador/SYSTEM: eles dirigem alterações privilegiadas.
bool isTrustedFile(const std::wstring& path);

bool isElevated();

struct RegValue {
    bool exists = false;
    DWORD type = 0;
    Bytes data;
    bool operator==(const RegValue& o) const {
        return exists == o.exists && (!exists || (type == o.type && data == o.data));
    }
};
RegValue regDword(DWORD v);
RegValue regString(const std::wstring& s);
std::wstring regToString(const RegValue& v);

// Caminhos no formato "HKLM\\..." ou "HKCU\\...". HKCU aponta para o usuário da sessão
// mesmo quando o programa foi elevado com a conta de outro administrador.
bool regRead(const std::wstring& path, const std::wstring& name, RegValue& out);
LSTATUS regWrite(const std::wstring& path, const std::wstring& name, const RegValue& v);
LSTATUS regDeleteValue(const std::wstring& path, const std::wstring& name);
bool regKeyExists(const std::wstring& path);
// Apaga a chave apenas se estiver vazia.
void regDeleteKeyIfEmpty(const std::wstring& path);
std::vector<std::wstring> regSubkeys(const std::wstring& path);
std::vector<std::wstring> regValueNames(const std::wstring& path);
bool regGetDword(const std::wstring& path, const std::wstring& name, DWORD& out);
std::wstring regGetString(const std::wstring& path, const std::wstring& name);

double nowSeconds();
std::wstring timestamp();

}  // namespace vf
