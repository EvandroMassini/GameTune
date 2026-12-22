#pragma once
#include "util.h"

namespace vf {

struct Sensors {
    int gpuTemp = -1, gpuHotspot = -1, vramTemp = -1, cpuTemp = -1;  // -1 = indisponível
    int gpuLoad = -1, cpuLoad = -1, gpuClock = -1, gpuPower = -1;
    int gpuFan = -1;                 // %
    int gpuLimit = -1;               // o que segura o clock: 0 nada, 1 energia, 2 temperatura
    int cpuClock = -1, cpuCore = -1; // MHz, média dos núcleos; uso do núcleo mais ocupado, em %
    uint64_t vramUsed = 0, vramTotal = 0, ramUsed = 0, ramTotal = 0;
    std::wstring cpuTempSource;
};

// Leitura periódica em uma única thread; sensorsNow() devolve a última amostra.
void startSensors();
// Uso da placa principal pelos contadores do Windows, para quando o fabricante não oferece leitura.
int windowsGpuLoad(double seconds);
void stopSensors();
Sensors sensorsNow();

}  // namespace vf
