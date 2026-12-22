#pragma once
#include "fps.h"
#include "sensors.h"
#include "util.h"

namespace vf {

struct OverlayConfig {
    bool enabled = false;
    int corner = 0;  // 0 sup. esq., 1 sup. dir., 2 inf. esq., 3 inf. dir.
    int scale = 100;
    int opacity = 80;
    bool fps = true, low1 = true, gpuTemp = true, vramTemp = true, cpuTemp = true, gpuLoad = true, cpuLoad = true, graph = true, drops = true;
    bool low01 = false, gpuHotspot = false, gpuClock = false, gpuPower = false, gpuFan = false, gpuLimit = false, vramUsed = false, cpuClock = false, cpuCore = false, ramUsed = false;
};

// Tudo que o overlay pode mostrar, na ordem da tela de escolha.
struct OverlayItem {
    int group;  // índice em kOverlayGroups
    const wchar_t* name;
    bool OverlayConfig::*on;
    bool (*available)(const Sensors&);  // há leitura neste PC?
};
inline const wchar_t* const kOverlayGroups[] = {L"Quadros", L"Placa de vídeo", L"Memória de vídeo", L"Processador", L"Memória RAM"};
const std::vector<OverlayItem>& overlayItems();
// Escolhas como bits, para o arquivo de configuração. A ordem é própria e não pode mudar.
unsigned overlayFlags(const OverlayConfig& c);
void overlaySetFlags(OverlayConfig& c, unsigned flags);
// Linhas de texto do painel, abaixo do FPS.
struct OverlayRow { std::wstring name, value; int tone; };  // tone: 0 normal, 1 atenção, 2 alerta, 3 sem leitura
std::vector<OverlayRow> overlayRows(const OverlayConfig& c, const FpsStats& f, const Sensors& s);

void overlayStart();
void overlayStop();
void overlayConfigure(const OverlayConfig& c);
std::wstring overlayError();
OverlayConfig overlayConfig();
// Ao suspender, só retorna depois que a janela saiu da tela.
void overlaySuspend(bool on);

// O mesmo painel do overlay como imagem BGRA pré-multiplicada, para o benchmark desenhá-lo na
// própria cena. Cada instância deve ser usada por uma única thread.
class OverlayImage {
public:
    OverlayImage();
    ~OverlayImage();
    bool render(const OverlayConfig& c, const FpsStats& f, const Sensors& s, float dpiScale, std::vector<uint32_t>& px, int& w, int& h);
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace vf
