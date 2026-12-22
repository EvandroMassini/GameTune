// Cena do benchmark: cidade futurista ao entardecer, com chuva. Tudo é gerado por código.
#pragma pack_matrix(row_major)
cbuffer Frame : register(b0) {
    float4x4 vp, ivp, svp;
    float3 eye; float time;
    float3 sun; int nLights;
    float2 res; float pA, pB;
    int aoN, ssrN, volN; float slice;
    float progress; float3 whale;
};
struct Light { float3 p; float r; float3 c; float pad; };
Texture2DArray matA : register(t0);   // cor, rugosidade
Texture2DArray matN : register(t1);   // inclinação xy, oclusão, altura
Texture2D signs : register(t2);
Texture2D gA : register(t3);
Texture2D gN : register(t4);
Texture2D gE : register(t5);
Texture2D<float> gD : register(t6);
Texture2D src : register(t7);
StructuredBuffer<Light> lights : register(t8);
Texture2D<float> shadowMap : register(t9);
Texture2D aoT : register(t10);
SamplerState aniso : register(s0);
SamplerState linc : register(s1);
SamplerComparisonState cmp : register(s2);

static const float PI = 3.14159265;
static const float3 VOLT = float3(0.60, 1.0, 0.06), VIO = float3(0.28, 0.13, 1.0), CYA = float3(0.03, 0.70, 1.0), PINK = float3(1.0, 0.08, 0.42), AMB = float3(1.0, 0.52, 0.18);

float h11(float p) { p = frac(p * 0.1031); p *= p + 33.33; p *= p + p; return frac(p); }
float h21(float2 p) { float3 q = frac(p.xyx * 0.1031); q += dot(q, q.yzx + 33.33); return frac((q.x + q.y) * q.z); }
float2 h22(float2 p) { float3 q = frac(p.xyx * float3(0.1031, 0.1030, 0.0973)); q += dot(q, q.yzx + 33.33); return frac((q.xx + q.yz) * q.zy); }
float vn(float2 p, float per) {
    float2 i = floor(p), f = p - i; f = f * f * (3 - 2 * f);
    #define W(a) (((i + a) % per + per) % per)
    return lerp(lerp(h21(W(float2(0, 0))), h21(W(float2(1, 0))), f.x), lerp(h21(W(float2(0, 1))), h21(W(float2(1, 1))), f.x), f.y);
}
float fbm(float2 uv, float per, int n) { float s = 0, a = 0.5, t = 0; [loop] for (int i = 0; i < n; i++) { s += a * vn(uv * per, per); t += a; per *= 2; a *= 0.5; } return s / t; }
float ign(float2 p) { return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715)))); }
float linZ(float d) { return pB / max(d - pA, 1e-7); }

