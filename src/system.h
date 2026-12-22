#pragma once
#include "util.h"
#include <dxgi1_6.h>
#include <wrl/client.h>

namespace vf {

struct Monitor { std::wstring device, name; DWORD w = 0, h = 0, hz = 0, maxHz = 0; };
struct RamModule { std::wstring slot, maker, part; uint64_t bytes = 0; unsigned speed = 0, configured = 0; };
struct Disk { std::wstring model, bus; uint64_t bytes = 0; bool ssd = false, system = false; unsigned number = 0; };
struct Gpu { std::wstring name, driver, driverDate; uint64_t vram = 0; unsigned vendor = 0; LUID luid{}; int driverAgeDays = -1; };
// key/value: onde o Windows guarda se o item está ativo. store: app da Microsoft Store.
struct Startup { std::wstring name, command, key, value; bool enabled = true, store = false; };
// Serviço de outro programa ou um dos poucos do Windows que são dispensáveis.
enum class ServiceRisk { Common, Ask, Locked };  // Ask: confirma antes de desligar. Locked: o app não altera.
struct Service {
    std::wstring name, display, path, note;
    ServiceRisk risk = ServiceRisk::Common;
    bool automatic = false, running = false, windows = false;
};
struct Program { std::wstring name, version, publisher; };

struct SystemInfo {
    std::wstring os, board, bios, cpu, ramType, power;
    unsigned build = 0, cores = 0, threads = 0;
    unsigned l3MB = 0;
    bool hybrid = false, x3d = false, dualCcdX3d = false, laptop = false;
    uint64_t ramTotal = 0, ramFree = 0;
    std::vector<RamModule> ram;
    std::vector<Gpu> gpus;  // a primeira é a usada nos testes
    std::vector<Disk> disks;
    std::vector<Monitor> monitors;
    std::vector<std::wstring> netInterfaces;  // chaves TCP/IP das placas ativas
    std::wstring netName;
    bool hagsSupported = false, hagsEnabled = false, hvciRunning = false, kernelAntiCheat = false, systemOnSsd = false;
    uint64_t systemFree = 0, systemSize = 0;
    uint64_t bar1 = 0;
    unsigned pcieWidth = 0, pcieMaxWidth = 0, pcieMaxGen = 0;
    unsigned processes = 0, servicesRunning = 0;
    std::vector<Startup> startup;
    std::vector<Program> programs;
    std::vector<std::wstring> launchers, overlays;
    std::vector<Service> services;
    std::vector<std::pair<std::wstring, uint64_t>> heavy;  // programas abertos que mais usam memória
};

enum class Severity { Good, Info, Warn, Critical };
struct Finding { Severity sev; std::wstring title, detail; };

const SystemInfo& systemInfo();
// Placa de maior desempenho. A primeira da lista do DXGI é só a do monitor principal, que pode ser a integrada.
Microsoft::WRL::ComPtr<IDXGIAdapter1> bestAdapter(IDXGIFactory1* f);
// Refaz a leitura completa. As referências obtidas antes deixam de refletir o estado atual.
void refreshSystemInfo();
// Preenche risk e note pelo nome, pelo caminho e pela proteção que o Windows dá aos antivírus.
void classifyService(Service& s, bool protectedByWindows);
std::vector<Finding> analyze(const SystemInfo& s);
std::wstring sizeText(uint64_t bytes);

}  // namespace vf
