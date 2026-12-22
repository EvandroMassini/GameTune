#pragma once
#include "util.h"
#include <d3d11.h>

// Cena 3D do benchmark: uma cidade gerada por código, com o mesmo tipo de trabalho de um jogo
// (sombras, materiais, reflexos, neblina, multidão com colisão e animação, tráfego).
namespace vf {

// Circuit e Tour atravessam a cidade; as outras ficam em um trecho curto.
enum class Shot { Street, Crowd, Flight, Circuit, Tour };
constexpr double kCircuitSecs = 30, kTourSecs = 64;

struct SceneLoad {
    int agents = 300, cars = 60, substeps = 1;
    bool perObject = false;  // uma chamada de desenho por objeto, em vez de lotes
    int ao = 12, ssr = 40, vol = 24;
    float from = 62;  // Circuit: ponto de partida na avenida, em metros
    float skip = 0;   // começa neste instante da cena, em segundos
};

class Scene {
public:
    Scene();
    ~Scene();
    bool init(ID3D11Device* dev, ID3D11DeviceContext* ctx, int shadowSize, std::wstring& err);
    // Resolução de saída, fator de superamostragem interna e proporção da tela em que a imagem será exibida.
    bool resize(int w, int h, float scale, float aspect, std::wstring& err);
    // Volta a cena ao mesmo estado inicial, para que toda rodada faça o mesmo trabalho.
    void begin(Shot shot, const SceneLoad& load);
    void simulate(float t, float dt);
    void render();
    ID3D11ShaderResourceView* output() const;
    // Copia a imagem final para a tela, com a barra de progresso, e desenha painéis por cima.
    void blit(ID3D11RenderTargetView* target, int w, int h, float progress, float brightness = 1);
    void panel(ID3D11ShaderResourceView* image, float x, float y, float w, float h);
    int drawCalls() const;
    // Passeio: menor folga, em metros, entre pessoas perto da câmera. Negativa se duas se atravessam.
    float clearance() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace vf
