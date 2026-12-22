#pragma once
#include "parts.h"
#include "system.h"
#include "util.h"

namespace vf {

// FPS que a placa de vídeo alcança na cena combinada, em cada resolução.
struct GpuCap { int w = 0, h = 0; float fps = 0; };

// Componentes que podem ser testados, na ordem dos vetores de rodadas.
enum BenchPart { PartGpu, PartCpu, PartGame, PartRam, PartDisk, PartCount };
const wchar_t* partName(int part);
enum class Pace { Quick, Precise, Endurance, Custom };

struct BenchOptions {
    int preset = 1;  // 0 leve, 1 padrão, 2 pesada
    int level = 0;   // nível de ajuste ativo durante o teste
    bool parts[PartCount]{true, true, true, true, true};
    Pace pace = Pace::Quick;
    int custom[PartCount]{5, 5, 5, 5, 3};  // rodadas escolhidas em Personalizado
    int minutes = 5;                       // Resistência: tempo por componente
    std::wstring skipDisks;
    double secs = 3.2;                     // duração medida de cada cena
    bool hud = true;
    bool tour = false;                     // só o passeio pela cidade: nada é medido nem salvo
};
constexpr int kMinRounds = 3, kMaxRounds = 30;
// Rodadas que a duração escolhida dá a um componente, marcado ou não. Zero em Resistência.
int plannedRounds(const BenchOptions& o, int part);
// O componente será mesmo testado? A Resistência não inclui discos.
bool willTest(const BenchOptions& o, int part, size_t disks);
// Tempo total previsto, em segundos.
double benchSeconds(const BenchOptions& o, const std::vector<TestDisk>& disks);
// Quanto o teste ainda espera para o Windows se acalmar depois de ligar o PC ou de mudar os ajustes.
double settleSeconds();

// Desempenho de um componente sob carga contínua.
struct Endure {
    int part = 0;
    float first = 0, last = 0;       // FPS, tarefas/s ou GB/s: no começo e no fim
    int temp0 = -1, tempMax = -1, clock0 = -1, clock1 = -1;  // clock só da placa de vídeo
    float secs = 0;
    bool hot = false;                // encerrado pelo limite de temperatura
    std::vector<float> laps;
    bool circuit = false;            // cenas longas; as medidas antes da 1.8 usavam outra e não se comparam
};
constexpr int kCircuitPieces = 8;
// O cenário muda ao longo do circuito, e com ele o FPS. Desconta o peso próprio de cada trecho, tirado da mediana
// de todas as voltas, para que a diferença que sobra venha só do hardware.
void levelPieces(std::vector<std::pair<double, float>>& laps);
// Compara as primeiras voltas com as últimas. "laps" traz o instante e a medida de cada volta.
void summarize(Endure& e, const std::vector<std::pair<double, float>>& laps);
const wchar_t* partUnit(int part);

struct BenchResult {
    int version = 2;  // resultados da cena antiga (1) não são comparáveis
    std::wstring when, gpu;
    int level = 0;
    int preset = 1;
    float avg = 0, low1 = 0, low01 = 0, worstMs = 0;  // todas as cenas medidas, juntas
    float phase[3]{};  // FPS médio: GPU, CPU, combinado
    float phaseLow1[3]{}, phaseLow01[3]{}, phaseNoise[3]{}, phaseNoiseLow[3]{};
    float noise = 0, noiseLow = 0;  // maior incerteza, em %, estimada pelas rodadas do próprio teste
    float cpuFps = 0;             // FPS que a CPU sustenta na cena combinada, sem esperar a placa
    GpuCap caps[3];
    int nativeCap = 0;            // índice em caps da resolução do monitor; -1 se não foi medida
    int gpuLoad[3]{-1, -1, -1}, cpuLoad[3]{-1, -1, -1};  // uso médio, em %, por cena
    PartScores parts;
    int gpuTemp = -1, cpuTemp = -1;
    std::vector<float> series;  // FPS ao longo do teste, para o gráfico: 60 pontos por cena medida
    int rounds[PartCount]{};    // zero: componente não testado
    int minutes = 0;            // Resistência; zero nos outros testes
    std::vector<Endure> endure;
    bool flow = false;          // "jogo completo" em cena contínua; até a 2.0 eram cenas curtas, que não se comparam
    int busy = 0;               // uso da CPU por outros programas, em %, ao começar; não é gravado
};
// Incerteza, em %, da média de uma cena contínua. Cada lista traz os trechos de uma volta. O cenário muda aos poucos,
// então só a diferença entre trechos vizinhos fala da medida.
float flowNoise(const std::vector<std::vector<float>>& laps);
// Pontos do gráfico de uma cena; vazio se ela não foi medida.
std::vector<float> phaseSeries(const BenchResult& r, int scene);
// Último resultado de um componente comparável com a duração e a carga escolhidas.
const BenchResult* pickResult(const std::vector<BenchResult>& h, int part, bool optimized, const BenchOptions& o, wchar_t disk = 0);

struct BenchState {
    bool running = false;
    std::wstring message;
    int completed = 0;  // aumenta a cada teste concluído
};

const wchar_t* presetName(int p);
void startBench(const BenchOptions& options);
void cancelBench();
BenchState benchState();
std::vector<BenchResult> benchHistory();
// Apaga testes do histórico pela data e hora. Devolve false, sem apagar nada, se houver teste em andamento ou falha ao gravar.
bool deleteBench(const std::set<std::wstring>& when);
// O teste está servindo de "antes" ou "depois" em alguma comparação?
bool inComparison(const std::vector<BenchResult>& h, const BenchResult& r);
// O que limita o desempenho, a partir das medidas. O primeiro item é o gargalo de FPS.
std::vector<Finding> diagnose(const BenchResult& r, const SystemInfo& s);
// Se o desempenho caiu com o calor, em um teste de Resistência.
std::vector<Finding> enduranceFindings(const BenchResult& r);
std::wstring benchLine(const BenchResult& r);
bool parseBenchLine(const std::wstring& line, BenchResult& r);
void joinBench();

}  // namespace vf
