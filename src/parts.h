#pragma once
#include "util.h"
#include <atomic>

// Medidas isoladas de CPU, memória e disco, feitas dentro do benchmark.
namespace vf {

struct DiskScore {
    wchar_t letter = 0;
    bool ssd = false;
    // Tudo zero: não foi possível medir.
    float seq = 0, rnd = 0, stream = 0;  // MB/s: leitura contínua, blocos de 4 KB, blocos de 64 KB em paralelo
};
struct PartScores {
    float cpu1 = 0, cpuN = 0;      // tarefas por segundo: um fio e todos
    float ramGBs = 0, ramNs = 0;
    float noise = 0;               // maior diferença, em %, entre repetições de CPU e RAM
    std::vector<DiskScore> disks;
};
// Repetições de cada medida; zero pula o componente.
struct PartsPlan {
    int cpu = 3, ram = 3, disk = 1;
    std::wstring skipDisks;  // letras dos discos que ficam de fora
};
struct TestDisk { wchar_t letter; bool ssd; std::wstring model; };
// Discos que o teste pode medir: um volume por disco físico, com espaço para o arquivo temporário.
std::vector<TestDisk> testDisks();

// Devolve false se for cancelada. "step" recebe o nome da etapa e o avanço de 0 a 1.
bool measureParts(PartScores& out, const PartsPlan& plan, const std::atomic<bool>& cancel, const std::function<void(const std::wstring&, float)>& step);
// Carga contínua de CPU (tarefas/s, todos os núcleos) ou RAM (GB/s). "lap" recebe o tempo e a medida
// de cada volta e devolve false para encerrar.
void endurePart(bool ram, const std::atomic<bool>& cancel, const std::function<bool(double, float)>& lap);

// Mediana e incerteza, em %, de medidas repetidas: cai conforme aumentam as repetições.
float medianOf(std::vector<float> v, float& noise);

}  // namespace vf
