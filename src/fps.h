#pragma once
#include "util.h"

// Medição de FPS por eventos do Windows (ETW), como o PresentMon: nada é injetado no jogo,
// portanto não interfere com anti-cheat.
namespace vf {

struct FpsStats {
    bool valid = false;
    float fps = 0, frameMs = 0, low1 = 0, low01 = 0;
    int drops = 0;          // quedas bruscas nos últimos 30 s
    bool dropNow = false;   // queda no último 1,5 s
    std::vector<float> history;  // tempos de quadro recentes, em ms
};

bool startFps(std::wstring& err);
void stopFps();
FpsStats fpsFor(DWORD pid);

// Estatísticas a partir de durações de quadro, em ms, da mais antiga à mais recente.
FpsStats statsFrom(const std::vector<float>& ms);
// Média de FPS do 1% (ou outra fração) de quadros mais lentos.
float lowFps(std::vector<float> frameMs, float fraction);
// Queda brusca: quadro muito mais longo que o ritmo mediano imediatamente anterior.
std::vector<size_t> findDrops(const std::vector<float>& frameMs);

}  // namespace vf
