#pragma once
#include "util.h"

// Acesso à NVIDIA por NVAPI/NVML carregadas dinamicamente: em PCs sem placa NVIDIA tudo
// simplesmente retorna "indisponível".
namespace vf::nv {

struct Status {
    bool ok = false;
    int temp = -1, hotspot = -1, vram = -1;  // °C; -1 = sem sensor
    int load = -1, clockMhz = -1, powerW = -1, fan = -1;
    int limit = -1;  // o que segura o clock: 0 nada, 1 energia, 2 temperatura
    uint64_t vramUsed = 0, vramTotal = 0;
};
struct Link {
    uint64_t bar1 = 0, vram = 0;
    unsigned width = 0, maxWidth = 0, gen = 0, maxGen = 0;
};

bool available();
Status readStatus();
bool readLink(Link& out);

// Perfil global do driver (DRS).
enum class Origin { Absent, Default, User };
struct Setting {
    Origin origin = Origin::Absent;
    uint32_t value = 0;
};
bool drsAvailable();
bool drsGet(uint32_t id, Setting& out);
bool drsSet(uint32_t id, uint32_t value);
bool drsRestore(uint32_t id, const Setting& previous);
// Aplica e desfaz em uma sessão que nunca é salva; usado pelos testes.
bool drsDryRun(uint32_t id, uint32_t value);

// Deslocamento de clock no P0 (API pública da NVML). Não altera tensão nem limite de energia,
// e o driver o descarta ao reiniciar o Windows.
enum class Clock { Core = 0, Memory = 2 };
struct Offset { int current = 0, min = 0, max = 0; };
bool getOffset(Clock c, Offset& out);
bool setOffset(Clock c, int mhz, std::wstring* error = nullptr);

}  // namespace vf::nv
