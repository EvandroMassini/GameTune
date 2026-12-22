#pragma once
#include <directxmath.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

// Pessoas vistas de perto no passeio: malha contínua, dobrada nas articulações pela placa de vídeo.
// Medidas em metros, com a origem no quadril e a frente em +z.
namespace vf::people {
using namespace DirectX;

enum Bone { ROOT, BODY, HEADB, UARM_B, LARM_B = 5, THIGH_B = 7, SHIN_B = 9, FOOT_B = 11, TOE_B = 13, BONES = 15 };  // esquerdo e, em seguida, direito
enum Mat : uint32_t { COAT, PANTS, SKIN, HAIR, LEATHER, ACCENT, METAL, SOLE, LENS, MASK, LINING, GLOW };  // mesmos números de people.hlsl
constexpr int BODY_KINDS = 6, HEAD_KINDS = 10;
struct Vtx { XMFLOAT3 p, n; uint32_t m; };  // m: material, dois ossos e o peso do segundo
struct Bind { int a = BODY, b = BODY; float w = 0; };

inline float sat(float v) { return std::clamp(v, 0.f, 1.f); }
inline float smooth(float a, float b, float v) { v = sat((v - a) / (b - a)); return v * v * (3 - 2 * v); }
inline float spow(float v, float e) { return copysignf(powf(std::fabs(v), e), v); }
inline float bell(float v, float s) { return expf(-v * v / (2 * s * s)); }

struct Mesh {
    std::vector<Vtx> v;
    std::vector<uint32_t> ix;
    float detail = 1;  // fração das divisões em cada direção