// ---------- texturas de material, geradas uma vez ----------
struct FS { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
FS vsFull(uint id : SV_VertexID) { FS o; o.uv = float2((id << 1) & 2, id & 2); o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }
float seam(float2 f, float w) { float2 d = min(f, 1 - f); return smoothstep(0, w, min(d.x, d.y)); }
float worley(float2 uv, float per) {
    float2 p = uv * per, i = floor(p), f = p - i; float d = 9;
    [unroll] for (int y = -1; y <= 1; y++) [unroll] for (int x = -1; x <= 1; x++) { float2 o = float2(x, y), c = ((i + o) % per + per) % per; d = min(d, length(o + h22(c) - f)); }
    return saturate(d);
}
float heightOf(float2 uv, int s) {
    float2 g, f;
    switch (s) {
        case 0: f = frac(uv * 2); return 0.5 * fbm(uv, 8, 6) + 0.25 * smoothstep(0.10, 0.22, worley(uv, 48)) + 0.35 * seam(f, 0.012);
        case 1: f = frac(uv * 4); return 0.8 * seam(f, 0.02) + 0.25 * (1 - smoothstep(0.012, 0.02, length(abs(f - 0.5) - 0.42))) + 0.05 * fbm(uv, 64, 2);
        case 2: return 0.45 * (1 - worley(uv, 96)) + 0.5 * fbm(uv, 8, 5);
        case 3: g = uv * float2(8, 16); g.x += 0.5 * (floor(g.y) % 2); return 0.8 * seam(frac(g), 0.09) + 0.3 * fbm(uv, 32, 4);
        case 4: g = uv * 6; return 0.8 * seam(frac(g), 0.05) + 0.12 * h21(floor(g)) + 0.2 * fbm(uv, 48, 4);
        default: return 0.5 + 0.5 * sin(uv.x * PI * 2 * 24);
    }
}
struct TexOut { float4 a : SV_Target0; float4 n : SV_Target1; };
TexOut psTex(FS i) {
    int s = (int)slice; float e = 1 / 1024.0; float2 uv = i.uv;
    float h = heightOf(uv, s), hx = heightOf(uv + float2(e, 0), s), hy = heightOf(uv + float2(0, e), s);
    float st = fbm(uv, 4, 6), fine = fbm(uv + 0.37, 32, 4);
    float3 c = 0.62 + 0.38 * st; float r = 0.75;
    if (s == 0) { c = lerp(float3(0.52, 0.51, 0.55), float3(0.86, 0.84, 0.82), st) * (0.8 + 0.3 * fine); r = 0.72 + 0.2 * fine; }
    if (s == 1) { float rust = smoothstep(0.58, 0.75, st); c = lerp(0.85 + 0.15 * fine, float3(0.55, 0.30, 0.18), rust); r = lerp(0.30 + 0.15 * fine, 0.85, rust); }
    if (s == 2) { c = 0.35 + 0.5 * h; r = 0.85; }
    if (s == 3) { float2 g = uv * float2(8, 16); g.x += 0.5 * (floor(g.y) % 2); c = lerp(0.45, lerp(float3(0.62, 0.33, 0.27), float3(0.85, 0.52, 0.42), h21(floor(g) % float2(8, 16))), seam(frac(g), 0.08)) * (0.7 + 0.4 * fine); r = 0.85; }
    if (s == 4) { c = lerp(0.5, 0.75 + 0.25 * h21(floor(uv * 6)), seam(frac(uv * 6), 0.05)) * (0.75 + 0.35 * st); r = 0.6 + 0.25 * fine; }
    if (s == 5) { c = 0.6 + 0.3 * h; r = 0.45 + 0.3 * st; }
    TexOut o; o.a = float4(c, r); o.n = float4((h - hx) * 14, (h - hy) * 14, saturate(0.45 + h * 0.6), st); return o;
}

// ---------- céu ----------
float3 skyBase(float3 d) {
    float h = abs(d.y), s = saturate(dot(d, sun)), side = dot(normalize(d.xz + 1e-5), normalize(sun.xz)) * 0.5 + 0.5;
    float3 c = lerp(lerp(float3(0.16, 0.075, 0.24), float3(0.62, 0.21, 0.15), side), lerp(float3(0.10, 0.07, 0.24), float3(0.24, 0.085, 0.27), side), smoothstep(0, 0.26, h));
    c = lerp(c, float3(0.016, 0.028, 0.10), smoothstep(0.14, 0.75, h));
    return c + float3(1.0, 0.42, 0.16) * (pow(s, 14) * 0.22 + pow(s, 160) * 0.9);
}
float3 sky(float3 d) {
    float3 c = skyBase(d);
    if (d.y > 0.01) {
        float2 p = d.xz / (d.y + 0.16) * 0.11 + time * 0.0012;
        float n = matN.SampleLevel(aniso, float3(p, 0), 0).w * 0.6 + matN.SampleLevel(aniso, float3(p * 2.7 + 0.3, 0), 0).w * 0.4;
        float m = smoothstep(0.46, 0.70, n) * smoothstep(0.01, 0.16, d.y), s = saturate(dot(d, sun));
        c = lerp(c, lerp(float3(0.10, 0.07, 0.19), float3(1.1, 0.34, 0.24), saturate(pow(s, 3) * (1.35 - m) + 0.10)), m * 0.75);
        c += step(0.9985, h21(floor(d.xz / (d.y + 0.3) * 260))) * smoothstep(0.35, 0.8, d.y) * (1 - m) * 0.8;
    }
    c += float3(1.0, 0.62, 0.30) * smoothstep(0.99885, 0.9991, dot(d, sun)) * 14;
    float az = atan2(d.x, d.z);
    [unroll] for (int k = 2; k >= 0; k--) {
        float N = 26 + k * 17, id = floor(az * N), f = frac(az * N), top = (0.045 + 0.16 * pow(h11(id + k * 71), 2.2)) * (0.75 + 0.22 * k);
        if (abs(d.y) < top && f > 0.06) {
            float3 b = lerp(skyBase(normalize(float3(d.x, 0.02, d.z))), float3(0.03, 0.03, 0.09), 0.42 - k * 0.12);
            float2 w = float2(az * N * 9, d.y * 330); b += step(0.72, h21(floor(w) + k)) * step(0.35, frac(w.x)) * step(0.4, frac(w.y)) * lerp(AMB, CYA, h21(floor(w / 7))) * 0.30;
            c = b;
        }
    }
    return c;
}

// ---------- geometria ----------
struct VI { float3 p : POSITION; float3 n : NORMAL; uint m : MAT; float4 r0 : I0; float4 r1 : I1; float4 r2 : I2; float4 col : I3; float4 ext : I4; };
struct VO {
    float4 pos : SV_Position; float3 w : W; float3 n : N; float3 t : T; float3 b : B; float3 nl : L; float2 uv : UV; float2 lu : U; float h : H;
    nointerpolation uint m : M; nointerpolation float4 col : C; nointerpolation float4 ext : E; nointerpolation float3 size : S;
};
float3 place(VI v) { return v.p.x * v.r0.xyz + v.p.y * v.r1.xyz + v.p.z * v.r2.xyz + float3(v.r0.w, v.r1.w, v.r2.w); }
VO vsMesh(VI v) {
    VO o; float3 s = float3(length(v.r0.xyz), length(v.r1.xyz), length(v.r2.xyz));
    o.w = place(v); o.pos = mul(float4(o.w, 1), vp);
    float3 X = v.r0.xyz / s.x, Y = v.r1.xyz / s.y, Z = v.r2.xyz / s.z, k = v.n / s;
    o.n = normalize(k.x * X + k.y * Y + k.z * Z);
    float3 lp = (v.p + float3(0.5, 0, 0.5)) * s, a = abs(v.n);
    if (a.y > 0.7) { o.uv = lp.xz; o.t = X; o.b = Z; } else if (a.x > 0.7) { o.uv = lp.zy; o.t = Z; o.b = Y; } else { o.uv = lp.xy; o.t = X; o.b = Y; }
    o.nl = v.n; o.lu = float2(v.p.x + 0.5, v.p.y); o.h = v.p.y; o.size = s;
    o.m = v.ext.x >= 0 ? (uint)v.ext.x : v.m; o.col = v.col; o.ext = v.ext; return o;
}
float4 vsShadow(VI v) : SV_Position { return mul(float4(place(v), 1), svp); }

struct Surf { float3 alb; float rough; float3 N; float metal; float3 em; float ao; };
void tex(inout Surf s, VO i, int sl, float2 uv, float bump) {
    float4 a = matA.Sample(aniso, float3(uv, sl)), h = matN.Sample(aniso, float3(uv, sl));
    s.alb *= a.rgb; s.rough = a.a; s.ao *= h.z; s.N = normalize(s.N + (i.t * h.x + i.b * h.y) * bump);
}
// Cômodo falso atrás de cada janela: o interior tem profundidade sem gastar geometria.
float3 room(float2 f, float2 cell, float3 d, float2 id, bool shop, out float lit) {
    float r = h21(id * 1.31 + 3.7), depth = shop ? 6 : 4.2; float3 dir = float3(d.xy, max(d.z, 0.05));
    float3 t3 = float3(((dir.x > 0 ? cell.x : 0) - f.x) / (abs(dir.x) < 1e-4 ? 1e-4 : dir.x), ((dir.y > 0 ? cell.y : 0) - f.y) / (abs(dir.y) < 1e-4 ? 1e-4 : dir.y), depth / dir.z);
    float t = min(t3.x, min(t3.y, t3.z)); float3 q = float3(f, 0) + dir * t;
    lit = shop ? step(0.12, r) : step(0.58, r);
    float3 lc = shop ? (h11(r * 91) < 0.4 ? float3(1, 0.74, 0.46) : h11(r * 91) < 0.7 ? float3(0.55, 0.88, 1.0) : float3(1.0, 0.45, 0.75)) : lerp(float3(1.0, 0.62, 0.30), float3(0.70, 0.88, 1.0), step(0.68, h11(r * 53)));
    float3 wall = lerp(float3(0.75, 0.66, 0.58), float3(0.42, 0.50, 0.62), h11(r * 17)), c;
    if (t == t3.y) c = dir.y > 0 ? (abs(q.x - cell.x * 0.5) < cell.x * 0.28 && abs(frac(q.z / 2) - 0.5) < 0.12 ? 6 : 0.6) : wall * 0.35;
    else if (t == t3.z) {
        c = wall * 0.8; float2 sh = float2(q.x * (shop ? 2.4 : 1.1), q.y * (shop ? 1.7 : 1.1)), si = floor(sh), sf = frac(sh);
        if (sf.y > 0.12 && sf.x > 0.10 && sf.x < 0.88 && sf.y < 0.35 + 0.6 * h21(si + id) && h21(si * 3 + id) > (shop ? 0.15 : 0.62)) c = lerp(float3(0.9, 0.25, 0.2), float3(0.15, 0.55, 0.8), h21(si + 9)) * (0.35 + 0.9 * h21(si + 5));
    } else c = wall * 0.55;
    if (q.z > 1.2 && q.y < 0.95 && q.z < 3.0 && abs(q.x - cell.x * h11(r * 7)) < 0.9) c *= 0.3;
    return c * c * lc * lc * lit * (1.0 - 0.5 * q.z / depth) * (0.45 + 0.9 * h11(r * 29)) + c * 0.006;
}
void facade(inout Surf s, VO i, float3 V) {
    int st = (int)i.ext.w; float seed = i.ext.y;
    if (abs(i.nl.y) > 0.7) { tex(s, i, 0, i.uv / 5, 0.6); s.alb *= 0.45; return; }
    bool shop = i.uv.y < 4.5 && i.ext.z > 0.5; float2 uv = i.uv; if (i.ext.z > 0.5 && !shop) uv.y -= 4.5;
    float2 cell = shop ? float2(6, 4.5) : st == 0 ? float2(3, 3.5) : st == 1 ? float2(1.5, 3.5) : st == 2 ? float2(6, 3.5) : float2(3, 3.5);
    float4 m = shop ? float4(0.35, 0.25, 0.35, 0.95) : st == 0 ? float4(0.75, 0.95, 0.75, 0.55) : st == 1 ? float4(0.05, 0.10, 0.05, 0.55) : st == 2 ? float4(0.18, 1.0, 0.18, 0.45) : float4(0.30, 0.30, 0.30, 0.40);
    float2 id = floor(uv / cell), f = uv - id * cell;
    float3 d = float3(dot(V, i.t), dot(V, i.b), dot(V, -normalize(i.n)));
    float2 px = fwidth(uv); float lod = saturate(max(px.x, px.y) * 1.6 - 0.25);
    float2 rid = shop ? id : st == 1 ? floor(uv / float2(6, 3.5)) : id; rid += seed * 17;
    float e = min(min(f.x - m.x, cell.x - m.z - f.x), min(f.y - m.y, cell.y - m.w - f.y));
    float3 wallN = s.N; Surf w = s;
    int layer = st == 0 ? 3 : st == 2 ? 0 : st == 3 ? 1 : 1; tex(w, i, shop ? 1 : layer, uv / (layer == 3 ? 2.6 : 5), 0.8);
    w.alb *= lerp(1, 0.55, matN.Sample(aniso, float3(uv.x / 9, uv.y / 60, 0)).w) * (st == 1 ? 0.35 : 1);
    if (e < 0) { float g = saturate(-e / 0.10); w.alb *= lerp(0.45, 1, g); }
    if (h21(rid + 31) > 0.86 && shop) { s = w; s.N = wallN; tex(s, i, 5, uv.yx / 3, 0.9); s.alb *= 0.5; return; }
    // Vidro recuado, com caixilho.
    float fr = shop ? min(abs(f.x - 3), 9) : st == 0 ? min(abs(f.x - 1.5), abs(f.y - 2.3)) : st == 2 ? abs(frac(f.x / 1.5) - 0.5) * 1.5 + 0.0 : 9;
    if (st == 2) fr = 0.75 - abs(frac(f.x / 1.5) - 0.5) * 1.5;
    float glass = smoothstep(0, max(px.x, 0.02), e) * smoothstep(0.035, 0.045 + px.x, fr);
    float lit; float2 rc = shop ? cell : st == 1 ? float2(6, 3.5) : cell, rf = uv - floor(uv / rc) * rc;
    float3 in3 = room(rf, rc, d, rid, shop, lit);
    float cur = h21(rid + 77); if (!shop && cur > 0.55) { float cy = cell.y * (0.25 + 0.6 * h21(rid + 5)); if (rf.y > cy) in3 = in3 * 0.12 + lit * float3(0.50, 0.36, 0.24) * (0.55 + 0.25 * sin(uv.x * 26)) * 0.5; }
    float3 avg = lit * lerp(float3(0.8, 0.48, 0.24), float3(0.45, 0.6, 0.75), step(0.68, h11(h21(rid * 1.31 + 3.7) * 53))) * 0.22;
    in3 = lerp(in3, avg, lod);
    s.alb = lerp(w.alb, 0.015, glass); s.rough = lerp(w.rough, 0.06 + 0.10 * lod, glass); s.metal = 0; s.ao = lerp(w.ao, 1, glass);
    s.N = normalize(lerp(w.N, wallN + 0.012 * (h22(rid).x - 0.5) * i.t, glass));
    s.em = in3 * glass * (shop ? 1.9 : 1.0);
}
float2 ripples(float2 p) {
    float2 g = 0;
    [unroll] for (int k = 0; k < 3; k++) {
        float2 q = p * (1.3 + k * 0.45) + k * 7.3, id = floor(q), f = q - id - 0.5; float h = h21(id + k * 13), t = frac(time * 0.9 + h), r = length(f - (h22(id + floor(time * 0.9 + h)) - 0.5) * 0.5), w = r - t * 0.45;
        g += normalize(f + 1e-4) * sin(w * 60) * exp(-abs(w) * 26) * (1 - t);
    }
    return g;
}
void road(inout Surf s, VO i) {
    float2 p = i.w.xz; float zc = p.y - floor(p.y / 84 + 0.5) * 84; bool cross_ = abs(zc) < 7, ave = abs(p.x) < 9;
    s.alb = 0.20; tex(s, i, 2, p / 3, 0.35);
    float big = matN.Sample(aniso, float3(p / 38, 0)).w, wear = matN.Sample(aniso, float3(p / 7, 0)).w; s.alb *= 0.6 + 0.7 * big;
    float line_ = 0; float ax = abs(p.x);
    if (ave && !cross_) {
        if (abs(ax - 0.16) < 0.06) line_ = 2;
        if (abs(ax - 4.5) < 0.07 && frac(p.y / 6) < 0.5) line_ = 1;
        if (abs(ax - 8.7) < 0.06) line_ = 1;
        if (abs(zc) < 11.5 && abs(zc) > 8 && frac(p.x / 1.1) < 0.5) line_ = 1;
        if (abs(abs(zc) - 13) < 0.2) line_ = 1;
    } else if (cross_ && !ave && ax < 13.5 && ax > 10 && frac(p.y / 1.1) < 0.5) line_ = 1;
    float k = line_ > 0 ? smoothstep(0.25, 0.55, wear + 0.1) * 0.85 : 0;
    s.alb = lerp(s.alb, line_ > 1.5 ? float3(0.72, 0.46, 0.08) : 0.68, k);
    float2 mh = p - float2(2.2, floor(p.y / 42) * 42 + 20); float mr = length(mh);
    if (mr < 0.45) { s.alb = 0.10 * (mr > 0.4 ? 2 : 1) * (0.6 + 0.6 * step(0.5, frac(mh.x * 9)) * step(0.5, frac(mh.y * 9))); s.metal = 0.8; s.rough = 0.35; }
    float wet = smoothstep(0.44, 0.60, big * 0.75 + wear * 0.35);
    s.rough = lerp(s.rough * 0.42, 0.03, wet); s.alb *= lerp(0.65, 0.35, wet);
    float2 r = ripples(p) * 0.05 * wet; s.N = normalize(lerp(s.N, float3(r.x, 1, r.y), wet));
}
float3 screenArt(float2 u, float2 size, float id, float3 col) {
    float2 p = (u - 0.5) * size / min(size.x, size.y); int k = (int)(id % 4); float3 c = 0; float t = time;
    if (k == 0) {  // raio da marca
        c = lerp(VIO * 0.35, PINK * 0.25, u.y); float2 q = p * 2.1; q.x += q.y * 0.32;
        float up = step(abs(q.x + 0.12), 0.22) * step(-0.08, q.y) * step(q.y, 0.75), dn = step(abs(q.x - 0.12), 0.22) * step(-0.75, q.y) * step(q.y, 0.08);
        float ring = abs(length(p) - 0.44 - 0.012 * sin(t * 2)); c += VOLT * (up + dn > 0 ? 1.5 : 0) + CYA * smoothstep(0.016, 0.0, ring) * 1.6;
    } else if (k == 1) { float r = length(p), a = atan2(p.y, p.x); c = col * (0.5 + 0.5 * sin(r * 26 - t * 4 + sin(a * 5) * 1.6)) + VIO * 0.25; }
    else if (k == 2) { float v = frac((u.y + abs(u.x - 0.5) * 0.7) * 5 - t * 0.7); c = lerp(col * 0.12, col, smoothstep(0.5, 0.56, v)); }
    else { float b = floor(u.x * 14); float h = 0.25 + 0.6 * abs(sin(t * (1 + h11(b)) + b)); c = u.y < h && frac(u.x * 14) > 0.2 && frac(u.y * 26) > 0.2 ? lerp(CYA, PINK, u.y / 0.9) : 0.02; }
    return c;
}
struct GB { float4 a : SV_Target0; float4 n : SV_Target1; float4 e : SV_Target2; };
GB psG(VO i) {
    Surf s; float3 V = normalize(i.w - eye); s.N = normalize(i.n); if (dot(s.N, V) > 0.15) s.N = -s.N;
    s.alb = i.col.rgb; s.rough = 0.6; s.metal = 0; s.em = 0; s.ao = 1; float2 u = float2(i.nl.z > 0 ? 1 - i.lu.x : i.lu.x, i.lu.y);
    float str = max(i.ext.z, 0.001);
    switch (i.m) {
        case 0: tex(s, i, 0, i.uv / 4, 0.7); break;
        case 1: facade(s, i, V); break;
        case 2: { float fl = h21(floor(i.w.xy * 0 + i.uv * 420)); s.metal = 0.55; s.rough = 0.20; s.alb *= 0.85 + 0.3 * fl; break; }
        case 3: s.alb = 0.09; tex(s, i, 1, i.uv / 2.5, 0.4); s.metal = 0.75; s.rough *= 0.8; break;
        case 4: s.alb = 0.012; s.rough = 0.04; break;
        case 5: s.em = i.col.rgb * str; s.alb = 0.02; break;
        case 6: s.em = float3(1.0, 0.95, 0.86) * 9; s.alb = 0.1; break;
        case 7: s.em = float3(1.0, 0.03, 0.05) * 5; s.alb = 0.1; break;
        case 8: s.alb = 0.022; s.rough = 0.75; break;
        case 9: road(s, i); break;
        case 10: { tex(s, i, 4, i.w.xz / 3.2, 0.8); s.alb *= 0.34; float wet = smoothstep(0.45, 0.65, matN.Sample(aniso, float3(i.w.xz / 21, 0)).w); s.rough = lerp(s.rough * 0.6, 0.08, wet); s.alb *= lerp(1, 0.55, wet); s.N = normalize(lerp(s.N, normalize(i.n), wet * 0.8)); break; }
        case 11: case 12: {
            float2 q = u, a; q.y = 1 - q.y; uint k = (uint)i.ext.y % 16;
            a = i.m == 11 ? float2((k % 4 + q.x) / 4, (k / 4 + q.y) / 8) : float2((k + q.x) / 16, 0.5 + q.y * 0.5);
            if (abs(i.nl.z) > 0.5) {
                float t = signs.Sample(linc, a).r, fl = h11(i.ext.y * 3.3 + i.col.r) > 0.88 ? step(0.18, frac(sin(floor(time * 11) + i.ext.y) * 43.7)) : 1; float2 asp = i.size.xy / min(i.size.x, i.size.y), bd = min(u, 1 - u) * asp; float b = min(bd.x, bd.y);
                float tube = smoothstep(0.035, 0.0, abs(b - 0.07));
                s.em = (i.col.rgb * (t * 1.0 + tube * 0.8) + t * 0.25) * str * fl + i.col.rgb * 0.05; s.alb = 0.03; s.rough = 0.25;
            } else { s.alb = 0.05; s.metal = 0.6; s.rough = 0.4; }
            break; }
        case 13: {
            if (abs(i.nl.z) > 0.5) { float2 g = abs(frac(u * i.size.xy * 9) - 0.5); float led = lerp(smoothstep(0.5, 0.25, max(g.x, g.y)) * 1.5, 1, saturate(fwidth(u.x * i.size.x * 9) * 1.5)); s.em = screenArt(u, i.size.xy, i.ext.y, i.col.rgb) * led * str; s.alb = 0.01; s.rough = 0.12; }
            else { s.alb = 0.05; s.metal = 0.7; s.rough = 0.4; }
            break; }
        case 14: { float2 g = frac(i.uv * 60); s.alb *= 0.75 + 0.25 * step(0.5, g.x) * step(0.5, g.y); s.rough = 0.62; break; }
        case 15: s.alb = i.ext.y > 0.5 ? 0.62 : float3(0.55, 0.34, 0.25); s.rough = i.ext.y > 0.5 ? 0.18 : 0.5; s.metal = i.ext.y > 0.5 ? 0.3 : 0; break;
        case 17: s.alb *= 0.8; tex(s, i, 5, i.uv / 3, 0.8); s.metal = 0.4; break;
        case 18: s.em = i.col.rgb * str * 6; s.alb = 0.2; break;
        case 19: s.alb = float3(0.05, 0.13, 0.05) * (0.5 + h21(floor(i.uv * 14))); s.rough = 0.55; s.N = normalize(s.N + (h22(floor(i.uv * 14)).xyx - 0.5) * 1.1); break;
        case 20: s.em = i.col.rgb * str * (0.12 + 0.9 * pow(saturate(1 - abs(dot(s.N, V))), 1.5)); s.alb = 0.04; s.rough = 0.1; break;  // guarda-chuva translúcido
    }
    GB o; o.a = float4(s.alb, s.metal); o.n = float4(s.N, max(s.rough, 0.02)); o.e = float4(s.em, s.ao); return o;
}

// ---------- iluminação ----------
float3 worldAt(float2 uv, float d) { float4 p = mul(float4(uv * float2(2, -2) + float2(-1, 1), d, 1), ivp); return p.xyz / p.w; }
float sunVis(float3 p, int taps) {
    float4 q = mul(float4(p, 1), svp); float2 uv = q.xy * float2(0.5, -0.5) + 0.5;
    if (any(uv < 0.002) || any(uv > 0.998) || q.z > 1) return 1;
    if (taps < 2) return shadowMap.SampleCmpLevelZero(cmp, uv, q.z - 0.0008);
    float w, h, s = 0; shadowMap.GetDimensions(w, h);
    [unroll] for (int y = -1; y <= 1; y++) [unroll] for (int x = -1; x <= 1; x++) s += shadowMap.SampleCmpLevelZero(cmp, uv + float2(x, y) * 1.3 / w, q.z - 0.0008);
    return s / 9;
}
float4 psAo(FS i) : SV_Target {
    int2 px = i.pos.xy; float d = gD[px]; if (d <= 0) return 1;
    float3 P = worldAt(i.uv, d), N = gN[px].xyz; float z = linZ(d), R = 1.6, rs = min(R / z * 0.8, 0.22), a = 0, ph = ign(i.pos.xy) * 6.283;
    [loop] for (int k = 0; k < aoN; k++) {
        float r = (k + 0.5) / aoN, an = k * 2.39996 + ph; float2 uv = i.uv + float2(cos(an) * res.y / res.x, sin(an)) * r * rs;
        if (any(uv < 0) || any(uv > 1)) continue;
        float3 v = worldAt(uv, gD.SampleLevel(linc, uv, 0)) - P; float l = dot(v, v); a += max(0, dot(v, N) - 0.02 * sqrt(l) - 0.012) / (l + 0.05) * saturate(1 - l / (R * R));
    }
    return saturate(1 - a * 1.5 / aoN);
}
float4 psAoBlur(FS i) : SV_Target {
    int2 px = i.pos.xy; float z = linZ(gD[px]), s = 0, w = 0;
    [unroll] for (int y = -2; y <= 2; y++) [unroll] for (int x = -2; x <= 2; x++) { int2 q = clamp(px + int2(x, y), 0, (int2)res - 1); float k = saturate(1 - abs(linZ(gD[q]) - z) / (0.06 * z + 0.05)); s += src[q].r * k; w += k; }
    return w > 0 ? s / w : 1;
}
float3 brdf(float3 N, float3 V, float3 L, float3 alb, float rough, float metal) {
    float3 H = normalize(V + L); float nl = saturate(dot(N, L)), nv = saturate(dot(N, V)) + 1e-3, nh = saturate(dot(N, H)), vh = saturate(dot(V, H)); float a = max(rough * rough, 0.004), a2 = a * a;
    float D = a2 / (PI * pow(nh * nh * (a2 - 1) + 1, 2) + 1e-6), k = a * 0.5, G = 0.25 / ((nl * (1 - k) + k) * (nv * (1 - k) + k)); float3 f0 = lerp(0.04, alb, metal), F = f0 + (1 - f0) * pow(saturate(1 - vh), 5);
    return ((1 - F) * alb * (1 - metal) / PI + min(D * G, 60) * F) * nl;
}
float4 psLight(FS i) : SV_Target {
    int2 px = i.pos.xy; float d = gD[px]; float3 P = worldAt(i.uv, max(d, 1e-6)), V = normalize(eye - P);
    if (d <= 0) return float4(sky(-V), 1);
    float4 a = gA[px], n = gN[px], e = gE[px]; float ao = aoT[px].r * e.a; float3 N = normalize(n.xyz);
    float3 c = e.rgb + a.rgb * (1 - a.a) * ao * lerp(float3(0.075, 0.05, 0.085), float3(0.11, 0.10, 0.23), N.y * 0.5 + 0.5);
    c += brdf(N, V, sun, a.rgb, max(n.w, 0.12), a.a) * float3(1.0, 0.46, 0.22) * 9 * sunVis(P + N * 0.06, 9);
    [loop] for (int k = 0; k < nLights; k++) {
        float3 L = lights[k].p - P; float l2 = dot(L, L), r2 = lights[k].r * lights[k].r; if (l2 > r2) continue;
        float f = saturate(1 - l2 * l2 / (r2 * r2)); c += brdf(N, V, L / sqrt(l2), a.rgb, max(n.w, 0.09), a.a) * lights[k].c * (f * f / (l2 + 0.35)) * lerp(ao, 1, 0.4);
    }
    return float4(min(max(c, 0), 60), 1);
}
// Reflexos no espaço da tela, neblina com luz dos letreiros e feixes de sol.
float4 psComp(FS i) : SV_Target {
    int2 px = i.pos.xy; float d = gD[px]; float3 P = worldAt(i.uv, max(d, 1e-6)), D = normalize(P - eye), c = src[px].rgb; float dist = d <= 0 ? 700 : length(P - eye), jit = ign(i.pos.xy);
    if (d > 0) {
        float4 a = gA[px], n = gN[px]; float3 N = normalize(n.xyz), R = reflect(D, N); float rough = n.w, nv = saturate(dot(N, -D));
        if (rough < 0.62) {
            float3 f0 = lerp(0.04, a.rgb, a.a), F = f0 + (max(1 - rough, f0) - f0) * pow(1 - nv, 5); float3 rd = R; rd.y = abs(rd.y) + (N.y > 0.7 ? 0 : 0.02);
            float3 env = skyBase(rd) * lerp(0.35, 1.0, saturate(rd.y * 3 + 0.1)) * (N.y > 0.7 ? 1 : 0.55), hit = 0; float conf = 0, t = 0.12 + jit * 0.25, st = 0.22, pt = 0;
            [loop] for (int k = 0; k < ssrN; k++) {
                float4 q = mul(float4(P + N * 0.03 + R * t, 1), vp); if (q.w < 0.1) break; float2 uv = q.xy / q.w * float2(0.5, -0.5) + 0.5; if (any(uv < 0) || any(uv > 1)) break;
                float sd = gD.SampleLevel(linc, uv, 0), df = q.w - linZ(sd);
                if (sd > 0 && df > 0 && df < st * 2.2 + 0.25) {
                    float lo = pt, hi = t; [unroll] for (int b = 0; b < 5; b++) { float m = (lo + hi) * 0.5; q = mul(float4(P + N * 0.03 + R * m, 1), vp); uv = q.xy / q.w * float2(0.5, -0.5) + 0.5; if (q.w > linZ(gD.SampleLevel(linc, uv, 0))) hi = m; else lo = m; }
                    float2 ed = min(uv, 1 - uv); conf = saturate(min(ed.x, ed.y) * 9) * saturate(1 - (float)k / ssrN * 0.6); hit = src.SampleLevel(linc, uv, saturate(rough * 1.6) * 5.5 * saturate(hi / 7 + 0.15)).rgb; break;
                }
                pt = t; t += st; st *= 1.09;
            }
            c += lerp(env, min(hit, 18), conf) * F * aoT[px].r * saturate(1.25 - rough);
        }
    }
    float3 fogC = skyBase(normalize(float3(D.x, max(D.y, 0.03), D.z))) * float3(0.50, 0.50, 0.62); float hf = exp(-max(eye.y + D.y * min(dist, 160) * 0.5, 0) * 0.011), fog = 1 - exp(-dist * 0.0023 * hf);
    c = lerp(c, fogC, fog * (d <= 0 ? 0.35 : 1));
    float vis = 0, len = min(dist, 110); [loop] for (int k = 0; k < volN; k++) { float t = (k + jit) / volN; vis += sunVis(eye + D * len * t, 1); }
    c += float3(1.0, 0.45, 0.20) * (vis / max(volN, 1)) * len * 0.00036 * (0.25 + 2.6 * pow(saturate(dot(D, sun)), 5));
    [loop] for (int j = 0; j < nLights; j++) {
        float3 q = eye - lights[j].p; float b = dot(D, q), s = 1 / sqrt(max(dot(q, q) - b * b, 0.02)); c += lights[j].c * s * (atan((dist + b) * s) - atan(b * s)) * 0.0009;
    }
    return float4(c, 1);
}

// ---------- transparências ----------
struct RV { float4 pos : SV_Position; float a : A; };
RV vsRain(uint id : SV_VertexID) {
    uint n = id / 6, k = id % 6; float3 r = float3(h11(n * 1.17 + 1), h11(n * 2.31 + 5), h11(n * 3.77 + 9)), box = float3(26, 16, 26), v = float3(0.7, -13, 0.4);
    float3 p = r * box + v * time; p = eye + (frac((p - eye) / box) - 0.5) * box; float2 q = float2(k == 1 || k == 2 || k == 4, k == 2 || k == 4 || k == 5);
    float3 up = normalize(v), side = normalize(cross(up, p - eye)); p += side * (q.x - 0.5) * 0.011 + up * q.y * 0.55; RV o; o.pos = mul(float4(p, 1), vp); o.a = smoothstep(0.8, 3, distance(p, eye)) * (0.5 + 0.5 * r.x); return o;
}
float4 psRain(RV i) : SV_Target { return float4(float3(0.42, 0.40, 0.52) * 0.16 * i.a, 0); }
VO vsHolo(VI v) { float k = v.p.z; v.p.x += sin(k * 0.32 - time * 1.5) * 0.10 * (k < 0 ? -k * 0.5 : k * 0.12); v.p.y += sin(k * 0.22 - time * 1.1) * 0.25; return vsMesh(v); }
float4 psHolo(VO i) : SV_Target {
    float3 V = normalize(i.w - eye), N = normalize(i.n); float f = pow(saturate(1 - abs(dot(N, V))), 1.6), sc = 0.55 + 0.45 * sin(i.w.y * 26 - time * 5); float2 g = abs(frac(i.uv * 1.6) - 0.5); float grid = smoothstep(0.45, 0.5, max(g.x, g.y));
    float fl = 0.88 + 0.12 * sin(time * 23) * sin(time * 7.1); return float4(lerp(i.col.rgb, VIO, saturate(i.h * 0.25 + 0.3)) * (f * 1.5 + grid * 0.30 + 0.10) * sc * fl * i.ext.z, 0);
}

// ---------- acabamento ----------
float4 psDown(FS i) : SV_Target {
    float w, h; src.GetDimensions(w, h); float2 t = 1 / float2(w, h); float3 c = 0;
    [unroll] for (int y = -1; y <= 1; y++) [unroll] for (int x = -1; x <= 1; x++) { float3 q = min(src.SampleLevel(linc, i.uv + float2(x, y) * t, 0).rgb, 24); c += q * (x == 0 ? 2 : 1) * (y == 0 ? 2 : 1); }
    c /= 16; if (slice > 0) { float l = max(c.r, max(c.g, c.b)); c *= smoothstep(0.7, 2.2, l); } return float4(c, 1);
}
float4 psUp(FS i) : SV_Target {
    float w, h; src.GetDimensions(w, h); float2 t = 1 / float2(w, h); float3 c = 0;
    [unroll] for (int y = -1; y <= 1; y++) [unroll] for (int x = -1; x <= 1; x++) c += src.SampleLevel(linc, i.uv + float2(x, y) * t, 0).rgb * (x == 0 ? 2 : 1) * (y == 0 ? 2 : 1);
    return float4(c / 16, 1);
}
float4 psTone(FS i) : SV_Target {
    float2 v = i.uv - 0.5; float ca = dot(v, v) * 0.0035; float3 c; float2 t = 0.25 / res; c.r = src.SampleLevel(linc, i.uv + v * ca, 0).r; c.b = src.SampleLevel(linc, i.uv - v * ca, 0).b; c.g = src.SampleLevel(linc, i.uv, 0).g;
    c += gE.SampleLevel(linc, i.uv, 0).rgb * 0.045; c *= 1.12; c = c * (2.51 * c + 0.03) / (c * (2.43 * c + 0.59) + 0.14);
    c = pow(saturate(c), 1 / 2.2); float l = dot(c, float3(0.3, 0.59, 0.11)); c = lerp(l, c, 1.08) ; c = lerp(c, c * c * (3 - 2 * c), 0.35); c += (1 - l) * float3(-0.004, 0.002, 0.014); c *= 1 - dot(v, v) * 0.55; return float4(saturate(c), l);
}
float4 psFxaa(FS i) : SV_Target {
    float2 t = 1 / res; float3 L = float3(0.299, 0.587, 0.114), m = src.SampleLevel(linc, i.uv, 0).rgb; float nw = dot(src.SampleLevel(linc, i.uv + float2(-1, -1) * t, 0).rgb, L), ne = dot(src.SampleLevel(linc, i.uv + float2(1, -1) * t, 0).rgb, L), sw = dot(src.SampleLevel(linc, i.uv + float2(-1, 1) * t, 0).rgb, L), se = dot(src.SampleLevel(linc, i.uv + t, 0).rgb, L), lm = dot(m, L);
    float mn = min(lm, min(min(nw, ne), min(sw, se))), mx = max(lm, max(max(nw, ne), max(sw, se))); if (mx - mn < max(0.03, mx * 0.09)) return float4(m, 1);
    float2 d = float2(-((nw + ne) - (sw + se)), (nw + sw) - (ne + se)); d = clamp(d / (min(abs(d.x), abs(d.y)) + max((nw + ne + sw + se) * 0.03125, 0.0078)), -8, 8) * t;
    float3 a = 0.5 * (src.SampleLevel(linc, i.uv - d / 6, 0).rgb + src.SampleLevel(linc, i.uv + d / 6, 0).rgb), b = a * 0.5 + 0.25 * (src.SampleLevel(linc, i.uv - d * 0.5, 0).rgb + src.SampleLevel(linc, i.uv + d * 0.5, 0).rgb); float lb = dot(b, L);
    return float4(lb < mn || lb > mx ? a : b, 1);
}
float4 psBlit(FS i) : SV_Target { float3 c = src.SampleLevel(linc, i.uv, 0).rgb * slice; if (i.uv.y > 0.994) c = i.uv.x < progress ? float3(0.78, 1.0, 0.24) : float3(0.04, 0.05, 0.09); return float4(c, 1); }
float4 psHud(FS i) : SV_Target { return src.SampleLevel(linc, i.uv, 0); }
