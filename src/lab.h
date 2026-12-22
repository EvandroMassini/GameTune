#pragma once
#include "nvidia.h"
#include "util.h"

// Testes de estabilidade e busca do ponto ideal de clock. Nenhuma função altera tensão.
namespace vf {

struct Stress {
    uint64_t errors = 0;
    bool lost = false;     // o driver reiniciou
    bool hot = false;      // limite térmico atingido
    bool cancelled = false;
    bool failed = false;   // o teste não pôde ser executado
    float score = 0;       // cálculos/s (GPU) ou GB/s (VRAM)
    std::wstring note;
    bool stable() const { return !errors && !lost && !failed; }
};

struct Point { int offset; bool ok; float score; };
struct TuneLimits { int step, cap, margin; };
struct TuneResult {
    int offset = 0, limit = 0;   // limit: primeiro deslocamento com erro; 0 se não houve
    bool ok = false, cancelled = false, hot = false;
    std::vector<Point> points;
    std::wstring message;
};
struct TunePort {
    std::function<bool(int mhz, std::wstring& err)> set;
    std::function<Stress(double seconds)> stress;
    std::function<void(const std::wstring&, float, const std::vector<Point>&)> progress;
};
// Sobe em passos até o primeiro erro, recua até os erros pararem, aplica margem e confirma.
// Com detectRegression, perda de desempenho também conta como erro: a GDDR6X corrige falhas
// em silêncio e fica mais lenta antes de errar.
TuneResult tune(int start, TuneLimits lim, bool detectRegression, const TunePort& port, double quick = 8, double confirm = 40);

enum class Test { Gpu, Cpu, Ram, GpuCheck };
struct LabState {
    bool running = false;
    Test test = Test::Gpu;
    std::wstring step, verdict;
    float progress = 0;
    int severity = 0;  // 0 neutro, 1 bom, 2 atenção, 3 erro
    std::vector<Point> core, mem;
    std::vector<int> coreErrors;    // erros por núcleo no teste de CPU
    std::vector<float> coreScore;
};
struct LabRecord { std::wstring when, test, config, result; };

void labStart(Test t, double minutes);
void labCancel();
void labJoin();
LabState labState();
std::vector<LabRecord> labHistory();
bool labSavedClocks(int& core, int& mem);
bool labApplyClocks(int core, int mem, std::wstring& err);
// Se o PC travou durante uma busca, devolve a explicação e desfaz o que tiver sobrado.
std::wstring labRecover();

// Expostos para teste.
Stress stressGpuCore(double seconds);
Stress stressVram(double seconds, uint64_t maxBytes);
Stress stressCpu(double seconds, std::vector<int>& errors, std::vector<float>& scores, const std::function<void(float, const std::wstring&)>& progress);
Stress stressRam(double seconds, uint64_t bytes, const std::function<void(float, const std::wstring&)>& progress, double* latencyNs);
void labInjectFault(bool on);  // força uma divergência para validar os detectores

}  // namespace vf
