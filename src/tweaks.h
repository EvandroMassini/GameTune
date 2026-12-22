#pragma once
#include "system.h"
#include "util.h"
#include <map>

namespace vf {

enum Level { Original = 0, Minimo = 1, Medio = 2, Maximo = 3, Opcional = 4 };
const wchar_t* levelName(int level);

// Estado anterior de um único item, suficiente para desfazê-lo sem consultar mais nada.
struct Entry {
    std::wstring kind;   // reg, svc, task, power, nvdrs, mouse, display, gpuoc
    std::wstring tweak;  // id do ajuste que originou a mudança
    std::wstring a, b, c, d, e;
};

struct Op {
    virtual ~Op() = default;
    virtual bool active() = 0;
    virtual bool capture(Entry& e) = 0;
    virtual bool apply(std::wstring& err) = 0;
};

struct Tweak {
    std::wstring id, name, desc;
    int level = Minimo;
    int impact = 1;  // 1 baixo, 2 médio, 3 alto
    bool reboot = false;
    std::wstring blocked;  // motivo de não se aplicar a este PC; vazio = aplicável
    std::vector<std::shared_ptr<Op>> ops;
    std::wstring warn;  // só nos opcionais: o que o usuário perde ao ativar
    bool active() const;
};

struct Report {
    int applied = 0, already = 0, reverted = 0;
    int paused = 0, pending = 0;  // serviços parados agora; dos quais ainda em execução até reiniciar
    bool reboot = false, displayChanged = false;
    std::vector<std::wstring> errors;
    bool ok() const { return errors.empty(); }
};

// Lista de ajustes montada para o hardware presente.
std::vector<Tweak> buildCatalog();
// Técnicas avaliadas e deixadas de fora, com o motivo.
const std::vector<std::pair<const wchar_t*, const wchar_t*>>& rejectedTechniques();

struct Backup {
    int level = Original;
    std::wstring created;
    std::vector<Entry> entries;
};
enum class LoadResult { None, Ok, Invalid };
LoadResult loadBackup(Backup& b);
bool saveBackup(const Backup& b);

using Progress = std::function<void(const std::wstring&, float)>;
// Volta ao estado original e aplica o nível pedido. O backup de cada item vai para o disco
// antes de o item ser alterado.
Report applyLevel(std::vector<Tweak>& catalog, int level, const std::set<std::wstring>& excluded,
                  const std::set<std::wstring>& optIn, const Progress& progress);
Report revertAll(const Progress& progress);
// Tempo desde a última vez que este programa aplicou ou reverteu ajustes; enorme se ainda não mexeu em nada.
double secondsSinceChange();
// Liga ou desliga um programa na inicialização do Windows, como o Gerenciador de Tarefas, com backup.
bool setStartup(const Startup& s, bool enable, std::wstring& err);
// Um serviço pode ficar parado só enquanto o PC está otimizado (Pause) ou até o usuário religar (Off).
enum class Hold { Pause, Off };
// Para o serviço e impede que inicie com o Windows, com backup. Se já estiver parado pelo app, só troca o motivo.
// "pending" indica que ele segue em execução até o PC reiniciar.
bool holdService(const Service& s, Hold why, bool& pending, std::wstring& err);
// Devolve a configuração original. Sem nada guardado, não faz nada.
bool releaseService(const std::wstring& name, std::wstring& err);
// Deixa pausados exatamente os serviços pedidos; quem já estava pausado não é reiniciado.
Report pauseServices(const std::vector<Service>& all, const std::set<std::wstring>& names, const Progress& progress);
// Serviços parados pelo app e o motivo, a partir do backup.
std::map<std::wstring, Hold> heldServices(const Backup& b);
#ifdef VF_DEV
// Para testes: troca o gerenciador de serviços do Windows por um conjunto de serviços em execução.
void fakeServices(std::set<std::wstring>* running);
#endif
Report revertTweak(const std::wstring& id);
// Guarda um estado anterior criado fora do catálogo (ex.: clocks da GPU).
bool rememberOriginal(const Entry& e);

bool createRestorePoint(std::wstring& err);

}  // namespace vf