    // Superfície fechada em u, com normais tiradas da própria malha.
    void surface(int nu, int nv, uint32_t mat, const std::function<XMFLOAT3(float, float)>& f, const std::function<Bind(XMFLOAT3)>& bind) {
        nu = std::max(5, (int)(nu * detail + .5f));
        nv = std::max(4, (int)(nv * detail + .5f));
        const uint32_t base = (uint32_t)v.size(), w = nu + 1;
        std::vector<XMVECTOR> p(size_t(w) * (nv + 1)), mid(nv + 1, XMVectorZero());
        for (int j = 0; j <= nv; j++)
            for (int i = 0; i <= nu; i++) {
                XMFLOAT3 q = f((float)(i % nu) / nu, (float)j / nv);
                p[j * w + i] = XMLoadFloat3(&q);
                if (i < nu) mid[j] += p[j * w + i] / (float)nu;
            }
        for (int j = 0; j <= nv; j++)
            for (int i = 0; i <= nu; i++) {
                const int a = std::max(0, j - 1), b = std::min(nv, j + 1);
                XMVECTOR du = p[j * w + (i + 1) % nu] - p[j * w + (i + nu - 1) % nu], dv = p[b * w + i] - p[a * w + i], n = XMVector3Cross(du, dv), out = p[j * w + i] - mid[j];
                if (XMVectorGetX(XMVector3LengthSq(du)) < 1e-10f) n = out = j < nv / 2 ? mid[0] - mid[nv / 2] : mid[nv] - mid[nv / 2];  // ponta
                if (XMVectorGetX(XMVector3Dot(n, out)) < 0) n = -n;
                Vtx q;
                XMStoreFloat3(&q.p, p[j * w + i]);
                XMStoreFloat3(&q.n, XMVector3Normalize(n));
                Bind k = bind(q.p);
                q.m = mat | k.a << 8 | k.b << 12 | (uint32_t)(sat(k.w) * 255 + .5f) << 16;
                v.push_back(q);
                if (i < nu && j < nv) { uint32_t c = base + j * w + i; for (uint32_t t : {c, c + 1, c + w, c + 1, c + w + 1, c + w}) ix.push_back(t); }
            }
    }
    // Seções empilhadas, com transição suave entre elas. rf e rb: raio à frente e atrás; e: 2 é elipse, mais que isso é mais reto.
    struct Ring { float y, x, z, rx, rf, rb, e = 2, fold = 0; };
    void tube(const std::vector<Ring>& r, int seg, int sub, uint32_t mat, const std::function<Bind(XMFLOAT3)>& bind, bool alongZ = false) {
        const int n = (int)r.size();
        auto at = [&](float t) {
            t *= n - 1;
            const int i = std::min(n - 2, (int)t);
            const float u = t - i;
            const Ring &a = r[std::max(0, i - 1)], &b = r[i], &c = r[i + 1], &d = r[std::min(n - 1, i + 2)];
            Ring o;
            for (auto m : {&Ring::y, &Ring::x, &Ring::z, &Ring::rx, &Ring::rf, &Ring::rb, &Ring::e, &Ring::fold}) {
                // Tangentes limitadas: a curva não passa do valor das seções.
                auto slope = [](float l, float m2, float h) { float p = m2 - l, q = h - m2; return p * q <= 0 ? 0.f : 2 * p * q / (p + q); };
                const float s0 = i ? slope(a.*m, b.*m, c.*m) : c.*m - b.*m, s1 = i < n - 2 ? slope(b.*m, c.*m, d.*m) : c.*m - b.*m, u2 = u * u, u3 = u2 * u;
                o.*m = (2 * u3 - 3 * u2 + 1) * (b.*m) + (u3 - 2 * u2 + u) * s0 + (3 * u2 - 2 * u3) * (c.*m) + (u3 - u2) * s1;
            }
            return o;
        };
        surface(seg, (n - 1) * sub, mat, [&](float a, float t) {
            Ring q = at(t);
            const float ang = a * XM_2PI, c = cosf(ang), s = sinf(ang), k = 1 + q.fold * (sinf(ang * 7 + 1) + .6f * sinf(ang * 11 + 2.3f));
            const float u = q.rx * spow(c, 2 / q.e) * k, w = (s > 0 ? q.rf : q.rb) * spow(s, 2 / q.e) * k;
            return alongZ ? XMFLOAT3{q.x + u, q.z + w, q.y} : XMFLOAT3{q.x + u, q.y, q.z + w};
        }, bind);
    }
    void ball(XMFLOAT3 c, XMFLOAT3 r, int seg, uint32_t mat, const std::function<Bind(XMFLOAT3)>& bind) {
        surface(seg, seg / 2, mat, [&](float a, float t) { float s = sinf(t * XM_PI); return XMFLOAT3{c.x + r.x * s * cosf(a * XM_2PI), c.y - r.y * cosf(t * XM_PI), c.z + r.z * s * sinf(a * XM_2PI)}; }, bind);
    }
    // Cordão por uma sequência de pontos: alças, cachecol, dedos, hastes. "flat" achata na direção "up".
    void hose(const std::vector<XMFLOAT3>& pt, const std::vector<float>& rad, float flat, XMFLOAT3 up, int seg, uint32_t mat, const std::function<Bind(XMFLOAT3)>& bind) {
        const int n = (int)pt.size(), sub = n > 2 ? 5 : 2, nv = (n - 1) * sub;
        auto pos = [&](float t) {
            t = std::clamp(t, 0.f, 1.f) * (n - 1);
            const int i = std::min(n - 2, (int)t);
            return XMVectorCatmullRom(XMLoadFloat3(&pt[std::max(0, i - 1)]), XMLoadFloat3(&pt[i]), XMLoadFloat3(&pt[i + 1]), XMLoadFloat3(&pt[std::min(n - 1, i + 2)]), t - i);
        };
        surface(seg, nv + 2, mat, [&](float a, float t) {
            float q = std::clamp((t * (nv + 2) - 1) / nv, 0.f, 1.f), k = q * (n - 1);
            const int i = std::min(n - 2, (int)k);
            const float r = t <= 0 || t >= 1 ? 0 : rad[i] + (rad[i + 1] - rad[i]) * (k - i);
            XMVECTOR T = XMVector3Normalize(pos(q + .02f) - pos(q - .02f)), X = XMVector3Normalize(XMVector3Cross(XMLoadFloat3(&up), T)), Y = XMVector3Cross(T, X), P = pos(q) + X * (cosf(a * XM_2PI) * r) + Y * (sinf(a * XM_2PI) * r * flat);
            XMFLOAT3 o;
            XMStoreFloat3(&o, P);
            return o;
        }, bind);
    }
};

constexpr float kHip = .092f, kHipY = -.04f, kKnee = -.45f, kAnkle = -.86f, kSole = -.945f, kBall = .105f, kShoulder = .198f, kShoulderY = .40f, kElbow = .15f, kNeck = .53f, kFace = .665f;

// ---------- corpos ----------
// 0: sobretudo e cachecol. 1: jaqueta, jeans e mochila. 2: casaco acinturado. 3: casaco acolchoado curto.
// 4: parca longa, calça cargo e botas. 5: jaqueta curta com tiras e filete de luz, calça cargo e botas.
inline Mesh bodyMesh(int kind, float detail) {
    Mesh m;
    m.detail = detail;
    using R = Mesh::Ring;
    const bool woman = kind == 2, coat = kind == 0 || kind == 2, parka = kind == 4, cargo = kind >= 4, puffer = kind == 3;
    const float g = woman ? .91f : 1, hip = woman ? 1.05f : 1;  // largura dos ombros e do quadril
    auto rigid = [](int b) { return [b](XMFLOAT3) { return Bind{b, b, 0}; }; };
    // Tronco. A barra do casaco acompanha cada coxa.
    auto torso = [](XMFLOAT3 p) { float k = smooth(.03f, -.17f, p.y) * smooth(0, .050f, std::fabs(p.x)); return Bind{BODY, THIGH_B + (p.x > 0), k}; };
    std::vector<R> t;
    if (coat) {
        const float f = woman ? 1.10f : 1;
        t = {{-.455f, 0, -.004f, .200f * f, .146f * f, .152f * f, 2.2f, 0}, {-.475f, 0, -.004f, .222f * f, .164f * f, .170f * f, 2.2f, .045f}, {-.30f, 0, -.006f, .206f * f, .152f * f, .164f * f, 2.2f, .032f}, {-.12f, 0, -.008f, .188f * hip, .130f, .150f, 2.2f, .012f}};
    } else if (parka) t = {{-.285f, 0, -.006f, .190f, .140f, .150f, 2.3f, 0}, {-.305f, 0, -.006f, .212f, .158f, .168f, 2.3f, .026f}, {-.20f, 0, -.008f, .206f, .150f, .164f, 2.3f, .020f}, {-.08f, 0, -.008f, .194f, .138f, .152f, 2.3f, .012f}};
    else {
        const float y = kind == 5 ? .045f : 0;
        t = {{-.105f + y, 0, -.006f, .160f, .110f, .126f, 2.3f, 0}, {-.125f + y, 0, -.006f, .176f, .124f, .140f, 2.3f, .010f}, {-.09f + y, 0, -.006f, .186f, .134f, .148f, 2.3f, .018f}, {-.045f + y, 0, -.004f, .184f, .132f, .140f, 2.3f, .018f}};
    }
    const float waist = woman ? .142f : puffer ? .178f : parka ? .180f : .164f, puff = puffer ? .012f : parka ? .008f : 0;
    // Costas com a curva natural: lombar para dentro, alto das costas para trás.
    for (R r : {R{.055f, 0, .002f, waist, .112f + puff, .108f + puff, 2.2f, parka ? .016f : .010f}, R{.17f, 0, -.004f, .170f * g + puff, .124f + puff, .116f + puff, 2.3f, .010f}, R{.28f, 0, -.012f, .186f * g + puff, .132f + puff, .120f + puff, 2.4f, .005f},
                R{.36f, 0, -.020f, .184f * g + puff, .118f + puff, .112f + puff, 2.3f, .002f}, R{.42f, 0, -.024f, .156f * g + puff, .090f + puff, .094f + puff, 2.1f, 0}, R{.462f, 0, -.022f, .110f * g, .068f, .078f, 2.0f, 0}, R{.495f, 0, -.014f, .068f, .056f, .062f, 2, 0}, R{.50f, 0, -.012f, .040f, .035f, .040f, 2, 0}}) t.push_back(r);
    if (woman) t[t.size() - 6].rf += .014f;
    m.tube(t, 60, 5, COAT, torso);
    // Ponto na superfície do tronco: 0 grau à direita, 90 à frente.
    auto on = [&](float deg, float y, float off) {
        size_t i = 1;
        while (i + 2 < t.size() && y > t[i + 1].y) i++;
        const R &a = t[i], &b = t[i + 1];
        const float k = sat((y - a.y) / (b.y - a.y)), an = deg / 57.29578f, c = cosf(an), s = sinf(an), rx = a.rx + (b.rx - a.rx) * k + off, rz = (s > 0 ? a.rf + (b.rf - a.rf) * k : a.rb + (b.rb - a.rb) * k) + off, e = 2 / (a.e + (b.e - a.e) * k);
        return XMFLOAT3{rx * spow(c, e), y, a.z + (b.z - a.z) * k + rz * spow(s, e)};
    };
    const float hem = t[1].y + .01f;
    std::vector<XMFLOAT3> edge;
    for (float y = hem; y < .44f; y += .045f) { XMFLOAT3 p = on(90, y, -.003f); edge.push_back({.022f, p.y, p.z}); }
    m.hose(edge, std::vector<float>(edge.size(), .019f), .30f, {0, 0, 1}, 10, COAT, torso);
    if (coat) for (float y = -.14f; y < .36f; y += .10f) { XMFLOAT3 p = on(90, y, .003f); m.ball({.022f, y, p.z}, {.0095f, .0095f, .004f}, 10, LEATHER, torso); }
    else m.hose({{.022f, hem + .01f, on(90, hem + .01f, .004f).z}, {.022f, .15f, on(90, .15f, .004f).z}, {.022f, .30f, on(90, .30f, .004f).z}, {.022f, .41f, on(90, .41f, .004f).z}}, {.0032f, .0032f, .0032f, .0032f}, .6f, {0, 0, 1}, 6, METAL, torso);  // zíper
    // Gola: alta nas jaquetas, dobrada nos casacos.
    m.surface(40, 14, COAT, [&](float a, float t2) {
        const float ang = a * XM_2PI, s = sinf(ang), h = coat ? .070f : .078f, lift = h * (s > .55f ? 1 - (s - .55f) / .45f * (coat ? .55f : .25f) : 1), fold = t2 > .5f ? (t2 - .5f) * 2 : 0, rise = t2 > .5f ? 1 : t2 * 2, wide = coat ? .017f : .007f, drop = coat ? .62f : .10f;
        return XMFLOAT3{(.074f + .009f * rise + wide * fold) * cosf(ang), .462f + lift * rise - lift * drop * fold, -.014f + (.067f + .009f * rise + wide * fold) * s};
    }, rigid(BODY));
    if (kind == 0) {  // cachecol com uma ponta solta
        std::vector<XMFLOAT3> c;
        for (int i = 0; i <= 16; i++) { float a = i / 16.f * XM_2PI * 1.12f + 1.2f; c.push_back({.082f * cosf(a), .508f + .012f * sinf(a * 1.7f) + i * .0012f, -.010f + .076f * sinf(a)}); }
        m.hose(c, std::vector<float>(c.size(), .027f), .8f, {0, 1, 0}, 14, ACCENT, rigid(BODY));
        m.hose({{.045f, .495f, .074f}, on(66, .42f, .014f), on(66, .33f, .012f), on(67, .20f, .011f)}, {.022f, .030f, .033f, .035f}, .25f, {0, 0, 1}, 12, ACCENT, rigid(BODY));
    }
    auto around = [&](float y, float off, float r, float flat, uint32_t mat) {  // faixa em volta do tronco
        std::vector<XMFLOAT3> c;
        for (int i = 0; i <= 28; i++) c.push_back(on(i / 28.f * 360, y, off));
        m.hose(c, std::vector<float>(c.size(), r), flat, {0, 1, 0}, 8, mat, rigid(BODY));
    };
    if (woman) {
        around(.055f, .001f, .006f, 3.f, LEATHER);
        m.tube({{.034f, 0, .117f, .004f, .002f, .002f, 5}, {.036f, 0, .117f, .023f, .005f, .004f, 5}, {.076f, 0, .117f, .023f, .005f, .004f, 5}, {.078f, 0, .117f, .004f, .002f, .002f, 5}}, 16, 2, METAL, rigid(BODY));
    }
    auto strap = [&](std::vector<XMFLOAT3> p, float r, uint32_t mat) { m.hose(p, std::vector<float>(p.size(), r), .22f, {0, 0, 1}, 10, mat, rigid(BODY)); };
    if (kind == 1) {
        m.tube({{.055f, 0, -.168f, .06f, .03f, .03f, 3}, {.06f, 0, -.173f, .115f, .055f, .062f, 3.4f}, {.10f, 0, -.178f, .130f, .060f, .078f, 3.4f}, {.24f, 0, -.184f, .132f, .060f, .074f, 3.2f}, {.36f, 0, -.180f, .122f, .055f, .058f, 3}, {.42f, 0, -.172f, .090f, .045f, .040f, 2.6f}, {.435f, 0, -.167f, .03f, .02f, .015f}}, 40, 4, LEATHER, rigid(BODY));
        m.tube({{.085f, 0, -.250f, .03f, .010f, .010f, 3}, {.09f, 0, -.250f, .088f, .016f, .022f, 3}, {.20f, 0, -.252f, .092f, .016f, .022f, 3}, {.215f, 0, -.247f, .03f, .010f, .010f, 3}}, 28, 3, LEATHER, rigid(BODY));
        m.hose({{-.07f, .245f, -.262f}, {0, .245f, -.266f}, {.07f, .245f, -.262f}}, {.004f, .004f, .004f}, 1, {0, 1, 0}, 6, GLOW, rigid(BODY));
        for (float d : {-1.f, 1.f}) strap({{d * .092f, .39f, -.128f}, {d * .098f, .446f, -.045f}, {d * .100f, .425f, .045f}, on(90 - d * 36, .33f, .006f), on(90 - d * 44, .20f, .006f), on(90 - d * 78, .11f, .005f), {d * .150f, .10f, -.110f}}, .020f, LEATHER);
    }
    if (kind == 5) {
        for (float d : {-1.f, 1.f}) strap({{d * .095f, .35f, -.138f}, {d * .100f, .442f, -.050f}, {d * .100f, .422f, .042f}, on(90 - d * 30, .32f, .006f), on(90 - d * 22, .20f, .006f), on(90 - d * 48, .10f, .006f)}, .013f, LEATHER);
        around(.235f, .006f, .0045f, 2.6f, LEATHER);
        for (float d : {-1.f, 1.f}) m.ball(on(90 - d * 26, .235f, .010f), {.016f, .013f, .006f}, 12, METAL, rigid(BODY));
        around(.012f, .003f, .0050f, 3.2f, LEATHER);
    }
    if (parka) {  // bolsa atravessada
        strap({on(262, .10f, .012f), on(300, .28f, .010f), {.095f, .438f, -.060f}, {.098f, .425f, .040f}, on(66, .30f, .009f), on(100, .16f, .009f), on(138, .04f, .012f), on(180, -.01f, .014f), on(232, .02f, .014f)}, .016f, LEATHER);
        m.tube({{-.065f, -.055f, -.195f, .04f, .014f, .014f, 4}, {-.06f, -.055f, -.195f, .100f, .032f, .034f, 4}, {.06f, -.055f, -.193f, .104f, .032f, .034f, 4}, {.10f, -.055f, -.188f, .098f, .026f, .030f, 4}, {.105f, -.055f, -.186f, .04f, .012f, .014f, 4}}, 26, 3, LEATHER, rigid(BODY));
    }
    for (int q = 0; q < 2; q++) {
        const float d = q ? 1.f : -1.f, th = puffer ? 1.16f : parka ? 1.10f : woman ? .90f : 1;
        // Manga: desce do pescoço em rampa, contorna o ombro e dobra no cotovelo.
        auto arm = [q](XMFLOAT3 p) { return p.y > .28f ? Bind{BODY, UARM_B + q, 1 - smooth(.355f, .455f, p.y)} : Bind{UARM_B + q, LARM_B + q, 1 - smooth(.090f, .210f, p.y)}; };
        const float sx = d * (kShoulder * g), w = parka || puffer ? .010f : .006f;
        m.tube({{.470f, sx - d * .108f, -.020f, .025f, .030f, .032f}, {.448f, sx - d * .074f, -.020f, .048f, .056f, .060f}, {.412f, sx - d * .042f, -.016f, .052f * th, .061f * th, .063f * th}, {.365f, sx - d * .018f, -.010f, .050f * th, .059f * th, .058f * th, 2, .004f}, {.30f, sx + d * .000f, -.004f, .046f * th, .054f * th, .054f * th, 2, w}, {.23f, sx + d * .008f, 0, .044f * th, .049f * th, .051f * th, 2, w * 1.6f},
                {.15f, sx + d * .012f, 0, .043f * th, .045f * th, .052f * th, 2, w * 2.8f}, {.05f, sx + d * .013f, .004f, .044f * th, .047f * th, .048f * th, 2, w * 2.2f}, {-.065f, sx + d * .014f, .008f, .038f * th, .041f * th, .041f * th, 2, w * 2.6f}, {-.084f, sx + d * .014f, .008f, .041f * th, .044f * th, .044f * th, 2, w}, {-.088f, sx + d * .014f, .008f, .028f, .031f, .031f}, {-.07f, sx + d * .014f, .008f, .02f, .02f, .02f}}, 32, 4, COAT, arm);
        if (kind == 5) m.hose({{sx + d * .046f, .335f, -.004f}, {sx + d * .053f, .28f, -.002f}, {sx + d * .054f, .22f, 0}}, {.0035f, .0035f, .0035f}, 1, {0, 0, 1}, 6, GLOW, rigid(UARM_B + q));
        // Mão relaxada; de luva nas roupas de tiras e na parca.
        const float hx = sx + d * .014f, hs = woman ? .88f : .96f;
        const uint32_t skin = cargo ? LEATHER : SKIN;
        auto hand = rigid(LARM_B + q);
        m.tube({{-.055f, hx, .008f, .018f, .024f, .024f}, {-.095f, hx, .008f, .0185f * hs, .025f * hs, .024f * hs}, {-.125f, hx, .010f, .0175f * hs, .036f * hs, .032f * hs, 2.4f}, {-.160f, hx - d * .002f, .010f, .0165f * hs, .041f * hs, .037f * hs, 2.6f}, {-.182f, hx - d * .004f, .009f, .0140f * hs, .038f * hs, .035f * hs, 2.6f}, {-.192f, hx - d * .005f, .009f, .006f, .028f * hs, .026f * hs, 2.4f}}, 22, 3, skin, hand);
        for (int i = 0; i < 4; i++) {  // dedos meio fechados, como em quem anda sem pensar nas mãos
            const float z = .009f + (.029f - i * .0195f) * hs, len = (i == 0 ? .066f : i == 1 ? .074f : i == 2 ? .068f : .052f) * hs, r = (i == 3 ? .0080f : .0092f) * hs, c = 1 + i * .12f;
            m.hose({{hx - d * .003f, -.175f, z}, {hx - d * .009f * c, -.182f - len * .40f, z + .001f}, {hx - d * .026f * c, -.182f - len * .68f, z + .001f}, {hx - d * .044f * c, -.182f - len * .74f, z}}, {r * 1.08f, r, r * .94f, r * .74f}, 1, {0, 0, 1}, 9, skin, hand);
        }
        m.hose({{hx - d * .004f, -.112f, .034f * hs}, {hx - d * .010f, -.142f, .053f * hs}, {hx - d * .020f, -.168f, .054f * hs}, {hx - d * .030f, -.186f, .046f * hs}}, {.0135f * hs, .0122f * hs, .0104f * hs, .0076f * hs}, 1, {0, 0, 1}, 9, skin, hand);
        // Calça: coxa cheia, panturrilha atrás, sobra de pano no joelho e na barra.
        auto leg = [q](XMFLOAT3 p) { return p.y > -.25f ? Bind{ROOT, THIGH_B + q, 1 - smooth(-.17f, .02f, p.y)} : Bind{THIGH_B + q, SHIN_B + q, 1 - smooth(-.530f, -.370f, p.y)}; };
        const float lg = woman ? .88f : cargo ? 1.10f : kind == 1 ? .97f : 1.03f, hx2 = d * kHip, f = cargo ? 1.6f : 1, end = cargo ? .86f : 1;
        std::vector<R> trousers{{.03f, d * .066f, -.006f, .05f, .05f, .05f}, {.02f, d * .078f, -.006f, .090f * hip, .096f, .108f, 2.1f}, {-.08f, d * .086f, -.010f, .090f * hip, .094f, .116f, 2.1f, .006f}, {-.20f, hx2, .002f, .081f * lg, .087f * lg, .090f * lg, 2, .008f * f}, {-.33f, hx2, .008f, .069f * lg, .073f * lg, .070f * lg, 2, .010f * f}, {-.42f, hx2, .010f, .061f * lg, .064f * lg, .058f * lg, 2, .018f * f}, {-.48f, hx2, .008f, .059f * lg, .060f * lg, .057f * lg, 2, .018f * f},
                                {-.58f, hx2, -.002f, .058f * lg, .052f * lg, .068f * lg, 2, .014f * f}, {-.70f, hx2, -.002f, .050f * lg, .046f * lg, .057f * lg, 2, .018f * f}, {-.79f, hx2, 0, .049f * lg * end, .047f * lg * end, .052f * lg * end, 2, .034f}, {-.85f, hx2, .003f, .053f * lg * end, .055f * lg * end, .054f * lg * end, 2, .040f}, {-.876f, hx2, .004f, .052f * lg * end, .057f * lg * end, .053f * lg * end, 2, .022f}, {-.878f, hx2, .004f, .036f, .040f, .036f}};
        if (coat) {  // sob a saia do casaco, a coxa fica mais fina para não atravessar o pano
            trousers.erase(trousers.begin(), trousers.begin() + 4);
            for (int i = 0; i < 3; i++) { R& r = trousers[i]; const float thin = .80f + .06f * i; r.rx *= thin; r.rf *= thin; r.rb *= thin; }
        }
        else if (parka) trousers.erase(trousers.begin(), trousers.begin() + 3);
        m.tube(trousers, 32, 4, PANTS, leg);
        if (cargo) m.tube({{-.335f, hx2 + d * .066f, .000f, .010f, .040f, .040f, 5}, {-.330f, hx2 + d * .066f, .000f, .022f, .058f, .058f, 5}, {-.235f, hx2 + d * .076f, .000f, .022f, .060f, .060f, 5}, {-.205f, hx2 + d * .080f, .000f, .024f, .061f, .061f, 5}, {-.200f, hx2 + d * .080f, .000f, .012f, .050f, .050f, 5}}, 20, 3, PANTS, rigid(THIGH_B + q));
        // Sapato e sola, ao longo do pé. A frente dobra com os dedos.
        auto foot = [q](XMFLOAT3 p) { return Bind{FOOT_B + q, TOE_B + q, smooth(kBall - .030f, kBall + .022f, p.z)}; };
        const float s = woman ? .92f : 1, y0 = kSole + .016f, b = cargo ? 1.10f : 1;
        auto shoe = [&](float z, float wide, float top) { return R{z * s, hx2, y0 + .010f, wide * s * b, top, .012f, 2.3f}; };
        m.tube({shoe(-.080f, .012f, .030f), shoe(-.070f, .032f, .066f), shoe(-.040f, .038f, .092f), shoe(.005f, .039f, .094f), shoe(.050f, .042f, .070f), shoe(.090f, .046f, .052f), shoe(.120f, .046f, .045f), shoe(.150f, .042f, .038f), shoe(.178f, .029f, .026f), shoe(.190f, .008f, .008f)}, 28, 4, LEATHER, foot, true);
        auto sole = [&](float z, float wide) { return R{z * s, hx2, kSole + .010f, wide * s * b, .011f, .010f, 4}; };
        m.tube({sole(-.086f, .008f), sole(-.080f, .031f), sole(-.040f, .041f), sole(.030f, .040f), sole(.080f, .047f), sole(.115f, .050f), sole(.150f, .046f), sole(.186f, .028f), sole(.197f, .006f)}, 22, 4, SOLE, foot, true);
        for (int i = 0; i < 4; i++) { float z = (.030f + i * .018f) * s, y = y0 + .010f + .086f - i * .0085f; m.hose({{hx2 - .020f, y - .006f, z}, {hx2, y + .001f, z}, {hx2 + .020f, y - .006f, z}}, {.0028f, .0028f, .0028f}, 1, {0, 0, 1}, 6, SOLE, foot); }
        if (cargo) m.tube({{-.905f, hx2, -.010f, .038f, .046f, .044f}, {-.875f, hx2, -.006f, .046f, .054f, .050f}, {-.81f, hx2, -.002f, .050f, .053f, .056f}, {-.745f, hx2, -.004f, .053f, .053f, .060f}, {-.725f, hx2, -.004f, .056f, .056f, .062f}, {-.722f, hx2, -.004f, .046f, .046f, .050f}}, 26, 4, LEATHER, [q](XMFLOAT3 p) { return Bind{SHIN_B + q, FOOT_B + q, 1 - smooth(-.885f, -.815f, p.y)}; });
    }
    if (!coat) m.tube({{-.13f, 0, -.006f, .05f, .05f, .05f}, {-.12f, 0, -.006f, .15f, .090f, .104f, 2.2f}, {-.02f, 0, -.004f, .160f, .104f, .114f, 2.2f}, {.06f, 0, 0, .150f, .10f, .10f, 2.2f}}, 32, 2, PANTS, rigid(ROOT));
    return m;
}

// ---------- cabeças ----------
// 0: capuz e máscara. 1: capuz, visor e respirador. 2: boné e máscara. 3: óculos e máscara. 4: cabelo longo e máscara.
// 5: gorro e óculos de proteção. 6: capacete. 7: coque, visor e máscara. 8 e 9: rosto descoberto, cabelo curto e longo.
inline Mesh headMesh(int kind, float detail) {
    Mesh m;
    m.detail = detail;
    using R = Mesh::Ring;
    const bool woman = kind == 4 || kind == 7 || kind == 9, hood = kind < 2, helmet = kind == 6;
    auto rigid = [](int b) { return [b](XMFLOAT3) { return Bind{b, b, 0}; }; };
    const auto head = rigid(HEADB);
    auto neck = [](XMFLOAT3 p) { return Bind{BODY, HEADB, smooth(.49f, .575f, p.y)}; };
    const float g = woman ? .91f : 1;
    m.tube({{.46f, 0, -.014f, .060f, .052f, .056f}, {.50f, 0, -.012f, .058f * g, .054f, .056f}, {.55f, 0, -.008f, .055f * g, .051f, .055f}, {.60f, 0, -.004f, .055f * g, .048f, .060f}, {.63f, 0, -.004f, .042f, .040f, .050f}}, 28, 4, SKIN, neck);
    // Cabeça: uma esfera esculpida. y e z são relativos ao centro; sem "fine", fica só o volume, base das máscaras.
    auto skull = [&](float x, float y, float z, bool fine = true) {
        const float jaw = smooth(.05f, -1, y), side = 1 - (woman ? .34f : .27f) * jaw;
        XMFLOAT3 p{x * .0745f * side * (1 + .03f * bell(y - .25f, .3f)), y * (y < 0 ? .118f : .114f), z * (z > 0 ? .092f - .006f * jaw : .102f - .030f * jaw)};
        if (z > 0) {
            p.z += .006f * bell(p.x, .034f) * bell(p.y + .02f, .055f) * z;
            const float ax = std::fabs(p.x), f = smooth(.15f, .6f, z);
            float o = (woman ? .0050f : .0080f) * bell(p.x, .015f) * bell(p.y + .090f, .011f);               // queixo
            if (fine) {
                o += (woman ? .0015f : .0045f) * bell(ax - .024f, .017f) * bell(p.y - .024f, .007f);             // sobrancelha
                o -= .0085f * bell(ax - .031f, .013f) * bell(p.y - .006f, .010f);                                // órbita
                o += .0040f * bell(ax - .031f, .0095f) * bell(p.y - .005f, .0062f);                             // pálpebra
                const float up = smooth(.016f, -.028f, p.y) * smooth(-.040f, -.031f, p.y);
                o += (.0045f + (woman ? .0085f : .0110f) * up) * bell(p.x, .0058f + .0030f * up) * smooth(.024f, .006f, p.y) * smooth(-.042f, -.033f, p.y);  // nariz
                o += .0045f * bell(ax - .0105f, .0042f) * bell(p.y + .0300f, .0050f);                           // narinas
                o += .0040f * bell(ax - .045f, .014f) * bell(p.y + .016f, .013f);                               // maçãs do rosto
                const float lip = bell(p.x, .0155f);
                o += .0062f * lip * bell(p.y + .0530f, .0040f) + .0068f * lip * bell(p.y + .0625f, .0045f);   // lábios
                o -= .0030f * bell(p.x, .017f) * bell(p.y + .0575f, .0016f) + .0030f * bell(p.x, .012f) * bell(p.y + .0725f, .0040f);
            }
            p.z += o * f;
        }
        return p;
    };
    auto dir = [](float a, float t2) { const float th = t2 * XM_PI, an = a * XM_2PI; return XMFLOAT3{sinf(th) * cosf(an), -cosf(th), sinf(th) * sinf(an)}; };
    // Mais malha na frente do rosto, onde estão os detalhes.
    if (!helmet) m.surface(88, 80, SKIN, [&](float a, float t2) { XMFLOAT3 d = dir(a - .085f * sinf((a - .25f) * XM_2PI), t2), p = skull(d.x, d.y, d.z); return XMFLOAT3{p.x, kFace + p.y, .008f + p.z}; }, head);
    // Peça que veste o rosto entre duas alturas, até o ângulo "wide" de cada lado.
    auto wrap = [&](float wide, uint32_t mat, const std::function<float(float)>& top, const std::function<float(float)>& bottom, const std::function<float(float, float)>& off, float inner) {
        m.surface(64, 14, mat, [&](float a, float t2) {
            const bool out = a < .5f;
            const float az = out ? wide * (a * 4 - 1) : wide * (3 - a * 4), y = bottom(az) + (top(az) - bottom(az)) * t2, yn = std::clamp(y / (y < 0 ? .118f : .114f), -.995f, .995f), c = sqrtf(1 - yn * yn), rim = powf(1 - powf(std::fabs(t2 * 2 - 1), 7), .5f) * powf(1 - powf(std::fabs(az / wide), 12), .5f);
            XMFLOAT3 p = skull(sinf(az) * c, yn, cosf(az) * c, false);
            const float o = out ? inner + (off(az, y) - inner) * rim : inner;
            return XMFLOAT3{p.x + sinf(az) * o, kFace + p.y, .008f + p.z + cosf(az) * o};
        }, head);
    };
    const bool mask = kind != 6 && kind < 8;
    if (mask) {
        wrap(1.28f, MASK, [](float a) { return -.006f - .014f * smooth(.25f, 1, std::fabs(a)) + .007f * bell(a, .16f); }, [](float a) { return -.113f + .050f * smooth(.45f, 1.28f, std::fabs(a)); },
             [](float a, float y) { return .0075f + .0135f * bell(a, .20f) * smooth(.012f, -.030f, y) * smooth(-.100f, -.040f, y); }, -.004f);
        for (float d : {-1.f, 1.f}) for (float y : {-.022f, -.062f}) if (!hood) m.hose({{d * .066f, kFace + y, .034f}, {d * .0765f, kFace + y * .6f, .012f}, {d * .0790f, kFace + (y < -.04f ? -.026f : .012f), -.010f}}, {.0018f, .0018f, .0018f}, 1, {0, 1, 0}, 6, MASK, head);
    }
    if (kind == 1) for (float d : {-1.f, 1.f}) {  // filtros do respirador
        auto side = [d](XMFLOAT3 p) { (void)p; return Bind{HEADB, HEADB, 0}; };
        m.hose({{d * .034f, kFace - .062f, .080f}, {d * .046f, kFace - .066f, .096f}, {d * .054f, kFace - .069f, .107f}}, {.021f, .023f, .022f}, 1, {0, 1, 0}, 18, LEATHER, side);
        m.hose({{d * .0535f, kFace - .069f, .106f}, {d * .056f, kFace - .070f, .110f}}, {.015f, .014f}, 1, {0, 1, 0}, 16, METAL, side);
    }
    if (kind == 1 || kind == 7) {  // visor inteiriço
        wrap(1.42f, LENS, [](float) { return .034f; }, [](float a) { return -.013f + .012f * bell(a, .15f); }, [](float a, float) { return .017f + .004f * bell(a, .5f); }, .004f);
        wrap(1.46f, LEATHER, [](float) { return .040f; }, [](float) { return .033f; }, [](float, float) { return .021f; }, .003f);
    }
    if (kind == 5) {  // óculos de proteção com tira
        wrap(.92f, LEATHER, [](float) { return .037f; }, [](float a) { return -.021f + .014f * bell(a, .14f); }, [](float, float) { return .019f; }, -.002f);
        wrap(.80f, LENS, [](float) { return .030f; }, [](float a) { return -.013f + .014f * bell(a, .17f); }, [](float, float) { return .0225f; }, .010f);
        std::vector<XMFLOAT3> c;
        for (int i = 0; i <= 20; i++) { float a = -.75f + i / 20.f * (XM_PI + 1.5f); c.push_back({.0855f * cosf(a), kFace + .010f + .010f * sat(sinf(a)), -.004f - .1140f * sinf(a) * (sinf(a) > 0 ? 1.f : .75f)}); }
        m.hose(c, std::vector<float>(c.size(), .0042f), 2.8f, {0, 1, 0}, 8, LEATHER, head);
    }
    if (kind == 3) {  // óculos de grau
        for (float d : {-1.f, 1.f}) {
            std::vector<XMFLOAT3> c;
            for (int i = 0; i <= 20; i++) { float a = i / 20.f * XM_2PI; c.push_back({d * (.0325f + .0215f * spow(cosf(a), .8f)), kFace + .006f + .0165f * spow(sinf(a), .8f), .1085f - .010f * sat((.0325f + .0215f * cosf(a) - .02f) / .035f)}); }
            m.hose(c, std::vector<float>(21, .0022f), 1, {0, 0, 1}, 6, LEATHER, head);
            m.hose({{d * .053f, kFace + .010f, .100f}, {d * .073f, kFace + .010f, .060f}, {d * .079f, kFace + .008f, .000f}}, {.0020f, .0020f, .0020f}, 1, {0, 1, 0}, 6, LEATHER, head);
        }
        m.hose({{-.011f, kFace + .010f, .1095f}, {0, kFace + .012f, .1115f}, {.011f, kFace + .010f, .1095f}}, {.0018f, .0018f, .0018f}, 1, {0, 1, 0}, 6, LEATHER, head);
    }
    if (!hood && !helmet) for (float d : {-1.f, 1.f}) {
        std::vector<XMFLOAT3> c;
        for (int i = 0; i <= 8; i++) { float a = -.9f + i / 8.f * 4.3f; c.push_back({d * (.0755f + .006f * sinf(i / 8.f * XM_PI)), kFace - .004f + .025f * sinf(a) * (sinf(a) < 0 ? .95f : 1.1f), -.004f - .013f * cosf(a)}); }
        m.hose(c, {.004f, .0044f, .0046f, .0046f, .0046f, .0044f, .0042f, .0046f, .0050f}, 1, {1, 0, 0}, 8, SKIN, head);
        m.ball({d * .0735f, kFace - .004f, -.004f}, {.005f, .024f, .012f}, 14, SKIN, head);
    }
    // Cabelo, gorro e boné: a mesma forma da cabeça, crescida acima de uma linha e recolhida abaixo dela.
    auto shell = [&](uint32_t mat, const std::function<float(XMFLOAT3)>& line, const std::function<float(XMFLOAT3, float)>& thick) {
        m.surface(84, 68, mat, [&](float a, float t2) {
            XMFLOAT3 d = dir(a, t2), p = skull(d.x, d.y, d.z > 0 ? d.z * .985f : d.z, false);
            const float e = line(d), k = smooth(e - .005f, e + .010f, p.y), o = -.007f + (thick(d, p.y - e) + .007f) * k;
            return XMFLOAT3{p.x + d.x * o, kFace + p.y + d.y * o, .008f + p.z + d.z * o};
        }, head);
    };
    if (!hood && !helmet) shell(HAIR, [&](XMFLOAT3 d) { return d.z > 0 ? .052f - .060f * smooth(.55f, .93f, std::fabs(d.x)) + .006f * sinf(d.x * 9 + kind) : -.008f - .058f * smooth(0, -.55f, d.z); },
                               [&](XMFLOAT3 d, float) { return (kind == 2 || kind == 5 ? .007f : kind == 3 ? .018f + .009f * smooth(.2f, .9f, d.y) * (.6f + .4f * sinf(d.x * 13 + d.z * 7)) : .013f) + .0016f * sinf(d.x * 34 + d.z * 9) + .0011f * sinf(d.x * 61 + kind); });
    if (kind == 5) shell(ACCENT, [](XMFLOAT3 d) { return .044f - .040f * smooth(.3f, -.5f, d.z); }, [](XMFLOAT3 d, float up) { return .0155f + .0060f * smooth(.034f, .028f, up) + .010f * smooth(.75f, 1, d.y); });
    if (kind == 2) {
        shell(PANTS, [](XMFLOAT3 d) { return .046f - .028f * smooth(.4f, -.7f, d.z); }, [](XMFLOAT3 d, float) { return .0115f + .004f * smooth(.3f, .8f, d.y); });
        const size_t from = m.v.size();
        m.tube({{.060f, 0, kFace + .050f, .070f, .004f, .004f, 2.4f}, {.085f, 0, kFace + .050f, .076f, .005f, .004f, 2.4f}, {.120f, 0, kFace + .045f, .070f, .004f, .004f, 2.4f}, {.150f, 0, kFace + .037f, .054f, .003f, .003f, 2.4f}, {.166f, 0, kFace + .032f, .028f, .002f, .002f, 2.2f}, {.169f, 0, kFace + .031f, .004f, .001f, .001f}}, 34, 4, PANTS, head, true);
        for (size_t i = from; i < m.v.size(); i++) m.v[i].p.y -= 2.6f * m.v[i].p.x * m.v[i].p.x;  // aba curvada
    }
    if (kind == 4 || kind == 9) {  // cabelo solto até os ombros, aberto na frente
        m.surface(64, 34, HAIR, [&](float a, float t2) {
            const float an = a * XM_2PI, c = cosf(an), s = sinf(an), y = .735f - .325f * t2, w = .083f + .014f * smooth(.35f, .9f, t2) - .040f * smooth(.93f, 1, t2), in = smooth(.0f, .08f, t2), strand = 1 + .035f * sinf(an * 13 + t2 * 5) + .022f * sinf(an * 23);
            const float zc = -.030f - .046f * smooth(.3f, .8f, t2) + (s > 0 ? .040f * s : .070f * s) * strand;
            return XMFLOAT3{w * c * strand * in, y, zc * in - .03f * (1 - in)};
        }, [](XMFLOAT3 p) { return Bind{BODY, HEADB, smooth(.42f, .56f, p.y)}; });
    }
    if (kind == 7) m.surface(36, 24, HAIR, [&](float a, float t2) { XMFLOAT3 d = dir(a, t2); float k = 1 + .05f * sinf(a * XM_2PI * 6 + t2 * 9); return XMFLOAT3{.036f * d.x * k, kFace + .075f + .034f * d.y * k, -.098f + .034f * d.z * k}; }, head);
    if (hood) {
        // Capuz: aba caída sobre a testa, volume atrás e pano que desce até os ombros.
        auto cloth = [](XMFLOAT3 p) { return Bind{BODY, HEADB, smooth(.480f, .600f, p.y)}; };
        auto lean = [&](size_t from) { for (size_t i = from; i < m.v.size(); i++) { XMFLOAT3& p = m.v[i].p; p.z += .20f * (p.y - kFace) * smooth(-.10f, .08f, p.z) - .02f * smooth(.56f, .48f, p.y); } };
        size_t from = m.v.size();
        const float c = kFace + .004f;
        m.tube({{.092f, 0, c, .066f, .112f, .124f, 2.1f}, {.104f, 0, c, .076f, .124f, .136f, 2.1f}, {.098f, 0, c, .086f, .133f, .148f, 2.1f, .004f}, {.050f, 0, c, .101f, .142f, .176f, 2.1f, .008f}, {-.005f, 0, c, .110f, .147f, .200f, 2.1f, .012f}, {-.060f, 0, c, .111f, .142f, .214f, 2.1f, .014f}, {-.108f, 0, c - .004f, .092f, .118f, .200f, 2.1f, .014f}, {-.140f, 0, c - .020f, .056f, .070f, .145f, 2, .008f}, {-.150f, 0, c - .035f, .008f, .010f, .030f}}, 56, 5, COAT, cloth, true);
        lean(from);
        from = m.v.size();
        m.tube({{.094f, 0, c, .067f, .113f, .125f, 2.1f}, {.050f, 0, c, .086f, .127f, .150f, 2.1f}, {-.020f, 0, c, .092f, .128f, .160f, 2.1f}}, 40, 3, LINING, cloth, true);
        lean(from);
        // Pano sobre o peito e os ombros, onde o capuz encontra o casaco.
        m.tube({{.425f, 0, -.018f, .128f, .098f, .104f, 2.1f, .012f}, {.440f, 0, -.018f, .126f, .098f, .106f, 2.1f, .016f}, {.480f, 0, -.014f, .104f, .090f, .098f, 2.1f, .018f}, {.520f, 0, -.008f, .092f, .086f, .096f, 2.1f, .012f}, {.550f, 0, -.004f, .086f, .078f, .094f, 2.1f, .006f}, {.552f, 0, -.004f, .070f, .062f, .080f}}, 48, 4, COAT, cloth);
        for (float d : {-1.f, 1.f}) m.hose({{d * .040f, .498f, .082f}, {d * .043f, .450f, .092f}, {d * .042f, .380f, .108f}, {d * .043f, .330f, .114f}}, {.0030f, .0030f, .0030f, .0042f}, 1, {0, 0, 1}, 6, SOLE, rigid(BODY));  // cordões
    }
    if (helmet) {
        auto egg = [](float az, float y, float o) { const float k = sqrtf(std::max(0.f, 1 - y * y)); return XMFLOAT3{(.110f + o) * k * sinf(az), kFace + .010f + (.134f + o) * y, -.004f + (.130f + o) * k * cosf(az)}; };
        m.surface(56, 40, ACCENT, [&](float a, float t2) { return egg(a * XM_2PI, -.90f + 1.90f * t2, t2 < .02f ? -.02f : 0); }, head);
        auto plate = [&](float wide, float lo, float hi, float o, uint32_t mat) {
            m.surface(56, 14, mat, [&](float a, float t2) { const float az = a < .5f ? wide * (a * 4 - 1) : wide * (3 - a * 4), rim = powf(1 - powf(std::fabs(t2 * 2 - 1), 8), .5f) * powf(1 - powf(std::fabs(az / wide), 14), .5f); return egg(az, lo + (hi - lo) * t2, a < .5f ? -.006f + (o + .006f) * rim : -.006f); }, head);
        };
        plate(1.25f, -.42f, .40f, .0045f, LENS);
        plate(.16f, .46f, .98f, .0040f, LEATHER);
        for (float d : {-1.f, 1.f}) m.hose({{d * .1115f, kFace - .010f, .030f}, {d * .1145f, kFace - .012f, -.010f}, {d * .1085f, kFace - .014f, -.050f}}, {.0035f, .0035f, .0035f}, 1, {0, 1, 0}, 6, GLOW, head);
    }
    return m;
}

// ---------- caminhada ----------
// Características fixas de cada pessoa: roupa, porte e jeito de andar.
struct Look {
    int body = 0, head = 0;
    float size = 1, girth = 1, chest = 1;               // altura, largura do corpo e profundidade do tronco
    float swing = 1, elbow = .25f, lean = .03f, sway = 1, nod = 0, toeOut = .10f, stride = 1;
    bool pockets = false;
};
inline Look lookOf(uint32_t id, bool umbrella, bool nearSide) {
    uint32_t h = id * 2654435761u ^ 0x9E3779B9u;
    auto f = [&] { h ^= h << 13; h ^= h >> 17; h ^= h << 5; return (h >> 8) / 16777216.f; };
    static constexpr int dry[] = {0, 1, 0, 1, 2, 5, 3, 0, 6, 1, 4, 2}, wet[] = {3, 4, 2, 7, 4, 5, 3, 2};
    Look o;
    const float pick = f(), wear = f();
    o.head = umbrella ? wet[(int)(pick * 8)] : dry[(int)(pick * 12)];
    if (!nearSide && f() < .3f) o.head = f() < .5f ? 8 : 9;  // rosto descoberto, só do outro lado da avenida
    const bool woman = o.head == 4 || o.head == 7 || o.head == 9 || (o.head < 2 && f() < .4f);
    static constexpr int hers[] = {2, 2, 3, 4, 5}, his[] = {0, 1, 3, 4, 5, 0};
    o.body = woman ? hers[(int)(wear * 5)] : his[(int)(wear * 6)];
    o.size = (woman ? .925f : .98f) + .08f * f();
    o.girth = (woman ? .90f : .96f) + .14f * f() * f();
    o.chest = o.girth * (.97f + .10f * f());
    o.swing = .65f + .6f * f(); o.elbow = .18f + .28f * f(); o.lean = .01f + .06f * f(); o.sway = (woman ? 1.15f : .85f) + .3f * f();
    o.nod = -.03f + .15f * f() * f(); o.toeOut = .04f + .14f * f(); o.stride = .95f + .10f * f();
    o.pockets = !umbrella && f() < .32f;
    return o;
}
// Comprimento de um ciclo (dois passos), em metros: cresce com a velocidade.
inline float strideOf(const Look& k, float speed) { return k.size * k.stride * std::min(.90f + .33f * speed, .25f + 1.6f * speed); }

// Um pé ao longo do ciclo, que começa no toque do calcanhar. Durante o apoio, o ponto de contato não sai do lugar.
struct Foot { float y, z, pitch, toe; };  // tornozelo, inclinação da planta e dobra dos dedos
constexpr float kFlat = .10f, kHeelOff = .36f, kToeOff = .62f, kAnkleUp = kAnkle - kSole;
inline Foot stance(float p, float stride) {
    const float big = std::min(1.f, stride / 1.35f);
    Foot f{kAnkleUp, stride * (.262f - p), 0, 0};
    if (p < kFlat) {  // gira sobre o calcanhar
        const float u = 1 - p / kFlat;
        f.pitch = .36f * big * u * (2 - u) * .5f + .18f * big * u;
        f.y = .07f * sinf(f.pitch) + kAnkleUp * cosf(f.pitch);
        f.z += .07f * cosf(f.pitch) - kAnkleUp * sinf(f.pitch) - .07f;
    } else if (p > kHeelOff) {  // gira sobre a ponta
        const float u = (p - kHeelOff) / (kToeOff - kHeelOff), a = 1.05f * big * powf(u, 1.9f);
        f.pitch = -a; f.toe = a;
        f.y = kBall * sinf(a) + kAnkleUp * cosf(a);
        f.z += kBall - kBall * cosf(a) + kAnkleUp * sinf(a);
    }
    return f;
}
inline Foot footAt(float p, float stride) {
    p -= floorf(p);
    if (p <= kToeOff) return stance(p, stride);
    const float w = 1 - kToeOff, u = (p - kToeOff) / w, e = .004f, u2 = u * u, u3 = u2 * u;
    const Foot a = stance(kToeOff, stride), a1 = stance(kToeOff - e, stride), b = stance(0, stride), b1 = stance(e, stride);
    auto ease = [&](float s, float s1, float t, float t1) { return (2 * u3 - 3 * u2 + 1) * s + (u3 - 2 * u2 + u) * w * (s - s1) / e + (3 * u2 - 2 * u3) * t + (u3 - u2) * w * (t1 - t) / e; };
    Foot f;
    f.z = ease(a.z, a1.z, b.z, b1.z);
    f.pitch = a.pitch + (b.pitch - a.pitch) * smooth(-.12f, .88f, u) - .12f * sinf(XM_PI * std::min(1.f, u * 3)) * std::fabs(a.pitch) * (u < .333f);
    f.toe = a.toe * (1 - smooth(0, .4f, u));
    f.y = a.y + (b.y - a.y) * smooth(0, .8f, u) + .085f * powf(sinf(XM_PI * powf(u, .62f)), 1.4f) * std::min(1.f, stride);
    // A ponta e o calcanhar passam rente, sem raspar.
    const float up = .014f * sinf(XM_PI * u), low = f.y - kAnkleUp * cosf(f.pitch) + std::min(-.07f * sinf(f.pitch), kBall * sinf(f.pitch));
    if (low < up) f.y += up - low;
    return f;
}
// Altura da bacia: a que dá ao joelho de apoio a flexão de uma marcha real, passando o peso de uma perna à outra.
inline float hipHeight(float p, float stride, float reach) {
    auto over = [&](float q) {
        static constexpr float flex[] = {.12f, .24f, .33f, .30f, .22f, .15f, .11f, .10f, .13f, .24f, .44f, .66f, .85f};  // a cada 5% do ciclo
        const float at = std::clamp(q * 20, 0.f, 11.99f), l1 = kHipY - kKnee, l2 = kKnee - kAnkle;
        const int i = (int)at;
        const float a = flex[i] + (flex[i + 1] - flex[i]) * (at - i);
        const Foot f = stance(q, stride);
        const float d = f.z - reach * cosf(q * XM_2PI);
        return f.y - kHipY + sqrtf(std::max(.2f, l1 * l1 + l2 * l2 + 2 * l1 * l2 * cosf(a) - d * d));
    };
    float sum = 0;
    for (int i = -3; i <= 3; i++) {
        float q = p + i * .018f;
        q = (q * 2 - floorf(q * 2)) / 2;
        const float w = smooth(0, .15f, q);
        sum += over(q) * w + (w < 1 ? over(q + .5f) * (1 - w) : 0);
    }
    return sum / 7 - .0045f * std::min(1.4f, stride);
}
struct Pose { XMMATRIX bone[BONES]; XMMATRIX umbrella; float hip[2], knee[2]; };  // ângulos: para conferência

inline float shoulderOf(int body) { return kShoulder * (body == 2 ? .91f : 1); }
inline void walk(Pose& o, const Look& k, float phase, float stride, float time, float heading, float x, float ground, float z, bool holding, float lift) {
    const float S = stride / k.size, big = std::min(1.2f, S / 1.35f), left = phase / XM_2PI, c = cosf(phase), s = sinf(phase);
    const Foot foot[2] = {footAt(left, S), footAt(left + .5f, S)};
    // Bacia: gira com a perna da frente, cai do lado sem apoio e passa por cima do pé que apoia.
    const float turn = .085f * big * c * k.sway, list = -.045f * big * s * k.sway, side = -.016f * k.sway * s;
    const float h = hipHeight(left, S, kHip * k.girth * sinf(.085f * big * k.sway));
    const XMMATRIX up = XMMatrixScaling(k.size, k.size, k.size) * XMMatrixRotationY(heading) * XMMatrixTranslation(x, ground, z);
    auto girth = [&](float px, float gx, float gz) { return XMMatrixTranslation(-px, 0, 0) * XMMatrixScaling(gx, 1, gz) * XMMatrixTranslation(px, 0, 0); };
    const XMMATRIX pelvis = XMMatrixRotationZ(list) * XMMatrixRotationY(turn) * XMMatrixTranslation(side, h, 0);
    o.bone[ROOT] = girth(0, k.girth, k.chest) * pelvis * up;
    const XMMATRIX trunk = XMMatrixRotationZ(-list * .55f) * XMMatrixRotationX(k.lean + .012f * cosf(2 * phase)) * XMMatrixRotationY(-turn * .85f) * XMMatrixTranslation(side, h, 0), body = trunk * up;
    o.bone[BODY] = girth(0, k.girth, k.chest) * body;
    const float look = .16f * sinf(time * .37f + k.elbow * 60) * sinf(time * .23f + k.swing * 40);
    o.bone[HEADB] = XMMatrixTranslation(0, -kNeck, 0) * XMMatrixRotationRollPitchYaw(k.nod - k.lean * .6f - .010f * cosf(2 * phase), look + turn * .7f, list * .35f) * XMMatrixTranslation(0, kNeck - .022f, 0) * body;

    for (int q = 0; q < 2; q++) {
        const float d = q ? 1.f : -1.f;
        // Braço contrário à perna, com o antebraço um pouco atrasado.
        const float fwd = d * cosf(phase - .15f), late = d * cosf(phase - .65f);
        float pitch = -(.05f + (fwd > 0 ? .24f : .38f) * fwd * big * k.swing), out = .085f + .03f * k.girth, elbow = -(k.elbow + .16f * (1 + late) * big * k.swing), in = 0;
        if (k.pockets) { pitch = .34f - .05f * fwd; out = .20f; elbow = -.84f; in = .64f; }
        if (q && holding) { pitch = -.70f - .02f * c; out = .06f; elbow = -2.05f; }
        const float px = d * shoulderOf(k.body), ex = d * (shoulderOf(k.body) + .012f), arm = .35f + .65f * k.girth;
        // O ombro acompanha o tronco alargado; a manga engrossa em torno do próprio eixo.
        o.bone[UARM_B + q] = girth(px, arm, arm) * XMMatrixTranslation(-px, -kShoulderY, 0) * XMMatrixRotationRollPitchYaw(pitch, 0, d * out) * XMMatrixTranslation(px * k.girth, kShoulderY, -.006f) * body;
        o.bone[LARM_B + q] = girth(ex, arm, arm) * XMMatrixTranslation(-ex, -kElbow, 0) * XMMatrixRotationZ(-d * in) * XMMatrixRotationX(elbow) * XMMatrixTranslation(ex, kElbow, 0) * XMMatrixTranslation(-px, -kShoulderY, 0) * XMMatrixRotationRollPitchYaw(pitch, 0, d * out) * XMMatrixTranslation(px * k.girth, kShoulderY, -.006f) * body;

        // Perna: quadril e tornozelo são dados; o joelho é o ponto que fecha o triângulo.
        const Foot& f = foot[q];
        const float yaw = d * k.toeOut, hx = d * kHip, l1 = kHipY - kKnee, l2 = kKnee - kAnkle;
        const XMVECTOR H = XMVector3Transform(XMVectorSet(hx * k.girth, kHipY, 0, 1), pelvis), A = XMVectorSet(d * .058f * k.girth, f.y, f.z, 1);
        XMVECTOR Y = H - A;
        const float far_ = XMVectorGetX(XMVector3Length(Y)), len = std::min(far_, (l1 + l2) * .9995f);
        Y = Y / far_;
        const XMVECTOR X = XMVector3Normalize(XMVector3Cross(Y, XMVectorSet(sinf(yaw * .8f), 0, cosf(yaw * .8f), 0))), F = XMVector3Cross(X, Y);
        const float ca = (l1 * l1 + len * len - l2 * l2) / (2 * l1 * len), a = acosf(std::clamp(ca, -1.f, 1.f));
        const XMVECTOR K = H - Y * (l1 * cosf(a)) + F * (l1 * sinf(a)), A2 = H - Y * len;
        auto limb = [&](XMVECTOR top, XMVECTOR end, float py) {
            const XMVECTOR u = XMVector3Normalize(top - end), v = XMVector3Cross(X, u);
            XMMATRIX m(XMVectorSetW(X, 0), XMVectorSetW(u, 0), XMVectorSetW(v, 0), XMVectorSetW(top, 1));
            return girth(hx, arm, arm) * XMMatrixTranslation(-hx, -py, 0) * m * up;
        };
        o.bone[THIGH_B + q] = limb(H, K, kHipY);
        o.bone[SHIN_B + q] = limb(K, A2, kKnee);
        const XMMATRIX plant = XMMatrixRotationX(-f.pitch) * XMMatrixRotationY(yaw) * XMMatrixTranslationFromVector(A2) * up;
        o.bone[FOOT_B + q] = XMMatrixTranslation(-hx, -kAnkle, 0) * plant;
        o.bone[TOE_B + q] = XMMatrixTranslation(-hx, -kSole, -kBall) * XMMatrixRotationX(-f.toe) * XMMatrixTranslation(0, kSole - kAnkle, kBall) * plant;
        XMFLOAT3 t, n;
        XMStoreFloat3(&t, K - H); XMStoreFloat3(&n, A2 - K);
        o.hip[q] = atan2f(t.z, -t.y); o.knee[q] = o.hip[q] - atan2f(n.z, -n.y);
    }
    XMFLOAT3 grip;  // o cabo passa pela mão fechada
    XMStoreFloat3(&grip, XMVector3Transform(XMVectorSet(shoulderOf(k.body) - .006f, -.17f, .030f, 1), o.bone[LARM_B + 1]));
    o.umbrella = XMMatrixRotationX(.05f) * XMMatrixRotationY(heading) * XMMatrixTranslation(grip.x, grip.y + .27f + lift, grip.z);
}

}  // namespace vf::people
