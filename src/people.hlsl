// Pessoas do passeio: pele, cabelo e roupas pintados a partir da posição no corpo em repouso.
#include "scene.hlsl"
struct Bone { float4 x, y, z; };
StructuredBuffer<Bone> bones : register(t11);

struct BO {
    float4 pos : SV_Position; float3 w : W; float3 n : N; float3 q : Q;
    nointerpolation uint m : M; nointerpolation float4 col : C; nointerpolation float4 ext : E; nointerpolation float3 acc : A;
};
Bone boneOf(VI v) {
    uint base = (uint)v.r0.x, a = (v.m >> 8) & 15, b = (v.m >> 12) & 15; float k = ((v.m >> 16) & 255) / 255.0;
    Bone p = bones[base + a], q = bones[base + b]; p.x = lerp(p.x, q.x, k); p.y = lerp(p.y, q.y, k); p.z = lerp(p.z, q.z, k); return p;
}
float3 bent(Bone b, float4 p) { return float3(dot(b.x, p), dot(b.y, p), dot(b.z, p)); }
BO vsBody(VI v) {
    BO o; Bone b = boneOf(v); o.w = bent(b, float4(v.p, 1)); o.n = normalize(bent(b, float4(v.n, 0)));
    o.pos = mul(float4(o.w, 1), vp); o.q = v.p; o.m = v.m & 255; o.col = v.col; o.ext = v.ext; o.acc = v.r1.xyz; return o;
}
float4 vsBodyShadow(VI v) : SV_Position { return mul(float4(bent(boneOf(v), float4(v.p, 1)), 1), svp); }

