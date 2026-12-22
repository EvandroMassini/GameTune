#include "scene.h"
#include "people.h"
#include <directxmath.h>
#include <directxcollision.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <thread>
#include "vsFull.h"
#include "vsMesh.h"
#include "vsShadow.h"
#include "vsRain.h"
#include "vsHolo.h"
#include "psTex.h"
#include "psG.h"
#include "psAo.h"
#include "psAoBlur.h"
#include "psLight.h"
#include "psComp.h"
#include "psRain.h"
#include "psHolo.h"
#include "psDown.h"
#include "psUp.h"
#include "psTone.h"
#include "psFxaa.h"
#include "psBlit.h"
#include "psHud.h"
#include "vsBody.h"
#include "vsBodyShadow.h"
#include "psBody.h"

using Microsoft::WRL::ComPtr;
using namespace DirectX;

namespace vf {
namespace {

// Mesmos números usados em psG (scene.hlsl).
enum Mat : uint32_t { CONCRETE, FACADE, PAINT, METAL, GLASS, NEON, HEADLIGHT, TAIL, RUBBER, ROAD, PAVING, SIGN_H, SIGN_V, SCREEN, CLOTH, SKIN, HOLO, CORRUGATED, LAMP, FOLIAGE, UMBRELLA };
enum MeshId { BOX, CYL, AC, LAMPPOST, TREE, CAR, VAN, FLYER, BIKE, WHALE, TANK, ANTENNA, BALCONY, BENCH, BARRIER, SIGNAL, TORSO, HEAD, UARM, LARM, THIGH, SHIN, UMB, MESHES };

struct Vtx { XMFLOAT3 p, n; uint32_t m; };
struct Inst { XMFLOAT4 r0, r1, r2, col, ext; };
struct Range { UINT first = 0, count = 0; };
struct GpuLight { XMFLOAT3 p; float r; XMFLOAT3 c; float pad; };
struct FrameCb {
    XMFLOAT4X4 vp, ivp, svp;
    XMFLOAT3 eye; float time;
    XMFLOAT3 sun; int nLights;
    XMFLOAT2 res; float pA, pB;
    int ao, ssr, vol; float slice;
    float progress; XMFLOAT3 whale;
};
struct Rng { uint32_t s; float f() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return (s >> 8) / 16777216.f; } float r(float a, float b) { return a + (b - a) * f(); } int i(int n) { return std::min(n - 1, (int)(f() * n)); } bool p(float x) { return f() < x; } };

constexpr float kBlock = 84, kRoad = 9, kWall = 14;
constexpr int kRows = 15;
constexpr size_t kMaxAgents = 12000, kMaxCars = 900, kMaxDyn = kMaxAgents * 11 + kMaxCars + 8;
constexpr UINT kMaxLights = 112, kRain = 14000, kMaxClose = 160;
const XMFLOAT3 kSun = [] { XMFLOAT3 s; XMStoreFloat3(&s, XMVector3Normalize(XMVectorSet(.045f, .17f, 1, 0))); return s; }();
const XMFLOAT3 kNeon[] = {{1, .06f, .42f}, {.03f, .70f, 1}, {.55f, 1, .06f}, {.42f, .16f, 1}, {1, .42f, .08f}, {1, .12f, .12f}, {.10f, 1, .62f}};

// ---------- modelagem ----------
struct Sec { float z, hw, y0, y1, e; };
struct Builder {
    std::vector<Vtx> v;
    std::vector<uint32_t> ix;
    XMMATRIX T = XMMatrixIdentity();
    uint32_t vert(XMFLOAT3 p, XMFLOAT3 n, uint32_t m) {
        Vtx o;
        XMStoreFloat3(&o.p, XMVector3Transform(XMLoadFloat3(&p), T));
        XMStoreFloat3(&o.n, XMVector3Normalize(XMVector3TransformNormal(XMLoadFloat3(&n), T)));
        o.m = m;
        v.push_back(o);
        return (uint32_t)v.size() - 1;
    }
    void quad(XMFLOAT3 a, XMFLOAT3 b, XMFLOAT3 c, XMFLOAT3 d, uint32_t m) {
        XMFLOAT3 n;
        XMVECTOR A = XMLoadFloat3(&a);
        XMStoreFloat3(&n, XMVector3Normalize(XMVector3Cross(XMLoadFloat3(&b) - A, XMLoadFloat3(&d) - A)));
        uint32_t k = vert(a, n, m);
        vert(b, n, m); vert(c, n, m); vert(d, n, m);
        for (uint32_t i : {0, 1, 2, 0, 2, 3}) ix.push_back(k + i);
    }
    // Caixa apoiada em y, centrada em x e z.
    void box(float cx, float y, float cz, float sx, float sy, float sz, uint32_t m) {
        float a = cx - sx / 2, b = cx + sx / 2, c = y, d = y + sy, e = cz - sz / 2, f = cz + sz / 2;
        quad({a, c, e}, {a, d, e}, {b, d, e}, {b, c, e}, m); quad({b, c, f}, {b, d, f}, {a, d, f}, {a, c, f}, m);
        quad({a, c, f}, {a, d, f}, {a, d, e}, {a, c, e}, m); quad({b, c, e}, {b, d, e}, {b, d, f}, {b, c, f}, m);
        quad({a, d, e}, {a, d, f}, {b, d, f}, {b, d, e}, m); quad({a, c, f}, {a, c, e}, {b, c, e}, {b, c, f}, m);
    }
    // Superfície suave por seções ao longo de z; "e" vai de elipse (2) a quase retângulo (6).
    void loft(const std::vector<Sec>& s, int seg, uint32_t m, bool caps = true) {
        uint32_t base = (uint32_t)v.size();
        auto pt = [&](const Sec& q, int k) {
            float a = XM_2PI * k / seg, c = cosf(a), n = sinf(a), w = 2 / q.e;
            return XMFLOAT3{q.hw * copysignf(powf(fabsf(c), w), c), (q.y0 + q.y1) / 2 + (q.y1 - q.y0) / 2 * copysignf(powf(fabsf(n), w), n), q.z};
        };
        int rows = (int)s.size();
        std::vector<XMFLOAT3> P(rows * seg), N(rows * seg, XMFLOAT3{0, 0, 0});
        for (int r = 0; r < rows; r++) for (int k = 0; k < seg; k++) P[r * seg + k] = pt(s[r], k);
        std::vector<uint32_t> id;
        for (int r = 0; r + 1 < rows; r++)
            for (int k = 0; k < seg; k++) { uint32_t a = r * seg + k, b = r * seg + (k + 1) % seg, c = a + seg, d = b + seg; for (uint32_t q : {a, b, d, a, d, c}) id.push_back(q); }
        for (size_t t = 0; t < id.size(); t += 3) {
            XMVECTOR a = XMLoadFloat3(&P[id[t]]), n = XMVector3Cross(XMLoadFloat3(&P[id[t + 1]]) - a, XMLoadFloat3(&P[id[t + 2]]) - a);
            for (int q = 0; q < 3; q++) XMStoreFloat3(&N[id[t + q]], XMLoadFloat3(&N[id[t + q]]) + n);
        }
        for (size_t i = 0; i < P.size(); i++) vert(P[i], XMVectorGetX(XMVector3LengthSq(XMLoadFloat3(&N[i]))) > 1e-14f ? N[i] : XMFLOAT3{0, 1, 0}, m);
        for (uint32_t q : id) ix.push_back(base + q);
        if (!caps) return;
        for (int e = 0; e < 2; e++) {
            const Sec& q = s[e ? rows - 1 : 0];
            XMFLOAT3 n{0, 0, e ? 1.f : -1.f};
            uint32_t c = vert({0, (q.y0 + q.y1) / 2, q.z}, n, m);
            for (int k = 0; k < seg; k++) vert(pt(q, k), n, m);
            for (int k = 0; k < seg; k++) for (uint32_t o : {c, c + 1 + k, c + 1 + (k + 1) % seg}) ix.push_back(o);
        }
    }
    // Tronco de cone entre dois pontos.
    void rod(XMFLOAT3 a, XMFLOAT3 b, float r0, float r1, int seg, uint32_t m, bool caps = true) {
        XMVECTOR A = XMLoadFloat3(&a), d = XMLoadFloat3(&b) - A;
        float len = XMVectorGetX(XMVector3Length(d));
        XMVECTOR z = d / len, h = fabsf(XMVectorGetY(z)) > .9f ? XMVectorSet(1, 0, 0, 0) : XMVectorSet(0, 1, 0, 0), x = XMVector3Normalize(XMVector3Cross(h, z)), y = XMVector3Cross(z, x);
        XMMATRIX old = T;
        T = XMMATRIX(x, y, z, XMVectorSetW(A, 1)) * old;
        loft({{0, r0, -r0, r0, 2}, {len, r1, -r1, r1, 2}}, seg, m, caps);
        T = old;
    }
    void ball(XMFLOAT3 c, XMFLOAT3 r, int seg, uint32_t m) {
        std::vector<Sec> s;
        for (int i = 0; i <= seg / 2; i++) { float a = XM_PI * i / (seg / 2), k = std::max(.02f, sinf(a)); s.push_back({c.z - cosf(a) * r.z, r.x * k, c.y - r.y * k, c.y + r.y * k, 2}); }
        XMMATRIX old = T;
        T = XMMatrixTranslation(c.x, 0, 0) * old;
        loft(s, seg, m, false);
        T = old;
    }
    void wheel(float x, float y, float z, float r, float w, uint32_t rim) {
        float sgn = x < 0 ? -1.f : 1.f;
        rod({x - w / 2, y, z}, {x + w / 2, y, z}, r, r, 22, RUBBER);
        rod({x + sgn * (w / 2 - .02f), y, z}, {x + sgn * (w / 2 + .012f), y, z}, r * .70f, r * .66f, 20, METAL);
        for (int k = 0; k < 5; k++) { float a = XM_2PI * k / 5; rod({x + sgn * (w / 2 + .01f), y, z}, {x + sgn * (w / 2 + .02f), y + sinf(a) * r * .62f, z + cosf(a) * r * .62f}, .035f, .028f, 6, PAINT); }
        XMFLOAT3 last{};
        for (int k = 0; k <= 20; k++) { float a = XM_2PI * k / 20; XMFLOAT3 q{x + sgn * (w / 2 + .012f), y + sinf(a) * r * .74f, z + cosf(a) * r * .74f}; if (k) rod(last, q, .012f, .012f, 5, rim, false); last = q; }
    }
};

void carBody(Builder& b, bool fly) {
    b.loft({{-2.30f, .72f, .42f, .80f, 3.4f}, {-2.18f, .90f, .30f, .93f, 4}, {-1.45f, .97f, .24f, .98f, 4}, {-.2f, .98f, .23f, .90f, 4}, {1.0f, .96f, .23f, .82f, 4}, {1.85f, .90f, .25f, .68f, 3.8f}, {2.25f, .76f, .30f, .56f, 3.2f}, {2.36f, .60f, .34f, .50f, 3}}, 28, PAINT);
    b.loft({{-1.95f, .60f, .86f, .92f, 3}, {-1.35f, .74f, .84f, 1.24f, 3}, {-.55f, .76f, .82f, 1.38f, 3}, {.15f, .74f, .80f, 1.32f, 3}, {.85f, .72f, .76f, 1.02f, 3}, {1.35f, .66f, .70f, .78f, 3}}, 24, GLASS);
    b.loft({{-1.30f, .50f, 1.225f, 1.27f, 3}, {-.55f, .56f, 1.33f, 1.405f, 3}, {.02f, .52f, 1.30f, 1.36f, 3}}, 16, PAINT);
    for (float s : {-1.f, 1.f}) {
        b.box(s * .60f, .555f, 2.13f, .42f, .035f, .20f, HEADLIGHT);
        b.box(s * .52f, .72f, -2.29f, .55f, .035f, .06f, TAIL);
        b.box(s * .985f, .30f, 0, .02f, .03f, 2.2f, NEON);
        b.box(s * .93f, .93f, .62f, .22f, .10f, .14f, PAINT);
        b.box(s * .975f, .62f, -.1f, .015f, .018f, 1.9f, METAL);
        b.rod({s * .38f, .30f, -2.24f}, {s * .38f, .30f, -2.36f}, .06f, .07f, 10, METAL);
    }
    b.box(0, .745f, -2.31f, 1.1f, .012f, .03f, TAIL);
    b.box(0, .27f, 2.20f, 1.25f, .06f, .22f, METAL);
    b.box(0, 1.02f, -2.08f, 1.55f, .035f, .30f, METAL);
    for (float s : {-1.f, 1.f}) b.box(s * .62f, .90f, -2.08f, .05f, .13f, .16f, METAL);
    for (float s : {-1.f, 1.f})
        for (float z : {-1.42f, 1.42f}) {
            if (fly) { b.rod({s * .96f, .26f, z}, {s * .96f, .12f, z}, .36f, .42f, 18, METAL); b.rod({s * .96f, .125f, z}, {s * .96f, .105f, z}, .34f, .34f, 18, NEON); }
            else { b.rod({s * .60f, .36f, z}, {s * .992f, .36f, z}, .42f, .42f, 22, RUBBER); b.wheel(s * .88f, .345f, z, .345f, .24f, NEON); }
        }
}

struct Meshes {
    std::vector<Vtx> v;
    std::vector<uint32_t> ix;
    Range r[MESHES];
    float radius[MESHES]{};
    void add(MeshId id, const std::function<void(Builder&)>& f) {
        Builder b;
        f(b);
        r[id] = {(UINT)ix.size(), (UINT)b.ix.size()};
        uint32_t base = (uint32_t)v.size();
        for (auto i : b.ix) ix.push_back(base + i);
        for (auto& q : b.v) radius[id] = std::max(radius[id], sqrtf(q.p.x * q.p.x + q.p.y * q.p.y + q.p.z * q.p.z));
        v.insert(v.end(), b.v.begin(), b.v.end());
    }
    Meshes() {
        add(BOX, [](Builder& b) { b.box(0, 0, 0, 1, 1, 1, CONCRETE); });
        add(CYL, [](Builder& b) { b.rod({0, 0, 0}, {0, 1, 0}, .5f, .5f, 14, METAL); });
        add(AC, [](Builder& b) {
            b.box(0, 0, 0, .95f, .68f, .38f, PAINT);
            b.rod({-.12f, .34f, -.19f}, {-.12f, .34f, -.205f}, .28f, .28f, 20, RUBBER);
            for (int i = 0; i < 3; i++) b.rod({-.12f, .34f, -.21f}, {-.12f + .25f * cosf(i * 2.094f), .34f + .25f * sinf(i * 2.094f), -.21f}, .05f, .03f, 5, METAL);
            for (int i = 0; i < 6; i++) b.box(.34f, .10f + i * .09f, -.195f, .18f, .03f, .02f, METAL);
            b.box(-.35f, -.12f, 0, .05f, .12f, .40f, METAL); b.box(.35f, -.12f, 0, .05f, .12f, .40f, METAL);
            b.rod({.44f, .05f, .1f}, {.44f, -1.3f, .17f}, .025f, .025f, 6, RUBBER);
        });
        add(LAMPPOST, [](Builder& b) {
            b.rod({0, 0, 0}, {0, .5f, 0}, .16f, .12f, 12, METAL); b.rod({0, .5f, 0}, {0, 6.2f, 0}, .075f, .055f, 10, METAL);
            XMFLOAT3 l{0, 6.2f, 0};
            for (int i = 1; i <= 7; i++) { float a = i / 7.f * XM_PIDIV2; XMFLOAT3 q{1.7f * (1 - cosf(a)), 6.2f + .55f * sinf(a), 0}; b.rod(l, q, .05f, .045f, 8, METAL); l = q; }
            b.box(1.85f, 6.68f, 0, 1.0f, .09f, .30f, METAL); b.box(1.85f, 6.655f, 0, .86f, .025f, .20f, LAMP); b.box(0, 2.2f, 0, .17f, 1.4f, .02f, NEON);
            b.box(0, 3.4f, .35f, .03f, .9f, .55f, METAL);
        });
        add(TREE, [](Builder& b) {
            Rng g{77};
            b.box(0, 0, 0, 1.5f, .55f, 1.5f, CONCRETE); b.box(0, .5f, 0, 1.3f, .08f, 1.3f, RUBBER);
            b.rod({0, .5f, 0}, {.08f, 2.4f, .05f}, .10f, .07f, 9, CLOTH);
            for (int k = 0; k < 6; k++) {
                float a = k * 1.05f; XMFLOAT3 c{.9f * cosf(a), 3.2f + g.r(-.3f, .7f), .9f * sinf(a)};
                b.rod({.08f, 2.3f, .05f}, c, .05f, .02f, 6, CLOTH, false);
                for (int i = 0; i < 90; i++) {
                    XMVECTOR d = XMVector3Normalize(XMVectorSet(g.r(-1, 1), g.r(-1, 1), g.r(-1, 1), 0)) * g.r(.25f, .85f);
                    b.T = XMMatrixRotationRollPitchYaw(g.r(-1.2f, 1.2f), g.r(0, 6.28f), 0) * XMMatrixTranslationFromVector(XMLoadFloat3(&c) + d * XMVectorSet(1, .75f, 1, 0));
                    float s = g.r(.09f, .17f);
                    b.quad({-s, 0, -s * .6f}, {0, .04f, s}, {s, 0, -s * .6f}, {0, -.03f, -s}, FOLIAGE);
                }
                b.T = XMMatrixIdentity();
            }
        });
        add(CAR, [](Builder& b) { carBody(b, false); });
        add(FLYER, [](Builder& b) { carBody(b, true); });
        add(VAN, [](Builder& b) {
            b.loft({{-2.8f, .98f, .38f, 2.35f, 6}, {-2.7f, 1.04f, .34f, 2.45f, 6}, {1.2f, 1.04f, .34f, 2.45f, 6}, {1.35f, 1.0f, .34f, 2.30f, 6}}, 28, PAINT);
            b.loft({{1.3f, 1.0f, .34f, 1.95f, 5}, {2.1f, .98f, .34f, 1.75f, 5}, {2.65f, .94f, .36f, 1.05f, 4.5f}, {2.85f, .84f, .42f, .85f, 4}}, 24, PAINT);
            b.loft({{1.55f, 1.01f, 1.12f, 1.86f, 4}, {2.12f, .985f, 1.06f, 1.72f, 4}, {2.56f, .90f, 1.00f, 1.14f, 4}}, 20, GLASS);
            for (float s : {-1.f, 1.f}) {
                b.box(s * .62f, .74f, 2.80f, .32f, .07f, .08f, HEADLIGHT); b.box(s * .92f, 1.0f, -2.79f, .08f, .75f, .06f, TAIL); b.box(s * 1.045f, .55f, -.7f, .015f, .04f, 3.6f, NEON);
                for (float z : {-1.85f, 1.95f}) { b.rod({s * .7f, .42f, z}, {s * 1.05f, .42f, z}, .47f, .47f, 20, RUBBER); b.wheel(s * .94f, .40f, z, .40f, .25f, NEON); }
            }
            for (int i = 0; i < 5; i++) b.box(0, .9f + i * .28f, -2.80f, 1.55f, .03f, .03f, METAL);
        });
        add(BIKE, [](Builder& b) {
            // Moto baixa e longa, com o piloto deitado sobre o tanque.
            for (float z : {-.92f, .98f}) {
                b.rod({-.13f, .36f, z}, {.13f, .36f, z}, .36f, .36f, 28, RUBBER);
                for (float s : {-1.f, 1.f}) { b.rod({s * .125f, .36f, z}, {s * .14f, .36f, z}, .27f, .25f, 24, METAL); XMFLOAT3 l{}; for (int k = 0; k <= 26; k++) { float a = XM_2PI * k / 26; XMFLOAT3 q{s * .142f, .36f + .285f * sinf(a), z + .285f * cosf(a)}; if (k) b.rod(l, q, .014f, .014f, 6, NEON, false); l = q; } }
            }
            b.loft({{-1.02f, .10f, .74f, .86f, 3}, {-.75f, .19f, .56f, .88f, 3}, {-.30f, .23f, .36f, .76f, 3.4f}, {.25f, .25f, .32f, .92f, 3.4f}, {.62f, .23f, .42f, 1.00f, 3}, {.98f, .19f, .66f, .96f, 3}, {1.28f, .10f, .72f, .84f, 2.6f}}, 26, PAINT);
            b.loft({{.60f, .15f, .96f, 1.08f, 2.6f}, {.82f, .15f, .92f, 1.15f, 2.6f}, {1.10f, .10f, .84f, .95f, 2.6f}}, 16, GLASS);
            b.loft({{-.75f, .15f, .84f, .92f, 4}, {-.10f, .17f, .74f, .83f, 4}}, 14, CLOTH);
            for (float s : {-1.f, 1.f}) { b.box(s * .235f, .50f, -.05f, .02f, .035f, .9f, NEON); b.rod({s * .20f, .42f, -.45f}, {s * .22f, .52f, -1.18f}, .055f, .075f, 14, METAL); b.box(s * .07f, .81f, 1.245f, .07f, .045f, .05f, HEADLIGHT); b.rod({s * .12f, .92f, .72f}, {s * .34f, 1.02f, .62f}, .018f, .018f, 8, RUBBER); }
            b.box(0, .84f, -1.02f, .24f, .035f, .04f, TAIL); b.box(0, .795f, -1.03f, .16f, .015f, .03f, TAIL);
            // piloto
            b.loft({{-.52f, .17f, .84f, 1.10f, 2.8f}, {-.25f, .18f, .94f, 1.27f, 2.8f}, {.05f, .21f, 1.08f, 1.42f, 2.8f}, {.22f, .19f, 1.18f, 1.46f, 2.6f}, {.30f, .08f, 1.27f, 1.44f, 2.2f}}, 20, RUBBER);
            b.box(0, 1.30f, -.12f, .10f, .13f, .03f, NEON);
            b.ball({0, 1.50f, .38f}, {.135f, .150f, .165f}, 18, PAINT); b.ball({0, 1.50f, .425f}, {.118f, .085f, .135f}, 16, GLASS); b.box(0, 1.645f, .33f, .02f, .02f, .20f, NEON);
            for (float s : {-1.f, 1.f}) {
                b.rod({s * .21f, 1.36f, .13f}, {s * .33f, 1.12f, .32f}, .068f, .052f, 10, RUBBER); b.rod({s * .33f, 1.12f, .32f}, {s * .30f, 1.03f, .62f}, .052f, .040f, 10, RUBBER); b.ball({s * .30f, 1.03f, .64f}, {.045f, .045f, .055f}, 8, RUBBER);
                b.rod({s * .15f, .93f, -.42f}, {s * .29f, .80f, .06f}, .100f, .075f, 12, RUBBER); b.rod({s * .29f, .80f, .06f}, {s * .25f, .42f, -.30f}, .072f, .050f, 12, RUBBER); b.loft({{0, .01f, 0, .01f, 2}, {.01f, .01f, 0, .01f, 2}}, 4, RUBBER, false); b.box(s * .25f, .34f, -.24f, .09f, .09f, .27f, RUBBER);
            }
        });
        add(WHALE, [](Builder& b) {
            b.loft({{-12.f, .15f, -.05f, .35f, 2}, {-9.5f, .45f, -.35f, .75f, 2}, {-6.f, 1.25f, -1.1f, 1.35f, 2}, {-2.f, 2.25f, -1.9f, 2.0f, 2.2f}, {2.f, 2.65f, -2.4f, 2.15f, 2.3f}, {5.5f, 2.35f, -2.35f, 1.75f, 2.3f}, {8.f, 1.65f, -1.75f, 1.15f, 2.2f}, {9.6f, .75f, -.95f, .45f, 2}, {10.f, .2f, -.5f, .05f, 2}}, 36, HOLO);
            for (float s : {-1.f, 1.f}) {
                for (int i = 0; i < 6; i++) { float a = i / 6.f, c = (i + 1) / 6.f; auto pt = [&](float t, float w) { return XMFLOAT3{s * (2.2f + 5.2f * t), -1.2f - 1.5f * t * t, 3.6f - 3.6f * t * t + w * (1 - t * .85f)}; }; b.quad(pt(a, -.9f), pt(a, .9f), pt(c, .9f), pt(c, -.9f), HOLO); }
                for (int i = 0; i < 5; i++) { float a = i / 5.f, c = (i + 1) / 5.f; auto pt = [&](float t, float w) { return XMFLOAT3{s * 3.6f * t, .15f + .4f * t, -12.f - 1.9f * t + w * (1.1f - t * .9f)}; }; b.quad(pt(a, -.7f), pt(a, .9f), pt(c, .9f), pt(c, -.7f), HOLO); }
            }
        });
        add(TANK, [](Builder& b) {
            b.rod({0, 1.6f, 0}, {0, 4.2f, 0}, 1.5f, 1.5f, 22, CORRUGATED); b.rod({0, 4.2f, 0}, {0, 5.0f, 0}, 1.6f, .1f, 22, METAL);
            for (float x : {-1.f, 1.f}) for (float z : {-1.f, 1.f}) b.rod({x, 0, z}, {x * .95f, 1.7f, z * .95f}, .08f, .08f, 6, METAL);
            for (float x : {-1.f, 1.f}) b.rod({x, .1f, -1}, {x, 1.6f, 1}, .04f, .04f, 5, METAL);
            for (int i = 0; i < 12; i++) b.box(0, .3f + i * .35f, -1.56f, .4f, .03f, .03f, METAL);
        });
        add(ANTENNA, [](Builder& b) {
            for (int k = 0; k < 3; k++) { float a = k * 2.094f; b.rod({.45f * cosf(a), 0, .45f * sinf(a)}, {.06f * cosf(a), 9, .06f * sinf(a)}, .04f, .03f, 5, METAL); }
            for (int i = 0; i < 9; i++) for (int k = 0; k < 3; k++) { float r0 = .45f - i * .043f, r1 = r0 - .043f, a = k * 2.094f, c = a + 2.094f; b.rod({r0 * cosf(a), (float)i, r0 * sinf(a)}, {r1 * cosf(c), i + 1.f, r1 * sinf(c)}, .018f, .018f, 4, METAL, false); }
            b.rod({0, 9, 0}, {0, 12, 0}, .03f, .015f, 5, METAL); b.ball({0, 9.1f, 0}, {.16f, .16f, .16f}, 10, TAIL);
            b.T = XMMatrixRotationX(.5f) * XMMatrixTranslation(.3f, 5, -.3f); b.loft({{0, .08f, -.08f, .08f, 2}, {-.18f, .45f, -.45f, .45f, 2}, {-.26f, .62f, -.62f, .62f, 2}}, 18, PAINT, false);
        });
        add(BALCONY, [](Builder& b) {
            b.box(0, 0, 0, 2.9f, .14f, 1.1f, CONCRETE); b.box(0, 1.05f, -.52f, 2.9f, .05f, .05f, METAL); b.box(-1.42f, 1.05f, 0, .05f, .05f, 1.08f, METAL); b.box(1.42f, 1.05f, 0, .05f, .05f, 1.08f, METAL);
            for (int i = 0; i <= 18; i++) b.box(-1.42f + i * .158f, .14f, -.52f, .022f, .92f, .022f, METAL);
            for (int i = 1; i < 7; i++) for (float s : {-1.42f, 1.42f}) b.box(s, .14f, -.52f + i * .158f, .022f, .92f, .022f, METAL);
            b.box(.9f, .14f, .1f, .5f, .45f, .4f, CORRUGATED); b.box(-.7f, .14f, -.2f, .35f, .3f, .35f, CLOTH);
        });
        add(BENCH, [](Builder& b) { for (int i = 0; i < 4; i++) b.box(0, .44f, -.18f + i * .12f, 1.9f, .04f, .09f, CLOTH); for (int i = 0; i < 3; i++) b.box(0, .60f + i * .13f, .24f, 1.9f, .09f, .03f, CLOTH); for (float s : {-.8f, .8f}) { b.box(s, 0, 0, .06f, .44f, .44f, METAL); b.box(s, .44f, .26f, .06f, .5f, .05f, METAL); } b.box(0, .40f, -.22f, 1.8f, .02f, .02f, NEON); });
        add(BARRIER, [](Builder& b) { for (float s : {-1.1f, 0.f, 1.1f}) b.rod({s, 0, 0}, {s, .95f, 0}, .045f, .045f, 8, METAL); for (float y : {.45f, .9f}) b.rod({-1.2f, y, 0}, {1.2f, y, 0}, .03f, .03f, 6, METAL); });
        add(SIGNAL, [](Builder& b) {
            b.rod({0, 0, 0}, {0, 6.2f, 0}, .10f, .075f, 10, METAL); b.rod({0, 5.9f, 0}, {5.6f, 6.1f, 0}, .06f, .05f, 8, METAL);
            for (float x : {3.2f, 5.2f}) { b.box(x, 5.35f, 0, .36f, 1.05f, .26f, RUBBER); b.rod({x, 5.58f, -.13f}, {x, 5.58f, -.16f}, .11f, .11f, 14, NEON); for (float y : {5.88f, 6.18f}) b.rod({x, y, -.13f}, {x, y, -.16f}, .11f, .11f, 14, METAL); }
            b.box(0, 2.3f, -.15f, .34f, .7f, .2f, RUBBER); b.box(0, 2.42f, -.26f, .20f, .20f, .02f, NEON);
        });
        // Pessoas: cada parte tem a origem na própria articulação.
        add(TORSO, [](Builder& b) {
            b.T = XMMatrixRotationX(-XM_PIDIV2);  // z da seção vira y
            b.loft({{-.42f, .23f, -.17f, .17f, 2.6f}, {-.10f, .185f, -.125f, .125f, 2.6f}, {.05f, .165f, -.115f, .115f, 2.6f}, {.26f, .19f, -.12f, .125f, 2.6f}, {.44f, .205f, -.11f, .11f, 2.5f}, {.53f, .13f, -.08f, .08f, 2.2f}, {.60f, .055f, -.055f, .055f, 2}}, 18, CLOTH);
            b.T = XMMatrixIdentity(); b.box(0, .10f, -.155f, .24f, .30f, .10f, METAL); b.box(0, .34f, -.21f, .16f, .02f, .01f, NEON);
        });
        add(HEAD, [](Builder& b) { b.ball({0, .13f, .005f}, {.082f, .118f, .100f}, 16, SKIN); b.ball({0, .165f, -.015f}, {.092f, .098f, .102f}, 14, RUBBER); b.box(0, .125f, .092f, .125f, .028f, .025f, NEON); });
        add(UARM, [](Builder& b) { b.rod({0, .02f, 0}, {0, -.29f, 0}, .058f, .046f, 10, CLOTH); });
        add(LARM, [](Builder& b) { b.rod({0, .02f, 0}, {0, -.25f, 0}, .046f, .036f, 10, CLOTH); b.ball({0, -.30f, .01f}, {.032f, .062f, .042f}, 8, SKIN); });
        add(THIGH, [](Builder& b) { b.rod({0, .03f, 0}, {0, -.44f, 0}, .085f, .060f, 10, CLOTH); });
        add(SHIN, [](Builder& b) { b.rod({0, .02f, 0}, {0, -.44f, 0}, .060f, .042f, 10, CLOTH); b.box(0, -.50f, .05f, .095f, .09f, .26f, RUBBER); });
        add(UMB, [](Builder& b) {
            b.rod({0, -.5f, 0}, {0, .55f, 0}, .012f, .012f, 6, METAL);
            const int n = 10; XMFLOAT3 top{0, .55f, 0};
            for (int k = 0; k < n; k++) {
                auto pt = [&](int j, float r, float y) { float a = XM_2PI * j / n; return XMFLOAT3{r * cosf(a), y, r * sinf(a)}; };
                b.quad(pt(k, .36f, .47f), pt(k + 1, .36f, .47f), top, top, UMBRELLA); b.quad(pt(k, .36f, .47f), pt(k, .62f, .27f), pt(k + 1, .62f, .27f), pt(k + 1, .36f, .47f), UMBRELLA); b.rod(pt(k, .62f, .27f), pt(k + 1, .62f, .27f), .009f, .009f, 4, NEON, false);
            }
        });
    }
};

Inst make(FXMMATRIX m, XMFLOAT4 col, float mat = -1, float y = 0, float z = 1, float w = 0) {
    XMFLOAT4X4 a;
    XMStoreFloat4x4(&a, m);
    return {{a._11, a._12, a._13, a._41}, {a._21, a._22, a._23, a._42}, {a._31, a._32, a._33, a._43}, col, {mat, y, z, w}};
}

// ---------- tarefas paralelas, como as de um motor de jogo ----------
class Jobs {
public:
    Jobs() {
        unsigned n = std::clamp(std::thread::hardware_concurrency(), 2u, 32u) - 1;
        for (unsigned i = 0; i < n; i++) th.emplace_back([this] {
            for (uint32_t seen = 0;;) {
                gen.wait(seen);
                seen = gen.load();
                if (quit) return;
                drain();
                if (left.fetch_sub(1) == 1) left.notify_one();
            }
        });
    }
    ~Jobs() { quit = true; gen++; gen.notify_all(); for (auto& t : th) t.join(); }
    void run(int n, int g, const std::function<void(int, int)>& f) {
        fn = &f; total = n; grain = g; next = 0;
        left = (int)th.size();
        gen++;
        gen.notify_all();
        drain();
        for (int l; (l = left.load()) != 0;) left.wait(l);
    }
private:
    std::vector<std::thread> th;
    std::atomic<uint32_t> gen{0};
    std::atomic<int> left{0}, next{0};
    std::atomic<bool> quit{false};
    const std::function<void(int, int)>* fn = nullptr;
    int total = 0, grain = 1;
    void drain() { for (int a; (a = next.fetch_add(grain)) < total;) (*fn)(a, std::min(a + grain, total)); }
};

struct Agent { float x, z, vx, vz, phase, speed, tx, tz; uint8_t umb, robot, pal; };
struct Car { float x, y, z0, v; uint8_t kind, dir, cross; XMFLOAT3 col, neon; };

// Letreiros desenhados com as fontes do Windows.
std::vector<uint32_t> signAtlas() {
    const int W = 2048, H = 1024;
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{{sizeof(BITMAPINFOHEADER), W, -H, 1, 32}};
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    std::vector<uint32_t> out(W * H);
    if (!bmp) { DeleteDC(dc); return out; }
    HGDIOBJ ob = SelectObject(dc, bmp);
    SetTextColor(dc, 0xFFFFFF);
    SetBkMode(dc, TRANSPARENT);
    const wchar_t* h[] = {L"GAMETUNE", L"NEON BAR", L"ラーメン", L"ARCADE 24H", L"HOTEL ORION", L"カラオケ", L"CYBER CAFÉ", L"未来都市", L"SUSHI 海", L"CLUB PULSE", L"電気街", L"HIPERLOJA", L"NOODLES", L"ゲーム", L"SYNTH LAB", L"FARMÁCIA"};
    const wchar_t* v[] = {L"ラーメン", L"ホテル", L"電脳街", L"ARCADE", L"NEON", L"居酒屋", L"VOLT", L"カラオケ", L"寿司", L"CLUB", L"未来都市", L"ゲーム", L"BAR", L"温泉", L"CYBER", L"薬局"};
    auto write = [&](const std::wstring& s, RECT r, int size) {
        HFONT f = CreateFontW(-size, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Yu Gothic UI");
        HGDIOBJ of = SelectObject(dc, f);
        SIZE z{};
        GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &z);
        if (z.cx > r.right - r.left - 48) { SelectObject(dc, of); DeleteObject(f); f = CreateFontW(-size * (r.right - r.left - 48) / z.cx, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Yu Gothic UI"); of = SelectObject(dc, f); }
        DrawTextW(dc, s.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, of);
        DeleteObject(f);
    };
    for (int i = 0; i < 16; i++) {
        write(h[i], {i % 4 * 512, i / 4 * 128, i % 4 * 512 + 512, i / 4 * 128 + 128}, 84);
        int n = (int)wcslen(v[i]), step = std::min(112, 450 / n), top = 512 + (512 - step * n) / 2;
        for (int k = 0; k < n; k++) {
            std::wstring c(1, v[i][k]);
            if (c == L"ー") c = L"｜";
            write(c, {i * 128 - 24, top + k * step, i * 128 + 152, top + (k + 1) * step}, std::min(88, step * 9 / 10));
        }
    }
    GdiFlush();
    memcpy(out.data(), bits, out.size() * 4);
    SelectObject(dc, ob);
    DeleteObject(bmp);
    DeleteDC(dc);
    return out;
}
}  // namespace

#define HR(x) if (FAILED(hr = (x))) { err = fmt(L"Direct3D: falha 0x%08X em " L#x, hr).substr(0, 160); return false; }

struct Scene::Impl {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    Meshes mesh;
    Jobs jobs;

    // cidade fixa
    struct Obj { MeshId m; Inst i; XMFLOAT3 c; float r; };
    struct Chunk { BoundingBox box; bool detail; std::vector<Obj> objs; Range r[MESHES]{}; };
    std::vector<Chunk> chunks;
    std::vector<XMFLOAT4> spheres;       // por objeto, na ordem do buffer
    std::vector<uint16_t> objMesh;
    std::vector<uint8_t> objDetail;
    struct LightSrc { XMFLOAT3 p, c; float r; };
    std::vector<LightSrc> fixedLights;

    // simulação
    Shot shot = Shot::Street;
    SceneLoad load;
    std::vector<Agent> agents, prev;
    std::vector<Car> cars;
    std::vector<uint32_t> cell, order;
    std::vector<uint8_t> vis;
    std::vector<uint32_t> visible, shown;
    std::vector<uint32_t> close;         // passeio: quem está perto o bastante para o modelo detalhado
    std::vector<float> facing, stride;   // passeio: para onde cada um olha e o tamanho da passada, sem tremer com os desvios
    std::vector<people::Look> looks;     // passeio: roupa e jeito de andar
    std::vector<XMFLOAT3> was;           // passeio: posição e fase do passo no quadro anterior
    std::vector<XMFLOAT4> boneRows;
    static constexpr int kParts = people::BODY_KINDS + people::HEAD_KINDS, kBodies = kParts * 2;  // corpos e cabeças completos e, em seguida, os mesmos com menos malha
    Range bodyMesh[kBodies]{}, bodyInst[kBodies]{};
    std::vector<uint8_t> objVis;
    std::vector<Inst> dyn;
    Range dynRange[MESHES]{};
    std::vector<GpuLight> lit;
    XMFLOAT4X4 vp{}, svp{};
    XMFLOAT3 eye{}, look{}, hero{};
    float time = 0, heroLean = 0, aspect = 16 / 9.f, pA = 0, pB = 0;
    BoundingFrustum frustum;
    int calls = 0;

    // GPU
    int W = 0, H = 0, RW = 0, RH = 0, shadowSize = 2048;
    ComPtr<ID3D11Buffer> vb, ib, sib, dib, cb, objCb, lb, bodyVb, bodyIb, boneB;
    ComPtr<ID3D11ShaderResourceView> boneV;
    ComPtr<ID3D11ShaderResourceView> lbv, texA, texN, signs, shadowS;
    ComPtr<ID3D11DepthStencilView> shadowD;
    ComPtr<ID3D11InputLayout> il;
    ComPtr<ID3D11VertexShader> vsFull, vsMesh, vsShadow, vsRain, vsHolo, vsBody, vsBodyShadow;
    ComPtr<ID3D11PixelShader> psTex, psG, psAo, psAoBlur, psLight, psComp, psRain, psHolo, psDown, psUp, psTone, psFxaa, psBlit, psHud, psBody;
    ComPtr<ID3D11SamplerState> smp[3];
    ComPtr<ID3D11RasterizerState> rs, rsShadow;
    ComPtr<ID3D11DepthStencilState> dsGreater, dsLess, dsRead, dsOff;
    ComPtr<ID3D11BlendState> add, over;
    struct Tex { ComPtr<ID3D11Texture2D> t; ComPtr<ID3D11RenderTargetView> r; ComPtr<ID3D11ShaderResourceView> s; int w = 0, h = 0; };
    Tex ga, gn, ge, ao0, ao1, hdr0, hdr1, ldr, fin, bloom[6];
    ComPtr<ID3D11DepthStencilView> dsv, dsvRead;
    ComPtr<ID3D11ShaderResourceView> depthS;
    FrameCb f{};

    // ---------- montagem da cidade ----------
    void put(Chunk& c, MeshId m, const Inst& i) {
        Obj o{m, i, {i.r0.w, i.r1.w, i.r2.w}, 0};
        auto len = [](const XMFLOAT4& v) { return sqrtf(v.x * v.x + v.y * v.y + v.z * v.z); };
        o.r = mesh.radius[m] * std::max({len(i.r0), len(i.r1), len(i.r2)});
        if (m == BOX) { float h = len(i.r1); o.c.y += h / 2; o.r = .5f * sqrtf(len(i.r0) * len(i.r0) + h * h + len(i.r2) * len(i.r2)); }
        c.objs.push_back(o);
    }
    void block(Chunk& c, float x, float y, float z, float sx, float sy, float sz, XMFLOAT3 col, float mat, float e1 = 0, float e2 = 1, float e3 = 0, float yaw = 0) {
        put(c, BOX, make(XMMatrixScaling(sx, sy, sz) * XMMatrixRotationY(yaw) * XMMatrixTranslation(x, y, z), {col.x, col.y, col.z, 1}, mat, e1, e2, e3));
    }
    void prop(Chunk& c, MeshId m, float x, float y, float z, float yaw, XMFLOAT3 col, float scale = 1, float glow = 2.5f) {
        put(c, m, make(XMMatrixScaling(scale, scale, scale) * XMMatrixRotationY(yaw) * XMMatrixTranslation(x, y, z), {col.x, col.y, col.z, 1}, -1, 0, glow));
    }
    void light(float x, float y, float z, XMFLOAT3 c, float k, float r) { fixedLights.push_back({{x, y, z}, {c.x * k, c.y * k, c.z * k}, r}); }
    void rope(Chunk& c, XMFLOAT3 a, XMFLOAT3 b, float sag, XMFLOAT3 col, bool bulbs) {
        const int n = 10;
        XMFLOAT3 l = a;
        for (int i = 1; i <= n; i++) {
            float t = i / (float)n;
            XMFLOAT3 q{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t - sag * 4 * t * (1 - t), a.z + (b.z - a.z) * t};
            XMVECTOR A = XMLoadFloat3(&l), d = XMLoadFloat3(&q) - A, y = XMVector3Normalize(d), x = XMVector3Normalize(XMVector3Cross(y, XMVectorSet(0, .1f, 1, 0)));
            put(c, CYL, make(XMMATRIX(x * .035f, d, XMVector3Cross(x, y) * .035f, XMVectorSetW(A, 1)), {.05f, .05f, .05f, 1}, (float)RUBBER));
            if (bulbs && i < n) block(c, q.x, q.y - .42f, q.z, .28f, .36f, .28f, col, (float)NEON, 0, 2);
            l = q;
        }
    }
    void building(Chunk& big, Chunk& det, Rng& g, float side, float x0, float z0, float wz, bool front) {
        float wx = 24, cx = side * (x0 + wx / 2), cz = z0 + wz / 2, seed = floorf(g.f() * 1000);
        int style = g.i(4), floors = front ? 4 + g.i(14) : 8 + g.i(24);
        if (g.p(.12f)) floors += 12;
        const XMFLOAT3 walls[] = {{.55f, .50f, .52f}, {.32f, .34f, .42f}, {.62f, .52f, .44f}, {.26f, .25f, .32f}, {.44f, .30f, .30f}, {.38f, .44f, .46f}};
        XMFLOAT3 wall = walls[g.i(6)], neon = kNeon[g.i(7)];
        float h = (front ? 4.5f : 0) + floors * 3.5f, face = side * x0, in = -side, yaw = side > 0 ? XM_PIDIV2 : -XM_PIDIV2;
        block(big, cx, 0, cz, wx, h, wz, wall, (float)FACADE, seed, front ? 1.f : 0.f, (float)style);
        if (g.p(.55f)) {
            float h2 = (4 + g.i(front ? 10 : 16)) * 3.5f, w2 = std::max(6.f, wz - 6);
            block(big, cx + side * 3, h, cz, 18, h2, w2, wall, (float)FACADE, seed + 1, 0, (float)((style + 1) % 4));
            if (front) block(det, cx + side * 3, h + h2, cz, 18.5f, .8f, w2 + .5f, wall, (float)CONCRETE);
            prop(det, ANTENNA, cx + side * 3 + g.r(-5, 5), h + h2, cz, g.r(0, 6), {.7f, .7f, .72f}, g.r(.8f, 1.6f));
        } else if (g.p(.6f)) prop(det, TANK, cx + g.r(-6, 6), h, cz + g.r(-2, 2), g.r(0, 6), {.45f, .30f, .22f}, 1.1f);
        block(det, cx, h, cz, wx + .5f, .9f, wz + .5f, wall, (float)CONCRETE);
        for (int i = 0; i < 4; i++) block(det, cx + g.r(-9, 9), h + .8f, cz + g.r(-wz / 3, wz / 3), g.r(1, 3), g.r(1, 2.4f), g.r(1, 3), {.5f, .5f, .55f}, (float)CORRUGATED);
        // Letreiro de cobertura, virado para quem percorre a avenida.
        if (g.p(front ? .45f : .3f)) {
            float w = std::min(20.f, 14 + g.f() * 6), sh = w / 4;
            bool scr = g.p(.4f);
            block(det, cx, h + 1.6f, z0 + .6f, w, scr ? w * .55f : sh, .4f, neon, (float)(scr ? SCREEN : SIGN_H), (float)g.i(16), scr ? 1.5f : 3.5f);
            for (float o : {-.4f, 0.f, .4f}) block(det, cx + o * w, h, z0 + 1.3f, .2f, 2.4f, .2f, {.2f, .2f, .2f}, (float)METAL);
        }
        if (!front) return;
        block(det, face + in * .55f, 4.35f, cz, 1.3f, .28f, wz - .3f, {.4f, .4f, .45f}, (float)METAL);
        block(det, face + in * 1.18f, 4.30f, cz, .05f, .06f, wz - .4f, neon, (float)NEON, 0, 5);
        for (int k = 0; k < (int)(wz / 6); k++) {
            float zc = z0 + 3 + k * 6;
            XMFLOAT3 n = kNeon[g.i(7)];
            if (g.p(.8f)) block(det, face + in * 1.28f, 4.55f, zc, 4.6f, 1.15f, .16f, n, (float)SIGN_H, (float)g.i(16), 3.2f, 0, yaw);
            if (g.p(.45f)) light(face + in * 1.8f, 2.6f, zc, g.p(.5f) ? XMFLOAT3{1, .62f, .34f} : n, 7, 9);
            if (g.p(.3f)) { block(det, face + in * .55f, .18f, zc + 2.1f, 1.1f, 1.95f, .85f, {.7f, .12f, .15f}, (float)PAINT, 0, 1, 0, yaw); block(det, face + in * .99f, .75f, zc + 2.1f, .95f, 1.2f, .04f, {.75f, .9f, 1}, (float)SCREEN, 3, 1.1f, 0, yaw); }
            if (g.p(.25f)) for (int q = 0; q < 3; q++) block(det, face + in * g.r(.5f, .9f), .18f + (q == 2 ? .62f : 0), zc - 2.2f + q % 2 * .8f, .7f, .6f, .7f, {.36f, .30f, .24f}, (float)(q % 2 ? CORRUGATED : CONCRETE), 0, 1, 0, g.r(-.2f, .2f));
        }
        int up = floors;
        if (style == 0 || style == 3)
            for (int r = 0; r < up; r += 2) block(det, face + in * .12f, 4.5f + r * 3.5f - .1f, cz, .45f, .22f, wz + .2f, wall, (float)CONCRETE);
        if (style == 2) for (int k = 0; k <= (int)(wz / 6); k++) block(det, face + in * .2f, 4.5f, z0 + k * 6, .6f, h - 4.5f, .45f, wall, (float)CONCRETE);
        bool balc = style == 0 && g.p(.5f);
        for (int r = 0; r < std::min(up, 14); r++)
            for (int k = 0; k < (int)(wz / 3); k++) {
                float zc = z0 + 1.5f + k * 3, yb = 4.5f + r * 3.5f;
                if (balc && k % 2 == 0) prop(det, BALCONY, face + in * .55f, yb + .1f, zc, yaw, wall);
                else if (style != 1 && g.p(.22f)) prop(det, AC, face + in * .28f, yb + .15f, zc + g.r(-.7f, .7f), yaw, {.62f, .62f, .60f});
            }
        for (int k = 0; k < 2; k++) { float zp = z0 + g.r(.3f, wz - .3f); put(det, CYL, make(XMMatrixScaling(.16f, h - 4.6f, .16f) * XMMatrixTranslation(face + in * .14f, 4.6f, zp), {.3f, .3f, .3f, 1}, (float)METAL)); }
        for (int k = 0; k < 2; k++)
            if (g.p(.75f)) {
                float sh = g.r(5, 11), sw = sh / 4, zs = z0 + (k ? wz - 1.2f : 1.2f), ys = 6.2f + g.r(0, std::max(.1f, std::min(h - sh - 7, 9.f)));
                XMFLOAT3 n = kNeon[g.i(7)];
                block(det, face + in * (sw / 2 + .45f), ys, zs, sw, sh, .32f, n, (float)SIGN_V, (float)g.i(16), 3.4f);
                for (float o : {.15f, .85f}) block(det, face + in * .3f, ys + sh * o, zs, .8f, .08f, .08f, {.2f, .2f, .2f}, (float)METAL);
                light(face + in * (sw + .8f), ys + sh * .35f, zs, n, 26, 20);
            }
        if (g.p(.35f) && wz >= 18 && h > 24) {
            bool tall = g.p(.5f);
            float sw = tall ? 8.f : 13.f, sh = tall ? 13.f : 7.5f;
            block(det, face + in * .45f, 9, cz, sw + .5f, sh + .5f, .4f, {.1f, .1f, .1f}, (float)METAL, 0, 1, 0, yaw);
            block(det, face + in * .75f, 9.25f, cz, sw, sh, .3f, neon, (float)SCREEN, (float)g.i(16), 1.7f, 0, yaw);
            light(face + in * 3, 13, cz, neon, 55, 30);
        }
    }
    void city() {
        Rng g{20261};
        for (int k = -1; k < kRows; k++) {
            float z0 = k * kBlock;
            for (float side : {-1.f, 1.f}) {
                Chunk big{{}, false, {}}, det{{}, true, {}}, far1{{}, false, {}}, far2{{}, true, {}};
                block(big, side * 11.5f, 0, z0 + kBlock / 2, 5, .18f, kBlock - 14, {1, 1, 1}, (float)PAVING);
                for (int c = 0; c < 4; c++)
                    for (float z = z0 + 7, end = z0 + kBlock - 7; end - z >= 12;) {
                        float left = end - z, wz = left < 24 ? floorf(left / 6) * 6 : 12.f + 6 * g.i(3);
                        if (c == 0) building(big, det, g, side, kWall, z, wz, true);
                        else building(far1, far2, g, side, kWall + c * 32, z, wz, false);
                        z += wz + (left - wz < 12 ? 100 : g.r(0, .6f));
                    }
                for (int i = 0; i < 5; i++) {
                    float z = z0 + 14 + i * 14;
                    prop(det, LAMPPOST, side * 9.7f, .18f, z, side > 0 ? XM_PI : 0, i % 2 ? XMFLOAT3{1, .60f, .26f} : XMFLOAT3{.55f, .85f, 1}, 1, 1.6f);
                    light(side * 7.9f, 6.5f, z, i % 2 ? XMFLOAT3{1, .60f, .28f} : XMFLOAT3{.55f, .82f, 1}, 34, 19);
                    if (i < 4) {
                        prop(det, TREE, side * 10.3f, .18f, z + 7, g.r(0, 6), {.16f, .11f, .08f}, g.r(.9f, 1.15f));
                        if (g.p(.6f)) prop(det, BENCH, side * 10.2f, .18f, z + 3.6f, side > 0 ? -XM_PIDIV2 : XM_PIDIV2, kNeon[1]);
                        if (g.p(.7f)) prop(det, BARRIER, side * 9.25f, .18f, z + 10.2f, XM_PIDIV2, {.5f, .5f, .5f});
                    }
                }
                prop(det, SIGNAL, side * 9.6f, .18f, z0 + kBlock - 8, side > 0 ? XM_PI : 0, {.1f, 1, .45f}, 1, 5);
                if (side > 0) {
                    for (int i = 0; i < 4; i++) { float z = z0 + g.r(10, kBlock - 10), y = g.r(9, 17); rope(det, {-14, y, z}, {14, y + g.r(-2, 2), z + g.r(-6, 6)}, g.r(1, 2.2f), kNeon[g.i(7)], i < 2); }
                    if (k % 3 == 1) {
                        float y = 21 + g.i(3) * 3.5f, z = z0 + 45;
                        block(big, 0, y, z, 30, 7, 6, {.30f, .32f, .40f}, (float)FACADE, 500.f + k, 0, 1);
                        block(det, 0, y - .5f, z, 30, .5f, 6.4f, {.4f, .4f, .4f}, (float)METAL); block(det, 0, y - .56f, z - 3.1f, 30, .08f, .08f, kNeon[1], (float)NEON, 0, 6); block(det, 0, y + 7, z, 30, .4f, 6.6f, {.4f, .4f, .4f}, (float)METAL);
                        block(det, 0, y + 1.6f, z - 3.25f, 15, 3.75f, .25f, kNeon[k % 7], (float)SIGN_H, 0, 2.4f);
                    }
                }
                for (auto* c : {&big, &det, &far1, &far2}) if (!c->objs.empty()) chunks.push_back(std::move(*c));
            }
        }
        Chunk ground{{}, false, {}};
        block(ground, 0, -1, 560, 1600, 1, 1700, {1, 1, 1}, (float)ROAD);
        chunks.push_back(ground);
        std::vector<uint32_t> unused;
        for (auto& c : chunks) {
            std::stable_sort(c.objs.begin(), c.objs.end(), [](auto& a, auto& b) { return a.m < b.m; });
            XMFLOAT3 lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f};
            for (auto& o : c.objs) {
                if (!c.r[o.m].count) c.r[o.m].first = (UINT)spheres.size();
                c.r[o.m].count++;
                spheres.push_back({o.c.x, o.c.y, o.c.z, o.r});
                objMesh.push_back((uint16_t)o.m);
                objDetail.push_back(c.detail);
                lo = {std::min(lo.x, o.c.x - o.r), std::min(lo.y, o.c.y - o.r), std::min(lo.z, o.c.z - o.r)};
                hi = {std::max(hi.x, o.c.x + o.r), std::max(hi.y, o.c.y + o.r), std::max(hi.z, o.c.z + o.r)};
            }
            BoundingBox::CreateFromPoints(c.box, XMLoadFloat3(&lo), XMLoadFloat3(&hi));
        }
    }

    // ---------- simulação ----------
    static constexpr float CS = 1.1f, X0 = -66;
    static constexpr int GX = 120, GZ = 900;
    float Z0 = -40;  // acompanha a câmera quando ela atravessa a cidade
    bool roaming() const { return shot >= Shot::Circuit; }
    int cellOf(float x, float z) const { return std::clamp((int)((x - X0) / CS), 0, GX - 1) + std::clamp((int)((z - Z0) / CS), 0, GZ - 1) * GX; }
    float focusZ() const { return roaming() ? eye.z : shot == Shot::Crowd ? 3 * kBlock : shot == Shot::Flight ? 470.f : 90.f; }
    void retarget(Agent& a, uint32_t seed) {
        Rng g{seed | 1};
        g.f(); g.f();
        if (shot == Shot::Crowd) {
            float c = focusZ();
            bool ave = std::fabs(a.z - c) > 7;
            // Quem está na avenida passa pelo cruzamento; quem está nele escolhe um dos quatro lados.
            if (ave) { a.tx = g.r(-10, 10); a.tz = c + g.r(-6, 6); }
            else if (g.p(.6f)) { a.tx = g.r(-12.5f, 12.5f); const float side = g.p(.5f) ? 1.f : -1.f; a.tz = c + side * g.r(12, 62); }
            else { const float side = g.p(.5f) ? 1.f : -1.f; a.tx = side * g.r(16, 55); a.tz = c + g.r(-6, 6); }
        } else {
            const bool ahead = a.tz != 0 ? a.tz > a.z : a.vz >= 0;
            // No passeio, cada sentido usa um lado da calçada.
            a.tx = copysignf(shot != Shot::Tour ? g.r(10.2f, 13.f) : ahead ? g.r(11.9f, 12.4f) : g.r(10.6f, 11.4f), a.x);
            a.tz = a.z + ((shot == Shot::Tour ? ahead : a.vz >= 0) ? 60.f : -60.f);
        }
    }
    void begin(Shot s, const SceneLoad& l) {
        shot = s; load = l;
        load.agents = std::clamp(l.agents, 0, (int)kMaxAgents);
        load.cars = std::clamp(l.cars, 0, (int)kMaxCars);
        Z0 = -40;
        if (roaming()) camera(0);
        Rng g{777};
        agents.resize(load.agents);
        float c = focusZ();
        for (auto& a : agents) {
            a = {};
            if (shot == Shot::Crowd) { bool st = g.p(.25f); a.x = st ? g.r(-55, 55) : g.r(-12.8f, 12.8f); a.z = st ? c + g.r(-6.5f, 6.5f) : c + g.r(-62, 62); }
            else { const float side = g.p(.5f) ? 1.f : -1.f; a.x = side * g.r(10.2f, 13.2f); a.z = c - 90 + g.r(0, 260); }
            a.speed = g.r(1.0f, 1.8f); a.phase = g.r(0, 6.28f); a.vz = g.p(.5f) ? a.speed : -a.speed;
            a.umb = g.p(.42f); a.robot = g.p(.3f); a.pal = (uint8_t)g.i(12);
            if (shot == Shot::Tour) {
                a.robot = 0; a.umb = a.umb && g.p(.8f);
                a.speed = a.vz > 0 ? g.r(1.62f, 1.78f) : g.r(1.15f, 1.6f);  // quem vai junto com a câmera mantém o passo dela
                a.vz = copysignf(a.speed, a.vz);
                if (std::fabs(a.z - eye.z) < 60) a.x = copysignf(a.vz > 0 ? 12.1f : 11, a.x);
            }
            retarget(a, g.s);
        }
        if (shot == Shot::Tour) {
            for (int i = 0; i < 60; i++) separate();
            facing.clear(); stride.clear(); looks.clear(); was.clear();
            for (size_t i = 0; i < agents.size(); i++) {
                const Agent& a = agents[i];
                looks.push_back(people::lookOf((uint32_t)i, a.umb, a.x > 0));
                facing.push_back(a.vz > 0 ? 0 : XM_PI);
                stride.push_back(people::strideOf(looks[i], a.speed));
                was.push_back({a.x, a.z, a.phase});
            }
        }
        prev = agents;
        cars.clear();
        const XMFLOAT3 paint[] = {{.62f, .02f, .05f}, {.02f, .10f, .38f}, {.55f, .57f, .62f}, {.02f, .02f, .03f}, {.70f, .34f, .02f}, {.03f, .30f, .26f}, {.30f, .06f, .42f}};
        int ground = shot == Shot::Crowd ? 0 : load.cars / 2;
        for (int i = 0; i < load.cars; i++) {
            Car q{};
            q.col = paint[g.i(7)]; q.neon = kNeon[g.i(7)];
            if (i < ground) {
                int lane = i % 4;
                q.x = lane == 0 ? 2.35f : lane == 1 ? 6.7f : lane == 2 ? -2.35f : -6.7f;
                q.dir = lane < 2; q.v = lane == 0 ? 15.f : lane == 1 ? 12.f : lane == 2 ? 16.f : 13.f;
                q.z0 = c - 100 + (i / 4) * std::max(11.f, (roaming() ? 8 * kBlock : 420.f) / std::max(1, ground / 4)) + g.r(-1.5f, 1.5f) - (shot == Shot::Tour && lane == 1 ? 20 : 0); q.kind = (uint8_t)(g.p(.2f) ? VAN : CAR);
            } else {
                q.kind = FLYER; q.cross = g.p(.3f); q.dir = g.p(.5f);
                // Um sorteio por instrução: numa só expressão, a ordem entre eles ficaria a critério do compilador e a cena mudaria.
                const float level = 14 + 4.2f * g.i(8);
                q.y = level + g.r(-.5f, .5f); q.v = 20 + 1.5f * floorf(q.y / 4.2f);
                q.x = (q.dir ? 1 : -1) * (2.5f + 3.6f * g.i(3)); q.z0 = c - 200 + g.r(0, 640);
            }
            cars.push_back(q);
        }
        dyn.resize(kMaxDyn);
        simulate(load.skip, 0);
    }
    // Limites da calçada no passeio: sem atravessar bancos, canteiros nem caixas junto às lojas.
    static float onSidewalk(float x, float z) {
        const float in = z - floorf(z / kBlock) * kBlock, m = fmodf(in, 14);
        const float lim = in > 14 && in < 70 ? std::max(.65f * ease((1.9f - std::fabs(m - 3.6f)) / .7f), 1.25f * ease((2.1f - std::fabs(m - 7)) / 1.1f)) : 0;
        return copysignf(std::clamp(std::fabs(x), 10.1f + lim, 12.45f), x);
    }
    static float reach(const Agent& a, const Agent& b) { return !a.umb || !b.umb ? .66f : (a.tz > a.z) == (b.tz > b.z) ? 1.22f : .95f; }
    // Colisão do passeio: afasta quem está perto demais até ninguém se tocar. Os guarda-chuvas também contam.
    void separate() {
        const int n = (int)agents.size();
        order.resize(n);
        for (int i = 0; i < n; i++) order[i] = i;
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return agents[a].z < agents[b].z; });
        for (int pass = 0; pass < 60; pass++) {
            bool any = false;
            for (int i = 0; i < n; i++)
                for (int j = i + 1; j < n && agents[order[j]].z - agents[order[i]].z < 1.3f; j++) {
                    Agent &a = agents[order[i]], &b = agents[order[j]];
                    float dx = b.x - a.x, dz = b.z - a.z, r = reach(a, b), d = dx * dx + dz * dz;
                    if (d >= r * r) continue;
                    d = sqrtf(d);
                    // Lado a lado num trecho estreito, só há espaço em fila: cada passada inclina mais o empurrão.
                    dz += .02f * (1 + pass);
                    const float k = (r - d) * .52f / hypotf(dx, dz);
                    a.x -= dx * k; a.z -= dz * k; b.x += dx * k; b.z += dz * k;
                    any = true;
                }
            for (auto& a : agents) {
                if (eye.y < 2.6f && a.x > 0) {  // quem assiste também ocupa espaço, maior à frente e atrás
                    const float dx = a.x - eye.x - .02f, dz = a.z - eye.z, deep = a.tz > a.z ? 2.1f : 1.2f, e = hypotf(dx / .72f, dz / deep);
                    if (e < 1) { a.x = eye.x + dx / std::max(e, .05f); a.z = eye.z + dz / std::max(e, .05f); any |= e < .995f; }
                }
                a.x = onSidewalk(a.x, a.z);
            }
            if (!any) break;
        }
    }
    // Menor folga, em metros, entre duas pessoas perto da câmera, e entre elas e a câmera.
    float clearance() const {
        float m = 9;
        for (size_t i = 0; i < agents.size(); i++) {
            const Agent& a = agents[i];
            if (std::fabs(a.z - eye.z) > 60) continue;
            if (eye.y < 2.6f) m = std::min(m, hypotf(a.x - eye.x, a.z - eye.z) - .45f);
            for (size_t j = i + 1; j < agents.size(); j++) m = std::min(m, hypotf(a.x - agents[j].x, a.z - agents[j].z) - reach(a, agents[j]) + .08f);
        }
        return m;
    }
    void think(int a0, int a1, float dt) {
        for (int i = a0; i < a1; i++) {
            const Agent& p = prev[i];
            Agent a = p;
            float dx = p.tx - p.x, dz = p.tz - p.z, d = sqrtf(dx * dx + dz * dz) + 1e-4f;
            if (d < 1.5f || (shot == Shot::Tour && std::fabs(dz) < 1.5f)) { retarget(a, (uint32_t)i * 2654435761u ^ (uint32_t)(p.phase * 4096)); dx = a.tx - p.x; dz = a.tz - p.z; d = sqrtf(dx * dx + dz * dz) + 1e-4f; }
            dx /= d; dz /= d;
            float sx = 0, sz = 0, ax = 0, az = 0, n = 0;
            int cx = std::clamp((int)((p.x - X0) / CS), 1, GX - 2), cz = std::clamp((int)((p.z - Z0) / CS), 1, GZ - 2);
            for (int z = cz - 1; z <= cz + 1; z++)
                for (uint32_t k = cell[z * GX + cx - 1], e = cell[z * GX + cx + 2]; k < e; k++) {
                    const Agent& o = prev[order[k]];
                    float ox = p.x - o.x, oz = p.z - o.z, q = ox * ox + oz * oz;
                    if (q > 1.6f || q < 1e-7f) continue;
                    float w = .30f / (q + .06f);
                    sx += ox * w; sz += oz * w; ax += o.vx; az += o.vz; n++;
                }
            // Olha adiante e reduz o passo onde a multidão está densa.
            float crowd = 0;
            for (int s = 1; s <= 10; s++) { int q = cellOf(p.x + dx * s * .8f, p.z + dz * s * .8f); crowd += (float)std::min(3u, cell[q + 1] - cell[q]) / s; }
            float v = p.speed * std::clamp(1.15f - crowd * .07f, .45f, 1.f), wx = dx * v + sx + (n ? ax / n * .15f : 0), wz = dz * v + sz + (n ? az / n * .15f : 0), l = sqrtf(wx * wx + wz * wz) + 1e-4f, m = std::min(l, p.speed * 1.4f) / l, k = std::min(1.f, dt * 5);
            a.vx += (wx * m - a.vx) * k; a.vz += (wz * m - a.vz) * k;
            a.x += a.vx * dt; a.z += a.vz * dt;
            if (shot == Shot::Crowd) { if (std::fabs(a.z - focusZ()) > 6.8f) a.x = std::clamp(a.x, -13.2f, 13.2f); }
            else if (shot == Shot::Tour) {
                // Quem vem de frente abre caminho com antecedência.
                if (eye.y < 2.6f && a.vz < 0 && a.z > eye.z && a.z < eye.z + 9 && a.x > eye.x - .85f) a.x -= .6f * dt;
                a.x = onSidewalk(a.x, a.z);
            }
            else a.x = copysignf(std::clamp(std::fabs(a.x), 10.f, 13.3f), a.x);
            // Quem fica para trás reaparece adiante, longe demais para ser visto surgindo.
            if (roaming()) { float jump = a.z < eye.z - 60 ? 260.f : a.z > eye.z + 200 ? -260.f : 0.f; a.z += jump; a.tz += jump; }
            a.phase = fmodf(a.phase + dt * sqrtf(a.vx * a.vx + a.vz * a.vz) * 4.1f, XM_2PI);
            agents[i] = a;
            vis[i] = frustum.Contains(BoundingSphere({a.x, 1.f, a.z}, 1.3f)) != DISJOINT && (a.x - eye.x) * (a.x - eye.x) + (a.z - eye.z) * (a.z - eye.z) < 170.f * 170.f;
        }
    }
    void animate(int k0, int k1, const Range* r) {
        static const XMFLOAT4 pal[12] = {{.05f, .06f, .09f, 1}, {.10f, .10f, .12f, 1}, {.32f, .05f, .07f, 1}, {.06f, .13f, .26f, 1}, {.45f, .42f, .38f, 1}, {.16f, .12f, .09f, 1}, {.50f, .32f, .06f, 1}, {.06f, .22f, .18f, 1}, {.20f, .08f, .30f, 1}, {.55f, .56f, .60f, 1}, {.08f, .08f, .08f, 1}, {.30f, .30f, .34f, 1}};
        for (int k = k0; k < k1; k++) {
            const Agent& a = agents[shown[k]];
            float ph = a.phase, s = sinf(ph), gait = std::min(1.f, sqrtf(a.vx * a.vx + a.vz * a.vz) / 1.2f);
            float ground = std::fabs(a.x) > 9 && std::fabs(a.z - floorf(a.z / kBlock + .5f) * kBlock) > 7 ? .18f : 0.f;
            XMMATRIX root = XMMatrixRotationY(atan2f(a.vx, a.vz)) * XMMatrixTranslation(a.x, ground + .955f + .025f * cosf(2 * ph) * gait, a.z);
            XMFLOAT4 c = pal[a.pal], pants{c.x * .45f + .02f, c.y * .45f + .02f, c.z * .45f + .03f, 1};
            const XMFLOAT3& n = kNeon[a.pal % 7];
            float rb = a.robot;
            auto out = [&](int id, int slot, FXMMATRIX m, XMFLOAT4 col, float glow) { dyn[r[id].first + slot] = make(m, col, -1, rb, glow); };
            XMMATRIX body = XMMatrixRotationRollPitchYaw(.05f * gait, .09f * s * gait, 0) * root;
            out(TORSO, k, body, c, 0);
            out(HEAD, k, XMMatrixRotationY(-.09f * s) * XMMatrixTranslation(0, .57f, .015f) * body, {n.x, n.y, n.z, 1}, rb ? 5.f : 0.f);
            for (int q = 0; q < 2; q++) {
                float d = q ? 1.f : -1.f, sw = d * s * gait, swp = std::max(0.f, d * cosf(ph)) * gait;
                bool hold = q && a.umb;
                XMMATRIX ua = XMMatrixRotationRollPitchYaw(hold ? -.85f : sw * .55f, 0, d * .10f) * XMMatrixTranslation(d * .215f, .43f, 0) * body, la = XMMatrixRotationX(hold ? -1.5f : -.35f - .2f * gait) * XMMatrixTranslation(0, -.28f, 0) * ua;
                out(UARM, k * 2 + q, ua, c, 0); out(LARM, k * 2 + q, la, c, 0);
                XMMATRIX th = XMMatrixRotationX(-sw * -.52f - .08f * gait) * XMMatrixTranslation(d * .095f, -.03f, 0) * root;
                out(THIGH, k * 2 + q, th, pants, 0); out(SHIN, k * 2 + q, XMMatrixRotationX(.12f + swp * .95f) * XMMatrixTranslation(0, -.435f, 0) * th, pants, 0);
            }
            XMMATRIX um = a.umb ? XMMatrixRotationX(.08f) * XMMatrixTranslation(.20f, .72f, .26f) * root : XMMatrixScaling(0, 0, 0);
            Inst& u = dyn[r[UMB].first + k];
            u = make(um, {n.x, n.y, n.z, 1}, -1, 0, 1.6f);
        }
    }
    // Quem está perto: ossos de cada um e, depois dos guarda-chuvas distantes, os de perto.
    UINT pose(UINT at) {
        static const XMFLOAT3 cloth[12] = {{.045f, .055f, .08f}, {.10f, .10f, .105f}, {.20f, .045f, .045f}, {.045f, .085f, .15f}, {.34f, .28f, .21f}, {.15f, .10f, .065f}, {.40f, .23f, .05f}, {.06f, .12f, .10f}, {.10f, .06f, .14f}, {.42f, .42f, .43f}, {.030f, .030f, .034f}, {.19f, .20f, .22f}};
        for (auto& r : bodyInst) r = {};
        if (close.empty()) return at;
        boneRows.resize(close.size() * people::BONES * 3);
        std::vector<XMFLOAT4X4> umb(close.size());
        jobs.run((int)close.size(), 8, [&](int a0, int a1) {
            for (int c = a0; c < a1; c++) {
                const uint32_t id = close[c];
                const Agent& a = agents[id];
                const float ground = std::fabs(a.x) > 9 && std::fabs(a.z - floorf(a.z / kBlock + .5f) * kBlock) > 7 ? .18f : 0.f;
                people::Pose p;
                people::walk(p, looks[id], a.phase, stride[id], time, facing[id], a.x, ground, a.z, a.umb, a.tz > a.z ? .24f : 0);
                for (int b = 0; b < people::BONES; b++) { XMFLOAT4X4 m; XMStoreFloat4x4(&m, XMMatrixTranspose(p.bone[b])); std::memcpy(&boneRows[(c * people::BONES + b) * 3], &m, 48); }
                XMStoreFloat4x4(&umb[c], p.umbrella);
            }
        });
        for (size_t c = 0; c < close.size(); c++) {
            const Agent& a = agents[close[c]];
            const XMFLOAT3& n = kNeon[a.pal % 7];
            if (a.umb) { dyn[at++] = make(XMLoadFloat4x4(&umb[c]), {n.x, n.y, n.z, 1}, -1, 0, 1.6f); dynRange[UMB].count++; }
        }
        for (int k = 0; k < kBodies; k++) {
            bodyInst[k].first = at;
            for (size_t c = 0; c < close.size(); c++) {
                const uint32_t id = close[c];
                const Agent& a = agents[id];
                const bool far_ = hypotf(a.x - eye.x, a.z - eye.z) + eye.y > 10;
                const people::Look& l = looks[id];
                if (l.body + far_ * kParts != k && people::BODY_KINDS + l.head + far_ * kParts != k) continue;
                const XMFLOAT3 &w = cloth[a.pal], &n = kNeon[(a.pal + id) % 7];
                dyn[at++] = {{(float)(c * people::BONES), 0, 0, 0}, {n.x, n.y, n.z, 0}, {}, {w.x, w.y, w.z, 1}, {(id * 61 % 97) / 97.f, (float)l.body, (float)l.head, 0}};
                bodyInst[k].count++;
            }
        }
        return at;
    }
    void bodies(ID3D11VertexShader* vs) {
        if (close.empty() || shot != Shot::Tour) return;
        ID3D11Buffer* b[] = {bodyVb.Get(), dib.Get()};
        UINT st[] = {sizeof(people::Vtx), sizeof(Inst)}, of[] = {0, 0};
        ctx->IASetVertexBuffers(0, 2, b, st, of);
        ctx->IASetIndexBuffer(bodyIb.Get(), DXGI_FORMAT_R32_UINT, 0);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->VSSetShaderResources(11, 1, boneV.GetAddressOf());
        for (int k = 0; k < kBodies; k++) if (bodyInst[k].count) { ctx->DrawIndexedInstanced(bodyMesh[k].count, bodyInst[k].count, bodyMesh[k].first, 0, bodyInst[k].first); calls++; }
        ctx->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R32_UINT, 0);
    }
    struct Pose { XMFLOAT3 e, l; float roll = 0, fov = .95f; };
    struct Key { float t, v; };
    static float ease(float k) { k = std::clamp(k, 0.f, 1.f); return k * k * (3 - 2 * k); }
    // Curva suave pelos pontos dados.
    static float curve(std::initializer_list<Key> list, float t) {
        const Key* k = list.begin();
        const int n = (int)list.size();
        if (t <= k[0].t) return k[0].v;
        if (t >= k[n - 1].t) return k[n - 1].v;
        int i = 0;
        while (t > k[i + 1].t) i++;
        auto slope = [&](int j) { return j <= 0 || j >= n - 1 ? 0.f : (k[j + 1].v - k[j - 1].v) / (k[j + 1].t - k[j - 1].t); };
        const float d = k[i + 1].t - k[i].t, u = (t - k[i].t) / d, u2 = u * u, u3 = u2 * u;
        return (2 * u3 - 3 * u2 + 1) * k[i].v + (u3 - 2 * u2 + u) * d * slope(i) + (3 * u2 - 2 * u3) * k[i + 1].v + (u3 - u2) * d * slope(i + 1);
    }
    static Pose mix(const Pose& a, const Pose& b, float k) {
        Pose p;
        XMStoreFloat3(&p.e, XMVectorLerp(XMLoadFloat3(&a.e), XMLoadFloat3(&b.e), k));
        XMStoreFloat3(&p.l, XMVectorLerp(XMLoadFloat3(&a.l), XMLoadFloat3(&b.l), k));
        p.roll = a.roll + (b.roll - a.roll) * k; p.fov = a.fov + (b.fov - a.fov) * k;
        return p;
    }
    // Atrás da moto, que passa por z0 em t = 0.
    Pose chase(float t, float z0) {
        float z = z0 + 15 * t, sway = sinf(t * .9f);
        hero = {2.35f + .55f * sway, 0, z};
        heroLean = -.20f * cosf(t * .9f);
        return {{hero.x + .95f + .5f * sinf(t * .45f), 1.75f + .35f * sinf(t * .6f), z - 4.6f - .5f * cosf(t * .5f)}, {hero.x - .5f, 1.85f, z + 9}, .03f * cosf(t * .9f), 1.02f};
    }
    static Pose walk(float t) {
        const float z = 100 + 1.7f * t, step = t * 11.3f;  // cadência de quem anda sem pressa
        const float yaw = curve({{0, 0}, {3, .1f}, {6, .8f}, {8.5f, .6f}, {11, -.5f}, {14.5f, -.7f}, {17, .05f}, {19, -.2f}, {21, -.35f}, {24, -.35f}}, t);
        const float pitch = curve({{0, .02f}, {6, -.03f}, {9, 0}, {11, .10f}, {14, .28f}, {17, .02f}, {21, 0}}, t);
        XMFLOAT3 e{12.25f + .03f * sinf(step / 2), 1.68f + .028f * sinf(step), z};
        return {e, {e.x + 9 * sinf(yaw) * cosf(pitch), e.y + 9 * sinf(pitch), e.z + 9 * cosf(yaw) * cosf(pitch)}, .004f * sinf(step / 2), 1.05f};
    }
    // Voo entre os prédios. "s" conta da decolagem, em z0; "height" é a altura ao longo do tempo.
    static Pose fly(float s, float z0, std::initializer_list<Key> height, float dive) {
        auto at = [&](float q) { return XMFLOAT3{3 + 5 * sinf(q * .42f) * ease(q / 3) - 3 * ease(q / 4), curve(height, q), z0 + 15 * q + .25f * std::max(0.f, q) * q}; };
        XMFLOAT3 p = at(s), q = at(s + 1.4f);
        return {p, {q.x, p.y - 1.5f + .5f * (q.y - p.y) - dive, q.z}, -.13f * sinf(s * .42f) * ease(s / 3), .95f};
    }
    Pose circuit(float t) {
        Pose a = chase(t, load.from);
        if (t <= 12) return a;
        return mix(a, fly(t - 12, load.from + 15 * 12 - 4.6f, {{0, 2.5f}, {4, 9}, {7, 16}, {10, 12}, {13, 5}, {15, 4.5f}, {19, 9}}, 0), ease((t - 12) / 3));
    }
    Pose tour(float t) {
        // A moto alcança quem caminha aos 22,75 s: é aí que a câmera passa da calçada para a rua.
        const float board = 21, take = 43, z0 = 143.3f - 15 * 22.75f;
        Pose a = chase(t, z0);
        if (t < board + 3.5f) { float k = ease((t - board) / 3.5f); Pose p = mix(walk(t), a, k); p.e.y += .9f * sinf(k * XM_PI); return p; }
        if (t <= take) return a;
        return mix(a, fly(t - take, z0 + 15 * take - 4.6f, {{0, 2.5f}, {4, 10}, {7, 17}, {10, 11}, {13, 9}, {16, 24}, {19, 52}, {22, 72}}, 11 * ease((t - take - 14) / 6)), ease((t - take) / 3));
    }
    void camera(float t) {
        Pose c;
        if (shot == Shot::Street) c = chase(t, 62);
        else if (shot == Shot::Circuit) c = circuit(t);
        else if (shot == Shot::Tour) c = tour(t);
        else if (shot == Shot::Crowd) {
            float z = focusZ();
            c.e = {7.5f * sinf(t * .32f - .7f), 9.5f + 1.6f * sinf(t * .5f), z - 38 + 2.2f * t};
            c.l = {-1.5f, 1.2f, z - 8 + 2.2f * t};
        } else {
            float k = std::min(1.f, t / 4.2f); k = k * k * (3 - 2 * k);
            c.e = {-5.5f + 8 * k, 19 - 14.5f * k, 400 + 19 * t};
            c.l = {1 - k, 19 - 12.5f * k, 426 + 19 * t};
        }
        eye = c.e; look = c.l;
        if (roaming()) Z0 = floorf((eye.z - 150) / CS) * CS;
        XMVECTOR E = XMLoadFloat3(&eye), F = XMVector3Normalize(XMLoadFloat3(&look) - E), S = XMLoadFloat3(&kSun);
        const float nr = .15f, fr = 2200, fov = c.fov;
        XMMATRIX view = XMMatrixLookToLH(E, F, XMVectorSet(c.roll, 1, 0, 0));
        XMMATRIX pr = XMMatrixPerspectiveFovLH(fov, aspect, fr, nr);  // profundidade invertida: precisão ao longe
        XMFLOAT4X4 pf;
        XMStoreFloat4x4(&pf, pr);
        pA = pf._33; pB = pf._43;
        XMStoreFloat4x4(&vp, view * pr);
        BoundingFrustum::CreateFromMatrix(frustum, XMMatrixPerspectiveFovLH(fov, aspect, nr, 1400));
        frustum.Transform(frustum, XMMatrixInverse(nullptr, view));
        // Sombra ao redor da câmera, presa à grade de texels para não tremer.
        const float half = 62;
        XMVECTOR mid = E + XMVectorSetY(F, 0) * 48, X = XMVector3Normalize(XMVector3Cross(XMVectorSet(0, 1, 0, 0), S)), Y = XMVector3Cross(S, X);
        float tx = 2 * half / shadowSize, px = floorf(XMVectorGetX(XMVector3Dot(mid, X)) / tx) * tx, py = floorf(XMVectorGetX(XMVector3Dot(mid, Y)) / tx) * tx, pz = XMVectorGetX(XMVector3Dot(mid, S));
        XMMATRIX sv = XMMatrixInverse(nullptr, XMMATRIX(X, Y, -S, XMVectorSetW(X * px + Y * py + S * (pz + 520), 1)));
        XMStoreFloat4x4(&svp, sv * XMMatrixOrthographicOffCenterLH(-half, half, -half, half, 0, 700));
    }
    void simulate(float t, float dt) {
        time = t;
        dt = std::min(dt, .05f);
        camera(t);
        int n = (int)agents.size();
        vis.assign(n, 0);
        // Física em passos menores que o quadro, como nos motores de jogo.
        dt /= std::max(1, load.substeps);
        for (int q = 0; q < std::max(1, load.substeps); q++) {
        prev.swap(agents);
        cell.assign(GX * GZ + 2, 0);
        order.resize(n);
        for (auto& a : prev) cell[cellOf(a.x, a.z) + 2]++;
        for (size_t i = 2; i < cell.size(); i++) cell[i] += cell[i - 1];
        for (int i = 0; i < n; i++) order[cell[cellOf(prev[i].x, prev[i].z) + 1]++] = i;
        agents.resize(n);
        jobs.run(n, 48, [&](int a, int b) { think(a, b, dt); });
        }
        shown.clear();
        close.clear();
        if (shot == Shot::Tour) {
            separate();
            for (int i = 0; i < n; i++) {
                float turn = atan2f(agents[i].vx, agents[i].vz) - facing[i];
                turn -= XM_2PI * floorf(turn / XM_2PI + .5f);
                facing[i] += turn * std::min(1.f, dt * 3);
                // O passo avança o quanto a pessoa de fato andou: assim os pés não deslizam.
                Agent& a = agents[i];
                const float gone = (a.x - was[i].x) * sinf(facing[i]) + (a.z - was[i].y) * cosf(facing[i]);
                stride[i] += (people::strideOf(looks[i], hypotf(a.vx, a.vz)) - stride[i]) * std::min(1.f, dt * 2);
                a.phase = fmodf(was[i].z + (std::fabs(gone) < 1 ? gone / stride[i] * XM_2PI : 0) + XM_2PI, XM_2PI);
                was[i] = {a.x, a.z, a.phase};
            }
        }
        for (int i = 0; i < n; i++) if (vis[i]) (shot == Shot::Tour && close.size() < kMaxClose && hypotf(agents[i].x - eye.x, agents[i].z - eye.z) + eye.y < 30 ? close : shown).push_back(i);
        UINT at = 0, k = (UINT)shown.size();
        for (auto& r : dynRange) r = {};
        for (auto [m, c] : {std::pair{TORSO, 1}, {HEAD, 1}, {UARM, 2}, {LARM, 2}, {THIGH, 2}, {SHIN, 2}, {UMB, 1}}) { dynRange[m] = {at, k * c}; at += k * c; }
        jobs.run((int)k, 32, [&](int a, int b) { animate(a, b, dynRange); });
        at = pose(at);

        // Tráfego, com inclinação e luzes próprias.
        lit.clear();
        std::vector<std::pair<float, GpuLight>> cand;
        auto lamp = [&](XMFLOAT3 p, XMFLOAT3 c, float r) {
            float dx = p.x - eye.x, dy = p.y - eye.y, dz = p.z - eye.z, d = sqrtf(dx * dx + dy * dy + dz * dz), fade = std::clamp((165 - d) / 45, 0.f, 1.f);
            if (fade <= 0 || frustum.Contains(BoundingSphere(p, r)) == DISJOINT) return;
            cand.push_back({d / r, {p, r, {c.x * fade, c.y * fade, c.z * fade}, 0}});
        };
        for (auto& l : fixedLights) lamp(l.p, l.c, l.r);
        std::vector<Inst> kind[3];
        const int ids[3] = {CAR, VAN, FLYER};
        for (auto& q : cars) {
            float len = roaming() ? 8 * kBlock : 640, p = q.z0 + (q.dir ? 1 : -1) * q.v * t, b = focusZ() - 200, z = b + fmodf(fmodf(p - b, len) + len, len), x = q.x, yaw = q.dir ? 0.f : XM_PI;
            if (q.cross) { x = z - focusZ() - 100; z = floorf(q.z0 / kBlock + .5f) * kBlock + q.x * .6f; yaw += XM_PIDIV2; }
            if (q.cross && roaming()) {  // cruza sempre na mesma rua, sem ser arrastado pela câmera
                float row = floorf(q.z0 / kBlock + .5f) * kBlock;
                x = fmodf(fmodf(p, len) + len, len) - len / 2;
                z = b + fmodf(fmodf(row - b, len) + len, len) + q.x * .6f;
            }
            const bool bike = shot == Shot::Street || roaming();
            if (q.kind != FLYER && bike && x == 2.35f && std::fabs(z - hero.z) < 13) continue;
            float bob = q.kind == FLYER ? .25f * sinf(t * 1.3f + q.z0) : 0;
            // Em voo, quem vem de frente sobe um pouco para não atravessar a câmera.
            if (q.kind == FLYER && roaming() && eye.y > 5 && std::fabs(x - eye.x) < 5 && std::fabs(q.y - eye.y) < 5) bob += (5 - std::fabs(q.y - eye.y)) * (q.y < eye.y && q.y > 17 ? -1 : 1) * ease(1.6f - std::fabs(z - eye.z) / 40);
            XMFLOAT3 w{x, q.y + bob, z};
            if (frustum.Contains(BoundingSphere(w, 4)) != DISJOINT)
                for (int c = 0; c < 3; c++) if (ids[c] == q.kind) kind[c].push_back(make(XMMatrixRotationRollPitchYaw(q.kind == FLYER ? .03f : 0, yaw, .03f * sinf(t + q.z0)) * XMMatrixTranslation(w.x, w.y, w.z), {q.col.x, q.col.y, q.col.z, 1}, -1, 0, q.kind == FLYER ? 6.f : 2.f));
            float fx = sinf(yaw), fz = cosf(yaw);
            if (q.kind == FLYER) lamp({x, w.y - .8f, z}, {q.neon.x * 9, q.neon.y * 9, q.neon.z * 9}, 11);
            else { lamp({x + fx * 5, .75f, z + fz * 5}, {7, 6.5f, 5.8f}, 10); lamp({x - fx * 2.9f, .7f, z - fz * 2.9f}, {5, .25f, .3f}, 6); }
        }
        if (shot == Shot::Street || roaming()) lamp({hero.x, .6f, hero.z - 1.9f}, {2.2f, .08f, .10f}, 5);
        std::sort(cand.begin(), cand.end(), [](auto& a, auto& b) { return a.first < b.first; });
        for (auto& [d, l] : cand) if (lit.size() < kMaxLights) lit.push_back(l);
        for (int c = 0; c < 3; c++) { dynRange[ids[c]] = {at, (UINT)kind[c].size()}; for (auto& i : kind[c]) dyn[at++] = i; }
        if (shot == Shot::Street || roaming()) { dynRange[BIKE] = {at, 1}; dyn[at++] = make(XMMatrixRotationZ(heroLean) * XMMatrixTranslation(hero.x, 0, hero.z), {.72f, .02f, .05f, 1}, -1, 0, 5); }
        if (shot != Shot::Crowd) {
            float base = shot == Shot::Street ? 62 + 15 * t + 62 : 400 + 19 * t + 58, wy = shot == Shot::Street ? 17.f : 20.f;
            // Nas cenas longas ela vem ao encontro da câmera duas vezes: na rua e no voo.
            if (shot == Shot::Circuit) { base = load.from + (t < 14 ? 160 : 500); wy = t < 14 ? 17.f : 24.f; }
            if (shot == Shot::Tour) { base = t < 41 ? 415.f : 1010.f; wy = t < 41 ? 17.f : 46.f; }
            dynRange[WHALE] = {at, 1}; dyn[at++] = make(XMMatrixScaling(1.15f, 1.15f, 1.15f) * XMMatrixRotationRollPitchYaw(-.06f, XM_PI + .30f, .05f) * XMMatrixTranslation(-1.5f + sinf(t * .4f), wy, base - t * 2), {.05f, .75f, 1, 1}, HOLO, 0, .75f); }
        dynCount = at;

        // Descarte por objeto, em paralelo.
        if (load.perObject) {
            objVis.resize(spheres.size());
            jobs.run((int)spheres.size(), 1024, [&](int a, int b) {
                for (int i = a; i < b; i++) {
                    auto& s = spheres[i];
                    float dx = s.x - eye.x, dy = s.y - eye.y, dz = s.z - eye.z, d2 = dx * dx + dy * dy + dz * dz;
                    objVis[i] = d2 < s.w * s.w * 170 * 170 && frustum.Contains(BoundingSphere({s.x, s.y, s.z}, s.w)) != DISJOINT;
                }
            });
            visible.clear();
            for (size_t i = 0; i < spheres.size(); i++) if (objVis[i]) visible.push_back((uint32_t)i);
        }
    }
    UINT dynCount = 0;

    // ---------- desenho ----------
    bool target(Tex& t, int w, int h, DXGI_FORMAT fm, std::wstring& err, int mips = 1) {
        HRESULT hr;
        t = {};
        CD3D11_TEXTURE2D_DESC d(fm, w, h, 1, mips, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0, 1, 0, mips != 1 ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0);
        HR(dev->CreateTexture2D(&d, nullptr, &t.t));
        CD3D11_RENDER_TARGET_VIEW_DESC rd(D3D11_RTV_DIMENSION_TEXTURE2D, fm, 0);
        HR(dev->CreateRenderTargetView(t.t.Get(), &rd, &t.r));
        HR(dev->CreateShaderResourceView(t.t.Get(), nullptr, &t.s));
        t.w = w; t.h = h;
        return true;
    }
    void upload(ID3D11Buffer* b, const void* d, size_t n) {
        D3D11_MAPPED_SUBRESOURCE m;
        if (n && SUCCEEDED(ctx->Map(b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { memcpy(m.pData, d, n); ctx->Unmap(b, 0); }
    }
    void bindCommon() {
        ID3D11Buffer* c[] = {cb.Get(), objCb.Get()};
        ctx->VSSetConstantBuffers(0, 2, c);
        ctx->PSSetConstantBuffers(0, 2, c);
        ID3D11SamplerState* s[] = {smp[0].Get(), smp[1].Get(), smp[2].Get()};
        ctx->PSSetSamplers(0, 3, s);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->RSSetState(rs.Get());
    }
    void view(int w, int h) { D3D11_VIEWPORT v{0, 0, (float)w, (float)h, 0, 1}; ctx->RSSetViewports(1, &v); }
    void unbind() { ID3D11ShaderResourceView* n[12]{}; ctx->PSSetShaderResources(0, 12, n); }
    void pass(Tex& to, ID3D11PixelShader* ps, std::initializer_list<std::pair<UINT, ID3D11ShaderResourceView*>> in) {
        ctx->OMSetRenderTargets(1, to.r.GetAddressOf(), nullptr);
        for (auto& [slot, s] : in) ctx->PSSetShaderResources(slot, 1, &s);
        view(to.w, to.h);
        ctx->VSSetShader(vsFull.Get(), nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->Draw(3, 0);
        calls++;
    }
    void draw(MeshId m, UINT first, UINT n) { if (n) { ctx->DrawIndexedInstanced(mesh.r[m].count, n, mesh.r[m].first, 0, first); calls++; } }
    void bindInstances(ID3D11Buffer* inst) {
        ID3D11Buffer* b[] = {vb.Get(), inst};
        UINT st[] = {sizeof(Vtx), sizeof(Inst)}, of[] = {0, 0};
        ctx->IASetVertexBuffers(0, 2, b, st, of);
    }
    void statics(const std::function<bool(const Chunk&)>& pick) {
        bindInstances(sib.Get());
        for (auto& c : chunks) if (pick(c)) for (int m = 0; m < MESHES; m++) draw((MeshId)m, c.r[m].first, c.r[m].count);
    }
    void dynamics(bool single) {
        bindInstances(dib.Get());
        for (int m = 0; m < MESHES; m++) {
            if (m == WHALE) continue;
            Range q = dynRange[m];
            for (UINT n = single ? std::min(q.count, 1200u) : 0; n; n--, q.first++, q.count--) { upload(objCb.Get(), &dyn[q.first].col, 16); draw((MeshId)m, q.first, 1); }
            draw((MeshId)m, q.first, q.count);
        }
    }

    void render() {
        calls = 0;
        bindCommon();
        unbind();
        XMStoreFloat4x4(&f.ivp, XMMatrixInverse(nullptr, XMLoadFloat4x4(&vp)));
        f.vp = vp; f.svp = svp; f.eye = eye; f.time = time; f.sun = kSun; f.nLights = (int)lit.size();
        f.res = {(float)RW, (float)RH}; f.pA = pA; f.pB = pB; f.ao = load.ao; f.ssr = load.ssr; f.vol = load.vol; f.slice = 0;
        upload(cb.Get(), &f, sizeof f);
        upload(lb.Get(), lit.data(), lit.size() * sizeof(GpuLight));
        upload(dib.Get(), dyn.data(), dynCount * sizeof(Inst));
        if (shot == Shot::Tour && !close.empty()) upload(boneB.Get(), boneRows.data(), boneRows.size() * sizeof(XMFLOAT4));
        ctx->IASetInputLayout(il.Get());
        ctx->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R32_UINT, 0);

        // sombras
        ctx->OMSetRenderTargets(0, nullptr, shadowD.Get());
        ctx->ClearDepthStencilView(shadowD.Get(), D3D11_CLEAR_DEPTH, 1, 0);
        ctx->OMSetDepthStencilState(dsLess.Get(), 0);
        ctx->RSSetState(rsShadow.Get());
        view(shadowSize, shadowSize);
        ctx->VSSetShader(vsShadow.Get(), nullptr, 0);
        ctx->PSSetShader(nullptr, nullptr, 0);
        statics([&](const Chunk& c) { float z = c.box.Center.z - eye.z, e = c.box.Extents.z; return c.box.Center.x - c.box.Extents.x < 45 && c.box.Center.x + c.box.Extents.x > -45 && z + e > -40 && z - e < (c.detail ? 120 : 560); });
        if (shot != Shot::Crowd) dynamics(false);
        bodies(vsBodyShadow.Get());

        // materiais
        ID3D11RenderTargetView* gb[] = {ga.r.Get(), gn.r.Get(), ge.r.Get()};
        ctx->OMSetRenderTargets(3, gb, dsv.Get());
        ctx->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 0, 0);
        ctx->OMSetDepthStencilState(dsGreater.Get(), 0);
        ctx->RSSetState(rs.Get());
        view(RW, RH);
        ctx->VSSetShader(vsMesh.Get(), nullptr, 0);
        ctx->PSSetShader(psG.Get(), nullptr, 0);
        ID3D11ShaderResourceView* mt[] = {texA.Get(), texN.Get(), signs.Get()};
        ctx->PSSetShaderResources(0, 3, mt);
        if (load.perObject) {
            // Um envio de constantes e uma chamada por objeto: é o que carrega o fio principal e o driver.
            bindInstances(sib.Get());
            for (uint32_t i : visible) { XMFLOAT4 c = spheres[i]; upload(objCb.Get(), &c, sizeof c); draw((MeshId)objMesh[i], i, 1); }
        } else
            statics([&](const Chunk& c) {
                if (frustum.Contains(c.box) == DISJOINT) return false;
                float dz = std::max(0.f, std::fabs(c.box.Center.z - eye.z) - c.box.Extents.z);
                return !c.detail || dz < 330;
            });
        dynamics(load.perObject);
        ctx->PSSetShader(psBody.Get(), nullptr, 0);
        bodies(vsBody.Get());

        // iluminação
        ctx->OMSetDepthStencilState(dsOff.Get(), 0);
        pass(ao0, psAo.Get(), {{3, ga.s.Get()}, {4, gn.s.Get()}, {5, ge.s.Get()}, {6, depthS.Get()}, {8, lbv.Get()}, {9, shadowS.Get()}});
        pass(ao1, psAoBlur.Get(), {{7, ao0.s.Get()}});
        pass(hdr0, psLight.Get(), {{7, nullptr}, {10, ao1.s.Get()}});
        ctx->GenerateMips(hdr0.s.Get());
        pass(hdr1, psComp.Get(), {{7, hdr0.s.Get()}});

        // chuva e hologramas
        unbind();
        ctx->OMSetRenderTargets(1, hdr1.r.GetAddressOf(), dsvRead.Get());
        ctx->OMSetDepthStencilState(dsRead.Get(), 0);
        ctx->OMSetBlendState(add.Get(), nullptr, ~0u);
        if (dynRange[WHALE].count) { bindInstances(dib.Get()); ctx->VSSetShader(vsHolo.Get(), nullptr, 0); ctx->PSSetShader(psHolo.Get(), nullptr, 0); draw(WHALE, dynRange[WHALE].first, 1); }
        ctx->VSSetShader(vsRain.Get(), nullptr, 0);
        ctx->PSSetShader(psRain.Get(), nullptr, 0);
        ctx->Draw(kRain * 6, 0);
        ctx->OMSetBlendState(nullptr, nullptr, ~0u);
        ctx->OMSetDepthStencilState(dsOff.Get(), 0);

        // brilho, cor e serrilhado
        for (int i = 0; i < 6; i++) {
            if (i < 2) { f.slice = i == 0 ? 1.f : 0.f; upload(cb.Get(), &f, sizeof f); }
            ID3D11ShaderResourceView* none = nullptr;
            ctx->PSSetShaderResources(7, 1, &none);
            pass(bloom[i], psDown.Get(), {{7, i ? bloom[i - 1].s.Get() : hdr1.s.Get()}});
        }
        ctx->OMSetBlendState(add.Get(), nullptr, ~0u);
        for (int i = 4; i >= 0; i--) { ID3D11ShaderResourceView* none = nullptr; ctx->PSSetShaderResources(7, 1, &none); pass(bloom[i], psUp.Get(), {{7, bloom[i + 1].s.Get()}}); }
        ctx->OMSetBlendState(nullptr, nullptr, ~0u);
        unbind();
        pass(ldr, psTone.Get(), {{7, hdr1.s.Get()}, {5, bloom[0].s.Get()}});
        f.res = {(float)W, (float)H};
        upload(cb.Get(), &f, sizeof f);
        pass(fin, psFxaa.Get(), {{7, ldr.s.Get()}});
        unbind();
    }

    bool init(int shadow, std::wstring& err) {
        HRESULT hr;
        shadowSize = shadow;
        const D3D11_INPUT_ELEMENT_DESC ie[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0}, {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0}, {"MAT", 0, DXGI_FORMAT_R32_UINT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"I", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1}, {"I", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1}, {"I", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1},
            {"I", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48, D3D11_INPUT_PER_INSTANCE_DATA, 1}, {"I", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 64, D3D11_INPUT_PER_INSTANCE_DATA, 1}};
        HR(dev->CreateInputLayout(ie, _countof(ie), k_vsMesh, sizeof k_vsMesh, &il));
#define VS(n) HR(dev->CreateVertexShader(k_##n, sizeof k_##n, nullptr, &n))
#define PS(n) HR(dev->CreatePixelShader(k_##n, sizeof k_##n, nullptr, &n))
        VS(vsFull); VS(vsMesh); VS(vsShadow); VS(vsRain); VS(vsHolo); VS(vsBody); VS(vsBodyShadow);
        PS(psTex); PS(psG); PS(psAo); PS(psAoBlur); PS(psLight); PS(psComp); PS(psRain); PS(psHolo); PS(psDown); PS(psUp); PS(psTone); PS(psFxaa); PS(psBlit); PS(psHud); PS(psBody);
        city();
        std::vector<Inst> st;
        for (auto& c : chunks) { for (auto& o : c.objs) st.push_back(o.i); c.objs = {}; }
        auto immut = [&](const void* d, size_t n, UINT bind, ComPtr<ID3D11Buffer>& out) { CD3D11_BUFFER_DESC b((UINT)n, bind, D3D11_USAGE_IMMUTABLE); D3D11_SUBRESOURCE_DATA s{d}; return dev->CreateBuffer(&b, &s, &out); };
        HR(immut(mesh.v.data(), mesh.v.size() * sizeof(Vtx), D3D11_BIND_VERTEX_BUFFER, vb));
        HR(immut(mesh.ix.data(), mesh.ix.size() * 4, D3D11_BIND_INDEX_BUFFER, ib));
        {
            people::Mesh all;
            for (int k = 0; k < kBodies; k++) {
                const int part = k % kParts;
                const float detail = k < kParts ? 1.f : .5f;
                people::Mesh m = part < people::BODY_KINDS ? people::bodyMesh(part, detail) : people::headMesh(part - people::BODY_KINDS, detail);
                bodyMesh[k] = {(UINT)all.ix.size(), (UINT)m.ix.size()};
                for (uint32_t i : m.ix) all.ix.push_back(i + (uint32_t)all.v.size());
                all.v.insert(all.v.end(), m.v.begin(), m.v.end());
            }
            HR(immut(all.v.data(), all.v.size() * sizeof(people::Vtx), D3D11_BIND_VERTEX_BUFFER, bodyVb));
            HR(immut(all.ix.data(), all.ix.size() * 4, D3D11_BIND_INDEX_BUFFER, bodyIb));
            CD3D11_BUFFER_DESC b(kMaxClose * people::BONES * 48, D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 48);
            HR(dev->CreateBuffer(&b, nullptr, &boneB));
            HR(dev->CreateShaderResourceView(boneB.Get(), nullptr, &boneV));
        }
        HR(immut(st.data(), st.size() * sizeof(Inst), D3D11_BIND_VERTEX_BUFFER, sib));
        CD3D11_BUFFER_DESC bd((UINT)(kMaxDyn * sizeof(Inst)), D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE);
        HR(dev->CreateBuffer(&bd, nullptr, &dib));
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.ByteWidth = sizeof(FrameCb);
        HR(dev->CreateBuffer(&bd, nullptr, &cb));
        bd.ByteWidth = 16;
        HR(dev->CreateBuffer(&bd, nullptr, &objCb));
        bd.ByteWidth = kMaxLights * sizeof(GpuLight); bd.BindFlags = D3D11_BIND_SHADER_RESOURCE; bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; bd.StructureByteStride = sizeof(GpuLight);
        HR(dev->CreateBuffer(&bd, nullptr, &lb));
        HR(dev->CreateShaderResourceView(lb.Get(), nullptr, &lbv));
        CD3D11_SAMPLER_DESC sd(D3D11_DEFAULT);
        sd.Filter = D3D11_FILTER_ANISOTROPIC; sd.MaxAnisotropy = 8; sd.AddressU = sd.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
        HR(dev->CreateSamplerState(&sd, &smp[0]));
        sd = CD3D11_SAMPLER_DESC(D3D11_DEFAULT);
        HR(dev->CreateSamplerState(&sd, &smp[1]));
        sd.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT; sd.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
        HR(dev->CreateSamplerState(&sd, &smp[2]));
        CD3D11_RASTERIZER_DESC rd(D3D11_DEFAULT);
        rd.CullMode = D3D11_CULL_NONE;
        HR(dev->CreateRasterizerState(&rd, &rs));
        rd.SlopeScaledDepthBias = 1.8f; rd.DepthClipEnable = FALSE;
        HR(dev->CreateRasterizerState(&rd, &rsShadow));
        CD3D11_DEPTH_STENCIL_DESC dd(D3D11_DEFAULT);
        HR(dev->CreateDepthStencilState(&dd, &dsLess));
        dd.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL;
        HR(dev->CreateDepthStencilState(&dd, &dsGreater));
        dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        HR(dev->CreateDepthStencilState(&dd, &dsRead));
        dd.DepthEnable = FALSE;
        HR(dev->CreateDepthStencilState(&dd, &dsOff));
        CD3D11_BLEND_DESC bl(D3D11_DEFAULT);
        auto& q = bl.RenderTarget[0];
        q.BlendEnable = TRUE; q.SrcBlend = q.DestBlend = q.SrcBlendAlpha = q.DestBlendAlpha = D3D11_BLEND_ONE;
        HR(dev->CreateBlendState(&bl, &add));
        q.DestBlend = q.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        HR(dev->CreateBlendState(&bl, &over));

        // sombra
        ComPtr<ID3D11Texture2D> t;
        CD3D11_TEXTURE2D_DESC td(DXGI_FORMAT_R32_TYPELESS, shadowSize, shadowSize, 1, 1, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE);
        HR(dev->CreateTexture2D(&td, nullptr, &t));
        CD3D11_DEPTH_STENCIL_VIEW_DESC dv(D3D11_DSV_DIMENSION_TEXTURE2D, DXGI_FORMAT_D32_FLOAT);
        HR(dev->CreateDepthStencilView(t.Get(), &dv, &shadowD));
        CD3D11_SHADER_RESOURCE_VIEW_DESC sv(D3D11_SRV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R32_FLOAT);
        HR(dev->CreateShaderResourceView(t.Get(), &sv, &shadowS));

        // letreiros
        auto px = signAtlas();
        td = CD3D11_TEXTURE2D_DESC(DXGI_FORMAT_B8G8R8A8_UNORM, 2048, 1024, 1, 0, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0, 1, 0, D3D11_RESOURCE_MISC_GENERATE_MIPS);
        HR(dev->CreateTexture2D(&td, nullptr, t.ReleaseAndGetAddressOf()));
        HR(dev->CreateShaderResourceView(t.Get(), nullptr, &signs));
        ctx->UpdateSubresource(t.Get(), 0, nullptr, px.data(), 2048 * 4, 0);
        ctx->GenerateMips(signs.Get());

        // materiais: desenhados pela própria placa
        const int N = 1024, L = 6;
        ComPtr<ID3D11Texture2D> m[2];
        ComPtr<ID3D11ShaderResourceView>* out[] = {&texA, &texN};
        const DXGI_FORMAT fm[] = {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT};
        for (int i = 0; i < 2; i++) {
            td = CD3D11_TEXTURE2D_DESC(fm[i], N, N, L, 0, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0, 1, 0, D3D11_RESOURCE_MISC_GENERATE_MIPS);
            HR(dev->CreateTexture2D(&td, nullptr, &m[i]));
            HR(dev->CreateShaderResourceView(m[i].Get(), nullptr, out[i]->ReleaseAndGetAddressOf()));
        }
        bindCommon();
        view(N, N);
        ctx->VSSetShader(vsFull.Get(), nullptr, 0);
        ctx->PSSetShader(psTex.Get(), nullptr, 0);
        ctx->OMSetDepthStencilState(dsOff.Get(), 0);
        for (int s = 0; s < L; s++) {
            ID3D11RenderTargetView* r[2]{};
            for (int i = 0; i < 2; i++) { CD3D11_RENDER_TARGET_VIEW_DESC v(D3D11_RTV_DIMENSION_TEXTURE2DARRAY, fm[i], 0, s, 1); HR(dev->CreateRenderTargetView(m[i].Get(), &v, &r[i])); }
            f.slice = (float)s;
            upload(cb.Get(), &f, sizeof f);
            ctx->OMSetRenderTargets(2, r, nullptr);
            ctx->Draw(3, 0);
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            for (auto* p : r) p->Release();
        }
        ctx->GenerateMips(texA.Get());
        ctx->GenerateMips(texN.Get());
        return true;
    }
    bool resize(int w, int h, float scale, float screen, std::wstring& err) {
        aspect = screen;
        HRESULT hr;
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        unbind();
        W = w; H = h; RW = (int)(w * scale + .5f); RH = (int)(h * scale + .5f);
        const DXGI_FORMAT hd = DXGI_FORMAT_R16G16B16A16_FLOAT, c8 = DXGI_FORMAT_R8G8B8A8_UNORM;
        if (!target(ga, RW, RH, c8, err) || !target(gn, RW, RH, hd, err) || !target(ge, RW, RH, hd, err) || !target(ao0, RW, RH, DXGI_FORMAT_R8_UNORM, err) || !target(ao1, RW, RH, DXGI_FORMAT_R8_UNORM, err) ||
            !target(hdr0, RW, RH, hd, err, 7) || !target(hdr1, RW, RH, DXGI_FORMAT_R11G11B10_FLOAT, err) || !target(ldr, W, H, c8, err) || !target(fin, W, H, c8, err)) return false;
        for (int i = 0; i < 6; i++) if (!target(bloom[i], std::max(1, RW >> (i + 1)), std::max(1, RH >> (i + 1)), DXGI_FORMAT_R11G11B10_FLOAT, err)) return false;
        ComPtr<ID3D11Texture2D> t;
        CD3D11_TEXTURE2D_DESC td(DXGI_FORMAT_R32_TYPELESS, RW, RH, 1, 1, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE);
        HR(dev->CreateTexture2D(&td, nullptr, &t));
        CD3D11_DEPTH_STENCIL_VIEW_DESC dv(D3D11_DSV_DIMENSION_TEXTURE2D, DXGI_FORMAT_D32_FLOAT);
        HR(dev->CreateDepthStencilView(t.Get(), &dv, dsv.ReleaseAndGetAddressOf()));
        dv.Flags = D3D11_DSV_READ_ONLY_DEPTH;
        HR(dev->CreateDepthStencilView(t.Get(), &dv, dsvRead.ReleaseAndGetAddressOf()));
        CD3D11_SHADER_RESOURCE_VIEW_DESC sv(D3D11_SRV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R32_FLOAT);
        HR(dev->CreateShaderResourceView(t.Get(), &sv, depthS.ReleaseAndGetAddressOf()));
        return true;
    }
    void blit(ID3D11RenderTargetView* to, int w, int h, float progress, float bright) {
        bindCommon();
        f.progress = progress; f.slice = bright;
        upload(cb.Get(), &f, sizeof f);
        ctx->OMSetDepthStencilState(dsOff.Get(), 0);
        ctx->OMSetRenderTargets(1, &to, nullptr);
        view(w, h);
        ctx->VSSetShader(vsFull.Get(), nullptr, 0);
        ctx->PSSetShader(psBlit.Get(), nullptr, 0);
        ctx->PSSetShaderResources(7, 1, fin.s.GetAddressOf());
        ctx->Draw(3, 0);
    }
    void panel(ID3D11ShaderResourceView* s, float x, float y, float w, float h) {
        D3D11_VIEWPORT v{x, y, w, h, 0, 1};
        ctx->RSSetViewports(1, &v);
        ctx->OMSetBlendState(over.Get(), nullptr, ~0u);
        ctx->PSSetShader(psHud.Get(), nullptr, 0);
        ctx->PSSetShaderResources(7, 1, &s);
        ctx->Draw(3, 0);
        ctx->OMSetBlendState(nullptr, nullptr, ~0u);
    }
};

Scene::Scene() : impl(std::make_unique<Impl>()) {}
Scene::~Scene() = default;
bool Scene::init(ID3D11Device* d, ID3D11DeviceContext* c, int shadow, std::wstring& err) { impl->dev = d; impl->ctx = c; return impl->init(shadow, err); }
bool Scene::resize(int w, int h, float s, float aspect, std::wstring& err) { return impl->resize(w, h, s, aspect, err); }
void Scene::begin(Shot s, const SceneLoad& l) { impl->begin(s, l); }
void Scene::simulate(float t, float dt) { impl->simulate(t, dt); }
void Scene::render() { impl->render(); }
ID3D11ShaderResourceView* Scene::output() const { return impl->fin.s.Get(); }
void Scene::blit(ID3D11RenderTargetView* t, int w, int h, float p, float b) { impl->blit(t, w, h, p, b); }
void Scene::panel(ID3D11ShaderResourceView* s, float x, float y, float w, float h) { impl->panel(s, x, y, w, h); }
float Scene::clearance() const { return impl->clearance(); }
int Scene::drawCalls() const { return impl->calls; }

}  // namespace vf