float h31(float3 p) { p = frac(p * 0.1031); p += dot(p, p.zyx + 31.32); return frac((p.x + p.y) * p.z); }
float n3(float3 p) {
    float3 i = floor(p), f = p - i; f = f * f * (3 - 2 * f);
    return lerp(lerp(lerp(h31(i), h31(i + float3(1, 0, 0)), f.x), lerp(h31(i + float3(0, 1, 0)), h31(i + float3(1, 1, 0)), f.x), f.y),
                lerp(lerp(h31(i + float3(0, 0, 1)), h31(i + float3(1, 0, 1)), f.x), lerp(h31(i + float3(0, 1, 1)), h31(i + 1), f.x), f.y), f.z);
}
float band(float v, float c, float w) { return smoothstep(w, 0, abs(v - c)); }
// Relevo a partir de uma altura em metros, sem precisar de coordenadas de textura.
float3 bump(float3 w, float3 n, float h) {
    float3 dx = ddx(w), dy = ddy(w), r1 = cross(dy, n), r2 = cross(n, dx); float det = dot(dx, r1);
    float3 g = sign(det) * (ddx(h) * r1 + ddy(h) * r2); return normalize(abs(det) * n - g);
}
GB psBody(BO i) {
    float3 q = i.q, N = normalize(i.n), V = normalize(i.w - eye); if (dot(N, V) > 0.2) N = -N;
    float seed = i.ext.x, px = max(length(fwidth(q)), 1e-5), fine = saturate(1.4 - px / 0.0012), mid_ = saturate(1.4 - px / 0.008); int kind = (int)i.ext.y, head = (int)i.ext.z; bool woman = head == 4 || head == 7 || head == 9, hood = head < 2; float ao = 1;
    float3 alb = 0.1, em = 0; float rough = 0.7, metal = 0, h = 0;
    float wr = n3(q * float3(9, 5, 9) + seed) + 0.5 * n3(q * float3(21, 11, 21) + seed * 3);
    // Pregas: cristas finas e tortas, mais fortes onde o pano dobra.
    float3 fq = q + 0.05 * float3(n3(q * 11 + seed), n3(q * 9 + 7), n3(q * 10 + 3)); float ridge = 2 * n3(float3(fq.x * 15 + fq.y * 9, fq.y * 7 - fq.x * 5, fq.z * 13) + seed * 5) - 1; ridge = exp(-7 * ridge * ridge);
    switch (i.m) {
        case 0: {  // casaco
            float arm = smoothstep(0.165, 0.185, abs(q.x)), elbow = arm * band(q.y, 0.15, 0.13), pit = band(abs(q.x), 0.15, 0.07) * band(q.y, 0.30, 0.10), waist = (1 - arm) * band(q.y, 0.06, 0.12), skirt = (1 - arm) * smoothstep(-0.05, -0.30, q.y);
            alb = i.col.rgb * (0.80 + 0.28 * n3(q * 14 + seed)); rough = kind == 3 ? 0.42 : 0.74;
            h = (0.0060 * wr + 0.0125 * ridge * (0.35 + elbow + pit + 0.8 * waist)) * mid_ + 0.0050 * skirt * sin(atan2(q.x, q.z) * 13 + 5 * n3(q * float3(6, 2, 6) + seed)) * mid_; alb *= 1 - 0.38 * ridge * saturate(0.35 + elbow + pit + waist);
            if (kind == 3) { float r = frac(q.y / 0.062); h += 0.007 * sqrt(saturate(1 - pow(abs(r * 2 - 1), 3))) * mid_; alb *= lerp(1, 0.6, smoothstep(0.93, 1.0, abs(r * 2 - 1)) * mid_); }
            else { float2 t = float2(atan2(q.z, q.x) * 0.13 + q.x * 0.3, q.y) * 900; h += 0.00018 * sin(t.x) * sin(t.y) * fine; alb *= 1 + 0.10 * sin(t.x) * sin(t.y) * fine; }
            // Bolsos e costuras.
            if (q.z > 0.04 && arm < 0.5) { float2 b = float2(abs(q.x) - 0.105, q.y + (kind == 0 || kind == 2 || kind == 4 ? 0.115 : 0.03)); float e = max(abs(b.x) - 0.042, abs(b.y) - 0.012); alb *= 1 - 0.45 * band(e, 0, 0.0022) * mid_; h += 0.0016 * smoothstep(0.002, -0.002, e); }
            alb *= 1 - 0.30 * band(q.y, -0.083, 0.0015) * arm * mid_;
            break; }
        case 1: {  // calça
            bool jeans = kind == 1; bool cargo = kind >= 4; float ct = frac(seed * 11.3); alb = jeans ? float3(0.045, 0.070, 0.125) * (0.6 + 0.8 * n3(q * float3(18, 7, 18))) : cargo ? (ct < 0.4 ? 0.032 : ct < 0.7 ? float3(0.075, 0.080, 0.055) : float3(0.14, 0.12, 0.09)) : (0.02 + 0.32 * i.col.rgb) * 0.8; rough = 0.82;
            float knee = band(q.y, -0.45, 0.09) + band(q.y, -0.82, 0.07); h = (0.0050 * wr + 0.0120 * ridge * (0.30 + knee + band(q.y, -0.10, 0.10))) * mid_; alb *= 1 - 0.35 * ridge * saturate(0.3 + knee);
            if (jeans) { float tw = sin((q.x + q.z + q.y) * 2600); alb *= 1 + 0.18 * tw * fine; float s = band(q.z, 0.0, 0.0018) * step(0.02, abs(abs(q.x) - 0.092)); alb = lerp(alb, float3(0.35, 0.20, 0.06), s * 0.6 * mid_); }
            break; }
        case 2: {  // pele
            float t = frac(seed * 7.31); float3 tone = t < 0.25 ? float3(0.62, 0.40, 0.29) : t < 0.5 ? float3(0.50, 0.29, 0.18) : t < 0.7 ? float3(0.36, 0.19, 0.11) : t < 0.85 ? float3(0.20, 0.10, 0.06) : float3(0.68, 0.47, 0.37);
            alb = tone * (0.92 + 0.14 * n3(q * 60)); rough = 0.46; h = 0.00022 * n3(q * 900) * fine;
            float2 f = float2(q.x, q.y - 0.665); float ax = abs(f.x);
            if (q.y > 0.545 && q.z > 0.045) {
                float cheek = band(ax, 0.042, 0.026) * band(f.y, -0.020, 0.026); alb = lerp(alb, alb * float3(1.22, 0.80, 0.76), cheek * 0.75);
                alb = lerp(alb, alb * float3(1.10, 0.86, 0.84), band(f.x, 0, 0.012) * band(f.y, -0.027, 0.012));
                alb *= 1 - 0.75 * band(ax, 0.0072, 0.0040) * band(f.y, -0.0355, 0.0032);
                if (!woman) { float s = smoothstep(-0.028, -0.052, f.y) * smoothstep(0.075, 0.055, ax); alb *= lerp(1, 0.70 + 0.35 * n3(q * 1500) * fine, s * step(0.4, frac(seed * 3.7)) * 0.8); }
                // Lábios: arco em cima, cheio embaixo.
                float lw = 0.0235, u = ax / lw, top = -0.0575 + 0.0085 * (1 - u * u) * (1 - 0.28 * exp(-u * u * 40)), bot = -0.0575 - 0.0100 * (1 - u * u);
                float lip = smoothstep(-0.0008, 0.0008, top - f.y) * smoothstep(-0.0008, 0.0008, f.y - bot) * step(u, 1);
                float3 lc = woman ? lerp(float3(0.42, 0.05, 0.07), i.acc * 0.35 + 0.08, step(0.75, frac(seed * 5.1))) : tone * float3(0.86, 0.50, 0.48);
                alb = lerp(alb, lc, lip * 0.85); rough = lerp(rough, woman ? 0.22 : 0.40, lip); alb *= 1 - 0.70 * band(f.y, -0.0575 - 0.0012 * u, 0.0014) * step(u, 1.02);
                // Sobrancelhas.
                float bx = (ax - 0.0315) / 0.0185, by = f.y - (0.0235 + 0.0030 * (1 - bx * bx) - 0.0012 * bx), bt = (woman ? 0.0020 : 0.0034) * (1 - 0.55 * saturate(bx)); float br = smoothstep(bt + 0.0010, bt - 0.0008, abs(by)) * step(abs(bx), 1);
                alb = lerp(alb, float3(0.030, 0.020, 0.015), br * (0.70 + 0.30 * n3(float3(q.xy * 2200, 1)) * fine));
                // Olhos: contorno amendoado, íris, pupila e cílios.
                float ex = (ax - 0.0310) / 0.0142, arc = 1 - ex * ex, eu = 0.0050 + 0.0064 * arc, el = 0.0050 - 0.0046 * arc; float open = step(abs(ex), 1);
                float in_ = smoothstep(-0.0004, 0.0004, eu - f.y) * smoothstep(-0.0004, 0.0004, f.y - el) * open;
                float2 g = float2(f.x - sign(f.x) * 0.0310 - 0.0008 * sin(seed * 40), f.y - 0.0058); float r = length(g);
                float it = frac(seed * 9.7); float3 iris = it < 0.6 ? float3(0.10, 0.045, 0.018) : it < 0.8 ? float3(0.08, 0.16, 0.09) : float3(0.10, 0.22, 0.34);
                float3 eyec = lerp(float3(0.62, 0.58, 0.56) * (0.65 + 0.35 * arc), iris * (0.6 + 0.9 * smoothstep(0.002, 0.0055, r)), smoothstep(0.0062, 0.0057, r)); eyec *= smoothstep(0.0020, 0.0026, r) * 0.97 + 0.03; eyec = lerp(eyec, 0.02, smoothstep(0.0052, 0.0060, r) * smoothstep(0.0068, 0.0060, r));
                eyec *= lerp(0.45, 1, smoothstep(0.0, 0.0030, eu - f.y));
                alb = lerp(alb, eyec, in_); rough = lerp(rough, 0.05, in_); h *= 1 - in_; em += in_ * 0.35 * smoothstep(0.0013, 0.0008, length(g - float2(0.0018, 0.0022)));
                float lash = band(f.y, eu + 0.0003, woman ? 0.0019 : 0.0012) * step(abs(ex), 1.06); alb = lerp(alb, 0.012, lash * 0.92); alb *= 1 - 0.35 * band(f.y, el - 0.0004, 0.0012) * open;
                alb *= 1 - 0.28 * band(f.y, eu + 0.0052, 0.0016) * step(abs(ex), 1); alb *= 1 - 0.16 * band(ax, 0.031, 0.020) * band(f.y, 0.004, 0.016) * (1 - in_);
            }
            if (q.y < -0.20) { float n = band(abs(abs(q.x) - 0.2), 0.02, 0.03); alb *= 1 + 0.06 * n; }
            em += alb * 0.012;  // luz que atravessa a pele
            if (hood && q.y > 0.53) { alb = lerp(alb * 0.42, 0.010, smoothstep(0.70, 0.725, q.y)); em = 0; ao = 0.45; }  // na sombra do capuz
            break; }
        case 3: {  // cabelo
            float t = frac(seed * 4.17); alb = t < 0.45 ? float3(0.018, 0.014, 0.013) : t < 0.7 ? float3(0.060, 0.030, 0.016) : t < 0.82 ? float3(0.30, 0.19, 0.08) : t < 0.9 ? float3(0.22, 0.22, 0.23) : i.acc * 0.35 + 0.02;
            float a = atan2(q.x, q.z + 0.02), s = q.y > 0.70 && kind != 2 ? q.x * 9 : a; float st = n3(float3(s * 70, q.y * 14, seed)) * 0.6 + n3(float3(s * 190, q.y * 22, seed)) * 0.4;
            alb *= 0.55 + 0.95 * st; h = 0.0022 * st * mid_; rough = 0.58 + 0.2 * st; break; }
        case 4: alb = q.y > 0.5 ? 0.020 : kind == 1 ? float3(0.035, 0.037, 0.042) : kind == 2 ? float3(0.10, 0.045, 0.028) : float3(0.022, 0.020, 0.020); alb *= 0.8 + 0.4 * n3(q * 40); rough = 0.38; h = 0.0006 * n3(q * 260) * mid_ + 0.0020 * wr * mid_; break;
        case 5: if (head == 6 && q.y > 0.545) { alb = lerp(i.col.rgb, i.acc * 0.3, step(0.6, frac(seed * 3.3))) * 0.8 + 0.01; rough = 0.22; break; } {  // casco liso; o resto é tricô
            alb = lerp(i.acc, dot(i.acc, 0.33), 0.35) * 0.45; float k = sin((q.x * 0.7 + q.y) * 420) * sin((q.x - q.y * 0.4 + q.z) * 420); h = 0.0012 * k * mid_ + 0.004 * wr * mid_; alb *= 0.85 + 0.25 * k * mid_; rough = 0.88; break; }
        case 6: alb = float3(0.55, 0.52, 0.46); metal = 0.9; rough = 0.28; break;
        case 8: {  // visor: vidro escuro com uma linha de luz que percorre a peça
            float y = q.y - 0.665, x = atan2(q.x, q.z), wide = head == 6 ? 0.030 : 0.010; alb = 0.012 + i.acc * 0.03; metal = 0.6; rough = 0.07;
            float lit = step(0.35, frac(seed * 6.7)), line_ = band(y, head == 6 ? -0.006 : 0.010, 0.0022), scan = exp(-pow((frac(time * 0.22 + seed) * 4 - 2 - x) * 5, 2));
            em = i.acc * (0.02 + lit * line_ * (0.9 + 2.2 * scan) + 0.03 * band(y, 0.010, wide)); break; }
        case 9: {  // máscara
            float t = frac(seed * 8.23), y = q.y - 0.665, x = atan2(q.x, q.z), ax = abs(x); float3 base = t < 0.45 ? 0.022 : t < 0.62 ? 0.42 : t < 0.80 ? 0.09 + 0.10 * i.col.rgb : i.acc * 0.10 + 0.02; alb = base * (0.9 + 0.2 * n3(q * 60)); rough = 0.80;
            float pleat = sin((y + 0.02 * ax * ax) * 420) * smoothstep(1.0, 0.6, ax); bool sewn = frac(seed * 13.7) < 0.5; h = (sewn ? 0.0009 * pleat : -0.0016 * band(x, 0, 0.03)) * mid_ + 0.0014 * wr * mid_ + 0.00012 * sin(q.x * 2600) * sin(q.y * 2600) * fine;
            alb *= 1 - 0.4 * band(y, -0.010 - 0.012 * smoothstep(0.25, 1.0, ax), 0.0016) * mid_;
            if (t < 0.45 && frac(seed * 17.9) < 0.6) { float s = frac(seed * 23.1), v = s < 0.4 ? band(y, -0.052 - 0.030 * ax, 0.0017) * smoothstep(0.10, 0.16, ax) : s < 0.7 ? band(abs(y + 0.055), 0.012, 0.0014) * step(ax, 0.42) * step(0.5, frac(x * 14)) : band(abs(x), 0.55, 0.018) * step(abs(y + 0.045), 0.026); em = i.acc * v * 1.8; }
            if (hood) { alb *= 0.65; ao = 0.6; }
            break; }
        case 10: alb = i.col.rgb * 0.16; rough = 0.95; ao = 0.35; break;  // forro do capuz
        case 11: alb = 0.05; em = i.acc * 2.4; break;
        default: alb = kind == 1 || kind == 3 ? 0.45 : 0.03; rough = 0.7; break;
    }
    // Tecido e cabelo molhados onde a chuva bate.
    if (i.m != 2 && i.m != 3 && i.m != 8 && i.m != 10) { float wet = saturate(N.y) * 0.8; alb *= 1 - 0.30 * wet; rough = lerp(rough, 0.28, wet * 0.6); }
    GB o; o.a = float4(alb, metal); o.n = float4(bump(i.w, N, h), max(rough, 0.04)); o.e = float4(em, ao); return o;
}
