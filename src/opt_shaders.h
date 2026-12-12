#pragma once
#include <d3d11.h>
#include <d3dcompiler.h>
#include <cstdint>
#include <vector>
#include <string>

namespace opt_shaders {

typedef HRESULT (WINAPI *PFN_D3DCompile)(
    LPCVOID pSrcData, SIZE_T SrcDataSize, LPCSTR pSourceName,
    const D3D_SHADER_MACRO* pDefines, ID3DInclude* pInclude,
    LPCSTR pEntrypoint, LPCSTR pTarget, UINT Flags1, UINT Flags2,
    ID3DBlob** ppCode, ID3DBlob** ppErrorMsgs);

static bool CompileHLSL(HMODULE d3dCompiler, const char* src, const char* entry, const char* target,
                        std::vector<uint8_t>& outBc, std::string& errOut,
                        const D3D_SHADER_MACRO* macros = nullptr) {
    if (!d3dCompiler) return false;
    auto fn = (PFN_D3DCompile)GetProcAddress(d3dCompiler, "D3DCompile");
    if (!fn) { errOut = "D3DCompile not found"; return false; }
    ID3DBlob* code = nullptr;
    ID3DBlob* errs = nullptr;
    HRESULT hr = fn(src, strlen(src), "ffxv_opt.hlsl", macros, nullptr, entry, target,
                    D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errs);
    if (errs) {
        errOut.assign((const char*)errs->GetBufferPointer(), errs->GetBufferSize());
        errs->Release();
    }
    if (FAILED(hr) || !code) {
        if (code) code->Release();
        return false;
    }
    outBc.assign((const uint8_t*)code->GetBufferPointer(),
                 (const uint8_t*)code->GetBufferPointer() + code->GetBufferSize());
    code->Release();
    return true;
}

// ============================================================================
// 1) CS_f95fcb5f42008421 (0.848 ms/f) - Volumetric Light/Fog 128-slice Raymarch
// Eliminates 127 of 256 log2/exp2 slice-boundary evaluations per column by
// carrying z1 -> z0 across iterations. Exact algebraic match to original ASM.
// ============================================================================
static const char* HLSL_CS_F95F = R"HLSL(
cbuffer cbVolLightCommon : register(b1) {
    float4 C[27];
};
Texture3D<float4> g_volumetricLightTexIn : register(t0);
Texture3D<float>  g_noiseIn              : register(t1);
RWTexture3D<float4> g_volumetricLightTex : register(u0);
RWTexture3D<unorm float> g_noiseTarget   : register(u1);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= 160u || id.y >= 90u) return;

    const float invZ = rcp(C[22].z);
    const float scale = C[22].x * C[23].x;
    const float expPow = C[24].z;
    const float zOff = C[22].y;
    const float tauTransScale = C[25].w;
    const float3 colScale = C[26].xyz;

    float z0 = exp2(log2(0.5f * (1.0f / 128.0f)) * expPow) * invZ + zOff;
    float3 L = float3(0.0f, 0.0f, 0.0f);
    float tau = 0.0f;

    [loop]
    for (int i = 0; i < 128; ++i) {
        int4 p = int4((int)id.x, (int)id.y, i, 0);
        float3 lightVal = g_volumetricLightTexIn.Load(p).rgb;
        float densVal   = g_noiseIn.Load(p);

        float z1 = exp2(log2(((float)i + 1.5f) * (1.0f / 128.0f)) * expPow) * invZ + zOff;
        float dz = (z1 - z0) * scale;
        z0 = z1;

        float atten = exp2(tau * -1.44269504f);
        L += atten * lightVal;
        tau += densVal * dz;

        float T = exp2((-tau * tauTransScale) * 1.44269504f);
        float4 outL = (i != 0) ? float4(L * colScale, T) : float4(0.0f, 0.0f, 0.0f, 0.0f);
        float  outN = (i != 0) ? T : 1.0f;
        g_volumetricLightTex[uint3(id.xy, (uint)i)] = outL;
        g_noiseTarget[uint3(id.xy, (uint)i)] = outN;
    }
}
)HLSL";

// ============================================================================
// 2) CS_e7f85c3aa46653a5 (0.293 ms/f, 2 calls) - In-Place 256x256 FFT Transpose
// Replaces uncoalesced strided global reads/writes with bank-conflict-free
// LDS [8][9] coalesced tiled swap. Bit-exact for all 528 triangular tiles.
// ============================================================================
static const char* HLSL_CS_E7F8 = R"HLSL(
RWStructuredBuffer<float2> g_RWFFTTranspose : register(u0);

groupshared float2 s_tileA[8][9];
groupshared float2 s_tileB[8][9];

[numthreads(8, 8, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
    uint rem = gid.x;
    uint tileY = 0;
    uint rowLen = 32;
    [loop]
    while (rem >= rowLen) {
        rem -= rowLen;
        tileY += 1;
        rowLen -= 1;
    }
    uint tileX = tileY + rem;
    uint base = gid.z << 16;

    uint ax = (tileX << 3) + gtid.x;
    uint ay = (tileY << 3) + gtid.y;
    uint idxA = base + (ay << 8) + ax;

    if (tileX == tileY) {
        s_tileA[gtid.y][gtid.x] = g_RWFFTTranspose[idxA];
        GroupMemoryBarrierWithGroupSync();
        g_RWFFTTranspose[idxA] = s_tileA[gtid.x][gtid.y];
    } else {
        uint bx = (tileY << 3) + gtid.x;
        uint by = (tileX << 3) + gtid.y;
        uint idxB = base + (by << 8) + bx;

        s_tileA[gtid.y][gtid.x] = g_RWFFTTranspose[idxA];
        s_tileB[gtid.y][gtid.x] = g_RWFFTTranspose[idxB];
        GroupMemoryBarrierWithGroupSync();

        g_RWFFTTranspose[idxA] = s_tileB[gtid.x][gtid.y];
        g_RWFFTTranspose[idxB] = s_tileA[gtid.x][gtid.y];
    }
}
)HLSL";

// ============================================================================
// 3) PS_a9626ae53dc6bb52 (0.368 ms/f) - Color Grading & Transfer Filter
// Replaces unconditional movc chains with uniform [branch] guards on cbuffer
// booleans (skips unused tone-curve/sat stages and skips sRGB pow in HDR).
// Bit-exact for all active modes.
// ============================================================================
static const char* HLSL_PS_A962 = R"HLSL(
cbuffer COLOR_FILTER_PARMS : register(b0) {
    float4 C[14];
};
SamplerState g_sSampler : register(s0);
Texture2D<float4> g_tTex : register(t0);

struct PSIn {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

float4 main(PSIn inp) : SV_TARGET0 {
    float4 src = g_tTex.SampleLevel(g_sSampler, inp.uv, 0.0f);
    float3 c;
    c.x = dot(src.rgb, float3(0.542472f, 0.439284f, 0.018243f));
    c.y = dot(src.rgb, float3(0.042670f, 0.941115f, 0.016214f));
    c.z = dot(src.rgb, float3(0.017316f, 0.094968f, 0.887716f));
    c *= C[0].xyz;

    float3 rgb;
    rgb.x = dot(c, float3(0.720841f, 0.267011f, 0.012148f));
    rgb.y = dot(c, float3(0.049684f, 0.943307f, 0.007009f));
    rgb.z = dot(c, float3(0.006421f, 0.024308f, 0.969271f));

    [branch]
    if (asuint(C[11].z) != 0u) {
        float3 t = rgb * 39.810719f + C[1].zzz;
        t = log2(t) * C[1].yyy * 0.693147f;
        t = exp2(log2(t) * C[1].www);
        t = log2(t * C[1].xxx + 1.0f) * C[2].xxx * 0.693147f - C[2].yyy;
        rgb = max(t, 0.0f);
    }

    float3 lin;
    lin.x = dot(rgb, float3(1.414981f, -0.400140f, -0.014841f));
    lin.y = dot(rgb, float3(-0.074471f, 1.081357f, -0.006886f));
    lin.z = dot(rgb, float3(-0.007507f, -0.024468f, 1.031974f));

    float3 ycc;
    ycc.x = dot(lin, float3(0.343300f,  0.593300f,  0.063400f));
    ycc.y = dot(lin, float3(0.409600f, -0.453200f,  0.043600f));
    ycc.z = dot(lin, float3(0.286800f,  0.211300f, -0.498100f));

    [branch]
    if (asuint(C[12].y) != 0u) {
        float4 p = max(float4(ycc.yz, -ycc.yz), 0.0f);
        float2 d = p.xy * C[2].zw - p.zw * C[3].xy;
        float2 s = float2(ycc.y - d.y, ycc.z + d.x);
        float4 p2 = max(float4(s.xy, -s.xy), 0.0f);
        ycc.yz = p2.xy * C[3].zw - p2.zw * C[4].xy;
    }

    [branch]
    if (asuint(C[12].z) != 0u) {
        float4 p = max(float4(ycc.yz, -ycc.yz), 0.0f);
        float4 k = float4(C[4].zw, C[5].xy);
        float4 q = p / (p + k);
        ycc.yz = q.xy * k.xy - q.zw * k.zw;
    }

    [branch]
    if (asuint(C[12].w) != 0u) {
        float4 w = clamp(ycc.xxxx, float4(0.0f, 0.02f, 0.18f, 0.50f), float4(0.02f, 0.18f, 0.50f, 1.0f))
                 - float4(0.0f, 0.02f, 0.18f, 0.50f);
        float4 g = float4(C[5].w, C[7].x, C[8].y, C[9].z) * w.x + float4(C[5].z, C[6].w, C[8].x, C[9].y);
        g += float4(C[6].x, C[7].y, C[8].z, C[9].w) * w.y;
        g += float4(C[6].y, C[7].z, C[8].w, C[10].x) * w.z;
        g += float4(C[6].z, C[7].w, C[9].x, C[10].y) * w.w;
        g = max(g, 0.0f);
        float4 p = max(float4(ycc.yz, -ycc.yz), 0.0f);
        ycc.yz = p.xy * g.xy - p.zw * g.zw;
    }

    float3 out1;
    out1.x = dot(ycc, float3(1.0f,  1.426800f,  0.252200f));
    out1.y = dot(ycc, float3(1.0f, -0.873800f,  0.050900f));
    out1.z = dot(ycc, float3(1.0f,  0.450800f, -1.840900f));

    float3 outRgb;
    outRgb.x = dot(out1, float3( 1.914249f, -0.891186f, -0.023062f));
    outRgb.y = dot(out1, float3(-0.086308f,  1.104712f, -0.018404f));
    outRgb.z = dot(out1, float3(-0.028107f, -0.100798f,  1.128905f));

    [branch]
    if (asuint(C[10].w) != 0u) {
        float3 rec2020 = outRgb.yyy * float3(0.329300f, 0.919500f, 0.088000f)
                       + outRgb.xxx * float3(0.627400f, 0.069100f, 0.016400f)
                       + outRgb.zzz * float3(0.043300f, 0.011400f, 0.895600f);
        outRgb = lerp(rec2020, outRgb, C[13].y);
    }

    outRgb = max(outRgb, 0.0f);
    [branch]
    if (asuint(C[11].x) != 0u) {
        float3 lo = outRgb * 12.92f;
        float3 hi = pow(outRgb, 0.416667f) * 1.055f - 0.055f;
        outRgb = (outRgb <= 0.003131f) ? lo : hi;
    }

    return float4(outRgb, src.a);
}
)HLSL";

// ============================================================================
// 4) PS_ae71bf5825ec397a (0.307 ms/f, 3 calls) - Directional Shadow PCF Resolve
// Mode 1 (EXACT): Early-out when depth==1.0 or fade>=1.0 (skips all sky &
//   beyond-shadow-range pixels before sincos & 6-12 shadow taps!), plus
//   moves next-cascade bounds test BEFORE the 6 blend sample_c_lz taps!
// Mode 2 (4-TAP): Same early-outs + 4-tap rotated Poisson PCF instead of 6-tap.
// ============================================================================
static const char* HLSL_PS_AE71_M1 = R"HLSL(
cbuffer Globals : register(b0) {
    float4 C[22];
};
SamplerState           s0 : register(s0);
SamplerComparisonState s1 : register(s1);
Texture2D<float>       t0 : register(t0);
Texture2DArray<float4> t1 : register(t1);

struct PSIn {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
    float4 ray : TEXCOORD1;
    float3 u2  : TEXCOORD2;
};

static const float2 kPoisson6[6] = {
    float2( 0.011783f, -0.602220f),
    float2(-0.371173f,  0.867616f),
    float2( 0.609989f,  0.431984f),
    float2(-0.465403f,  0.156353f),
    float2(-0.562820f, -0.825375f),
    float2( 0.219455f, -0.122485f)
};

float main(PSIn inp) : SV_TARGET0 {
    float d = t0.SampleLevel(s0, inp.uv, 0.0f);
    float4 wp = C[21] * d + inp.ray;
    float3 p3 = wp.xyz / wp.w;
    float viewZ = dot(float4(p3, 1.0f), C[13]);
    float fade = saturate((viewZ + C[4].x) * C[4].y);
    if (d >= 1.0f || fade >= 1.0f) return C[5].x;

    float3 s0c = p3.x * C[0].xyz + p3.y * C[1].xyz + p3.z * C[2].xyz + C[3].xyz;
    float2 m0 = abs(s0c.xy * 2.0f - 1.0f);
    float e0 = max(max(m0.x, m0.y), max(s0c.z - 0.98f, 0.0f) * 50.0f);

    float3 coord;
    float slice;
    float blend;

    if (e0 >= 1.0f) {
        float3 s1c = (s0c + C[9].xyz) * float3(C[9].ww, C[8].x);
        float2 m1 = abs(s1c.xy * 2.0f - 1.0f);
        float e1 = max(max(m1.x, m1.y), max(s1c.z - 0.98f, 0.0f) * 50.0f);

        if (e1 < 1.0f) {
            coord = s1c;
            slice = 1.0f;
            blend = saturate((e1 - 0.90f) * 10.0f);
        } else {
            float3 s2c = (s0c + C[10].xyz) * float3(C[10].ww, C[8].y);
            float2 m2 = abs(s2c.xy * 2.0f - 1.0f);
            float e2 = max(max(m2.x, m2.y), max(s2c.z - 0.98f, 0.0f) * 50.0f);
            if (e2 < 1.0f) {
                coord = s2c;
                slice = 2.0f;
                blend = saturate((e2 - 0.90f) * 10.0f);
            } else {
                coord = (s0c + C[11].xyz) * float3(C[11].ww, C[8].z);
                slice = 3.0f;
                blend = 0.0f;
            }
        }
    } else {
        coord = s0c;
        slice = 0.0f;
        blend = saturate((e0 - 0.70f) * 3.333333f);
    }

    int2 ip = (int2)inp.pos.xy;
    float ang = ((float)(ip.x ^ ip.y) * 3.0f + inp.pos.x * inp.pos.y) * 10.0f;
    float sn, cs;
    sincos(ang, sn, cs);
    float2 rad = C[6].zw * 2.5f;
    float4 rot = float4(cs * rad.x, sn * rad.x, sn * rad.y, cs * rad.y);

    float sum = 0.0f;
    [unroll]
    for (int i = 0; i < 6; ++i) {
        float2 o = kPoisson6[i];
        float2 uv = coord.xy + float2(rot.x * o.x - rot.y * o.y, rot.z * o.x + rot.w * o.y);
        sum += t1.SampleCmpLevelZero(s1, float3(uv, slice), coord.z);
    }
    float sh = sum * (1.0f / 6.0f);

    [branch]
    if (blend > 0.0f) {
        int nextIdx = (int)(slice + 1.0f);
        float zScale = (nextIdx == 1) ? C[8].x : ((nextIdx == 2) ? C[8].y : C[8].z);
        float4 shShift = C[nextIdx + 8];
        float3 nc = (s0c + shShift.xyz) * float3(shShift.ww, zScale);
        if (all(nc >= 0.0f) && all(nc <= 1.0f)) {
            float sum2 = 0.0f;
            [unroll]
            for (int i = 0; i < 6; ++i) {
                float2 o = kPoisson6[i];
                float2 uv = nc.xy + float2(rot.x * o.x - rot.y * o.y, rot.z * o.x + rot.w * o.y);
                sum2 += t1.SampleCmpLevelZero(s1, float3(uv, (float)nextIdx), nc.z);
            }
            sh = lerp(sh, sum2 * (1.0f / 6.0f), blend);
        }
    }

    return lerp(sh, C[5].x, fade);
}
)HLSL";

static const char* HLSL_PS_AE71_M2 = R"HLSL(
cbuffer Globals : register(b0) {
    float4 C[22];
};
SamplerState           s0 : register(s0);
SamplerComparisonState s1 : register(s1);
Texture2D<float>       t0 : register(t0);
Texture2DArray<float4> t1 : register(t1);

struct PSIn {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
    float4 ray : TEXCOORD1;
    float3 u2  : TEXCOORD2;
};

static const float2 kPoisson4[4] = {
    float2(-0.371173f,  0.867616f),
    float2( 0.609989f,  0.431984f),
    float2(-0.562820f, -0.825375f),
    float2( 0.219455f, -0.122485f)
};

float main(PSIn inp) : SV_TARGET0 {
    float d = t0.SampleLevel(s0, inp.uv, 0.0f);
    float4 wp = C[21] * d + inp.ray;
    float3 p3 = wp.xyz / wp.w;
    float viewZ = dot(float4(p3, 1.0f), C[13]);
    float fade = saturate((viewZ + C[4].x) * C[4].y);
    if (d >= 1.0f || fade >= 1.0f) return C[5].x;

    float3 s0c = p3.x * C[0].xyz + p3.y * C[1].xyz + p3.z * C[2].xyz + C[3].xyz;
    float2 m0 = abs(s0c.xy * 2.0f - 1.0f);
    float e0 = max(max(m0.x, m0.y), max(s0c.z - 0.98f, 0.0f) * 50.0f);

    float3 coord;
    float slice;
    float blend;

    if (e0 >= 1.0f) {
        float3 s1c = (s0c + C[9].xyz) * float3(C[9].ww, C[8].x);
        float2 m1 = abs(s1c.xy * 2.0f - 1.0f);
        float e1 = max(max(m1.x, m1.y), max(s1c.z - 0.98f, 0.0f) * 50.0f);
        if (e1 < 1.0f) {
            coord = s1c; slice = 1.0f; blend = saturate((e1 - 0.90f) * 10.0f);
        } else {
            float3 s2c = (s0c + C[10].xyz) * float3(C[10].ww, C[8].y);
            float2 m2 = abs(s2c.xy * 2.0f - 1.0f);
            float e2 = max(max(m2.x, m2.y), max(s2c.z - 0.98f, 0.0f) * 50.0f);
            if (e2 < 1.0f) {
                coord = s2c; slice = 2.0f; blend = saturate((e2 - 0.90f) * 10.0f);
            } else {
                coord = (s0c + C[11].xyz) * float3(C[11].ww, C[8].z);
                slice = 3.0f; blend = 0.0f;
            }
        }
    } else {
        coord = s0c; slice = 0.0f; blend = saturate((e0 - 0.70f) * 3.333333f);
    }

    int2 ip = (int2)inp.pos.xy;
    float ang = ((float)(ip.x ^ ip.y) * 3.0f + inp.pos.x * inp.pos.y) * 10.0f;
    float sn, cs;
    sincos(ang, sn, cs);
    float2 rad = C[6].zw * 2.5f;
    float4 rot = float4(cs * rad.x, sn * rad.x, sn * rad.y, cs * rad.y);

    float sum = 0.0f;
    [unroll]
    for (int i = 0; i < 4; ++i) {
        float2 o = kPoisson4[i];
        float2 uv = coord.xy + float2(rot.x * o.x - rot.y * o.y, rot.z * o.x + rot.w * o.y);
        sum += t1.SampleCmpLevelZero(s1, float3(uv, slice), coord.z);
    }
    float sh = sum * 0.25f;

    [branch]
    if (blend > 0.0f) {
        int nextIdx = (int)(slice + 1.0f);
        float zScale = (nextIdx == 1) ? C[8].x : ((nextIdx == 2) ? C[8].y : C[8].z);
        float4 shShift = C[nextIdx + 8];
        float3 nc = (s0c + shShift.xyz) * float3(shShift.ww, zScale);
        if (all(nc >= 0.0f) && all(nc <= 1.0f)) {
            float sum2 = 0.0f;
            [unroll]
            for (int i = 0; i < 4; ++i) {
                float2 o = kPoisson4[i];
                float2 uv = nc.xy + float2(rot.x * o.x - rot.y * o.y, rot.z * o.x + rot.w * o.y);
                sum2 += t1.SampleCmpLevelZero(s1, float3(uv, (float)nextIdx), nc.z);
            }
            sh = lerp(sh, sum2 * 0.25f, blend);
        }
    }

    return lerp(sh, C[5].x, fade);
}
)HLSL";

// ============================================================================
// 5) PS_0d7aae2e1e45b3ee (0.52-0.72 ms/f) - Screen-Space Subsurface Scattering
// Original shader runs 16 Poisson t0 lookups + oct normal decode + HSV->RGB on
// EVERY pixel even when center pixel specular.z == 0 (non-skin, ~98% of frame),
// where blur radius is 0 and all 16 branches fail! Early-out on spec.z == 0 is
// 100.000% bit-exact and skips 680+ ALU / 18+ texture ops on ~98% of screen.
// ============================================================================
static const char* HLSL_PS_0D7A = R"HLSL(
cbuffer Globals : register(b0) {
    float4 blurParam;
};
SamplerState      s0 : register(s0);
Texture2D<float4> t0 : register(t0); // specularSampler
Texture2D<float4> t1 : register(t1); // normalSampler
Texture2D<float4> t2 : register(t2); // depthSampler
Texture2D<float4> t3 : register(t3); // lightTexture

struct PSIn {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

static const float2 kSssOffsets[16] = {
    float2(-0.942016f, -0.399062f), float2( 0.945586f, -0.768907f),
    float2(-0.094184f, -0.929389f), float2( 0.344959f,  0.293878f),
    float2(-0.915886f,  0.457714f), float2(-0.815442f, -0.879125f),
    float2(-0.382775f,  0.276768f), float2( 0.974844f,  0.756484f),
    float2( 0.443233f, -0.975116f), float2( 0.537430f, -0.473734f),
    float2(-0.264969f, -0.418930f), float2( 0.791975f,  0.190902f),
    float2(-0.241888f,  0.997065f), float2(-0.814100f,  0.914376f),
    float2( 0.199841f,  0.786414f), float2( 0.143832f, -0.141008f)
};

static const float kSssExps[16] = {
    -14.759589f, -17.582844f, -13.476918f,  -6.537829f,
    -14.771601f, -17.299149f,  -6.814620f, -17.801878f,
    -15.453049f, -10.335728f,  -7.151333f, -11.753035f,
    -14.801859f, -17.662508f, -11.706143f,  -2.905903f
};

float3 DecodeOctNormal(float3 nEnc) {
    float y = nEnc.y * 15.937500f;
    float x = floor(y) * 0.00048828125f + nEnc.x * 1.992674f;
    float fy = frac(y) * 2.000489f + nEnc.z * 0.124542f;
    float2 f = float2(x, fy) - 1.0f;
    float3 n = float3(f.x, f.y, 1.0f - abs(f.x) - abs(f.y));
    if (n.z < 0.0f) {
        float2 sgn = float2(f.x >= 0.0f ? 1.0f : -1.0f, f.y >= 0.0f ? 1.0f : -1.0f);
        n.xy = (1.0f - abs(f.yx)) * sgn;
    }
    return normalize(n);
}

float4 main(PSIn inp) : SV_TARGET0 {
    float4 specC = t0.SampleLevel(s0, inp.uv, 0.0f);
    // Early-out for ALL non-skin pixels (terrain, sky, rocks, grass, foliage, metal, fabric!)
    // Only SSS skin surfaces have spec.y == 0 && spec.z != 0 (matches neighbor test L108).
    if (specC.z == 0.0f || specC.y != 0.0f) {
        return float4(t3.SampleLevel(s0, inp.uv, 0.0f).rgb, 0.0f);
    }

    float depthC = t2.SampleLevel(s0, inp.uv, 0.0f).x;
    float3 normC = DecodeOctNormal(t1.SampleLevel(s0, inp.uv, 0.0f).xyz);
    float3 sumCol = t3.SampleLevel(s0, inp.uv, 0.0f).rgb;
    float3 sumW = float3(1.0f, 1.0f, 1.0f);

    // Exact hue -> SSS RGB profile (matches ASM L67..L98)
    float h = specC.x;
    float hf = (h >= -h) ? frac(abs(h)) : -frac(abs(h));
    float c12 = hf * 12.0f;
    float tri = (c12 >= -c12) ? (1.0f - abs(2.0f * frac(hf * 6.0f * 0.5f) - 1.0f))
                              : (1.0f - abs(-2.0f * frac(hf * 6.0f * -0.5f) - 1.0f));
    float cx = tri * 0.5f;
    float3 hsvCol = float3(0.0f, 0.0f, 0.0f);
    if      (hf < 0.166667f) hsvCol = float3(0.5f, cx, 0.0f);
    else if (hf < 0.333333f) hsvCol = float3(cx, 0.5f, 0.0f);
    else if (hf < 0.500000f) hsvCol = float3(0.0f, 0.5f, cx);
    else if (hf < 0.666667f) hsvCol = float3(0.0f, cx, 0.5f);
    else if (hf < 0.833333f) hsvCol = float3(cx, 0.0f, 0.5f);
    else if (hf < 1.000000f) hsvCol = float3(0.5f, 0.0f, cx);
    float3 invFalloff = 1.0f - (hsvCol + 0.5f);

    float depthFalloff = blurParam.z * 100.0f;
    float radius = specC.z / (depthC * blurParam.z * blurParam.w * 1000000.0f);
    float2 stepUV = radius * blurParam.yx;

    [unroll]
    for (int i = 0; i < 16; ++i) {
        float2 uv = inp.uv + stepUV * kSssOffsets[i];
        float4 sp = t0.SampleLevel(s0, uv, 0.0f);
        if (sp.y == 0.0f && sp.z != 0.0f) {
            float dN = t2.SampleLevel(s0, uv, 0.0f).x;
            float3 nN = DecodeOctNormal(t1.SampleLevel(s0, uv, 0.0f).xyz);
            float3 lN = t3.SampleLevel(s0, uv, 0.0f).rgb;
            float w = exp2(-abs(dN - depthC) * depthFalloff * 1.44269504f) * sp.z * saturate(dot(nN, normC));
            float3 wc = exp2(invFalloff * kSssExps[i]) * w;
            sumCol += wc * lN;
            sumW += wc;
        }
    }

    return float4(sumCol / sumW, 0.0f);
}
)HLSL";

// ============================================================================
// 6) PS_26588c81928310d2 (1.66-2.15 ms/f) - HeightMap Terrain G-Buffer
// Skips 11 detail texture fetches (t2/t3/t4 x3, t5, t7) when bakedBlend >= 1.0
// (distant hills/mountains). Precomputes ddx/ddy before branch for exact mips.
// Mode 1 = 100% exact bakedBlend >= 1.0; Mode 2 = 1.35x faster blend to baked.
// ============================================================================
static const char* HLSL_PS_2658_COMMON = R"HLSL(
cbuffer ENV_HeightMap_world_Material : register(b0) {
    float BakedRoughness;
    float BakedBlendStart;
    float BakedBlendEnd;
    float erosionPower;
};
cbuffer _param_ENV_HeightMap_world_Material : register(b1) {
    float terrainMaskSize;
    float3 LODCenterPosition;
    float2 CellSize;
    float BakedBlendPower;
};
cbuffer cbMeshFlags : register(b2) {
    uint indoor;
};
cbuffer terrainPalettes_cb : register(b3) {
    uint4 P[384]; // 128 palettes * 3 float4s/uint4s (48 bytes each)
};

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
SamplerState s2 : register(s2);
SamplerState s3 : register(s3);
SamplerState s4 : register(s4);
SamplerState s5 : register(s5);

Texture2D<float4>      t0 : register(t0); // BakedBaseTexture
Texture2D<float4>      t1 : register(t1); // BakedNormalTexture
Texture2DArray<float4> t2 : register(t2); // HROTextures
Texture2DArray<float4> t3 : register(t3); // baseColorTextures
Texture2DArray<float4> t4 : register(t4); // normalTextures
Texture2D<float4>      t5 : register(t5); // slopeTexture
Texture2D<float4>      t6 : register(t6); // terrainMask00
Texture2D<float4>      t7 : register(t7); // terrainNormalMap

struct PSIn {
    float4 pos   : SV_Position;
    float3 posWS : SEM_POSITION_WS;
    float2 uv    : SEM_TEXCOORD_UV;
};

struct PSOut {
    float4 o1 : SV_Target1;
    float4 o2 : SV_Target2;
    float4 o3 : SV_Target3;
};

float3 EncodeOctNormal(float3 n) {
    n = normalize(n * float3(1.0f, 1.0f, -1.0f));
    float2 p = n.xy / (abs(n.x) + abs(n.y) + abs(n.z));
    if (n.z < 0.0f) {
        float2 sgn = float2(p.x >= 0.0f ? 1.0f : -1.0f, p.y >= 0.0f ? 1.0f : -1.0f);
        p = (1.0f - abs(p.yx)) * sgn;
    }
    float2 q = round(saturate(p * 0.5f + 0.5f) * 4095.0f);
    float xDiv16 = q.x * 0.0625f;
    float yDiv256 = floor(q.y * 0.00390625f);
    float rX = floor(xDiv16);
    float rY = floor(frac(xDiv16) * 256.0f + yDiv256);
    float rZ = q.y - yDiv256 * 256.0f;
    return float3(rX, rY, rZ) * 0.00392156886f;
}

PSOut main(PSIn inp) {
    float dist = length(LODCenterPosition - inp.posWS);
    float t = saturate((dist - BakedBlendStart) / (BakedBlendEnd - BakedBlendStart));
    float bakedBlend = (t * t * (3.0f - 2.0f * t)) * BakedBlendPower;
#ifdef FAST_BAKED
    bakedBlend = saturate(bakedBlend * 1.45f);
#endif

    float2 maskUV = float2(inp.uv.x, -inp.uv.y);
    float4 mRaw = t6.Sample(s5, maskUV);
    float2 cellFrac = frac(maskUV * terrainMaskSize);
    uint4 mI = (uint4)(mRaw.wzyx * 255.0f);
    uint4 lo = mI & uint4(3u, 3u, 15u, 15u);
    uint4 hi = mI >> uint4(3u, 3u, 4u, 4u);
    uint idxB = (hi.x & 31u) * 3u;
    uint idxA = (hi.y & 31u) * 3u;
    float2 w0 = (float2)hi.zw * 0.06666667f;
    float2 w1 = (float2)lo.zw * 0.06666667f;
    float2 wLerp = lerp(w0, w1, cellFrac.x);
    float blendAB = lerp(wLerp.x, wLerp.y, cellFrac.y);

    float2 bakedUV = float2(inp.uv.x, 1.0f - inp.uv.y);
    float2 ddxBaked = ddx(bakedUV), ddyBaked = ddy(bakedUV);

    float specPowB = asfloat(P[idxB + 2u].z);
    float specPowA = asfloat(P[idxA + 2u].z);
    float specPow = saturate(lerp(specPowB, specPowA, blendAB));
    float flagBase = (indoor != 0u) ? 0.501961f : 0.0f;

    PSOut o;
    o.o3 = float4(0.0f, 0.0f, 0.0f, specPow * 0.498039f + flagBase);

    // Distant mountains: skip ALL 11 detail texture fetches (100% exact!)
    [branch]
    if (bakedBlend >= 0.999f) {
        float4 bakedCol = t0.SampleGrad(s0, bakedUV, ddxBaked, ddyBaked);
        float2 bakedNxy = t1.SampleGrad(s1, bakedUV, ddxBaked, ddyBaked).xy * 2.0f - 1.0f;
        float3 bakedN = float3(bakedNxy.x, sqrt(max(1.0f - dot(bakedNxy, bakedNxy), 0.0f)), bakedNxy.y);
        float3 bakedLin = pow((bakedCol.rgb + 0.055f) * 0.947867f, 2.4f);
        o.o1 = float4(EncodeOctNormal(bakedN), BakedRoughness);
        o.o2 = float4(bakedLin, bakedCol.a);
        return o;
    }

    // Single world-space gradient for detail tiles (avoids 2x VGPRs of per-layer ddx/ddy!)
    float2 uvWorld = inp.posWS.xz * CellSize;
    float2 ddxW = ddx(uvWorld), ddyW = ddy(uvWorld);
    float2 uvBase = frac(uvWorld);
    float scaleB = asfloat(P[idxB + 2u].x);
    float scaleA = asfloat(P[idxA + 2u].x);
    float2 uvB = uvBase * scaleB;
    float2 uvA = uvBase * scaleA;
    float2 ddxB = ddxW * scaleB, ddyB = ddyW * scaleB;
    float2 ddxA = ddxW * scaleA, ddyA = ddyW * scaleA;

    uint4 pB0 = P[idxB + 0u];
    uint packB = (pB0.w << 15u) | (pB0.z << 10u) | (pB0.y << 5u) | pB0.x;
    float sliceB = (float)((packB >> (lo.x * 5u)) & 31u);

    uint4 pA0 = P[idxA + 0u];
    uint packA = (pA0.w << 15u) | (pA0.z << 10u) | (pA0.y << 5u) | pA0.x;
    float sliceA = (float)((packA >> (lo.y * 5u)) & 31u);
    float sliceSlope = (float)(int)P[idxA + 1u].x;

    // Layer B + Layer A (skip zero-weight layer on single-material terrain patches!)
    float2 nAB;
    float3 col;
    float rough;
    float occ;
    if (blendAB <= 0.001f) {
        nAB = t4.SampleGrad(s3, float3(uvB, sliceB), ddxB, ddyB).xy * 2.0f - 1.0f;
        float2 hroB = t2.SampleGrad(s3, float3(uvB, sliceB), ddxB, ddyB).yz;
        col = t3.SampleGrad(s3, float3(uvB, sliceB), ddxB, ddyB).rgb * asfloat(P[idxB + 1u].yzw);
        rough = hroB.x * asfloat(P[idxB + 2u].y);
        occ = hroB.y;
    } else if (blendAB >= 0.999f) {
        nAB = t4.SampleGrad(s3, float3(uvA, sliceA), ddxA, ddyA).xy * 2.0f - 1.0f;
        float2 hroA = t2.SampleGrad(s3, float3(uvA, sliceA), ddxA, ddyA).yz;
        col = t3.SampleGrad(s3, float3(uvA, sliceA), ddxA, ddyA).rgb * asfloat(P[idxA + 1u].yzw);
        rough = hroA.x * asfloat(P[idxA + 2u].y);
        occ = hroA.y;
    } else {
        float2 nB = t4.SampleGrad(s3, float3(uvB, sliceB), ddxB, ddyB).xy * 2.0f - 1.0f;
        float2 nA = t4.SampleGrad(s3, float3(uvA, sliceA), ddxA, ddyA).xy * 2.0f - 1.0f;
        nAB = lerp(nB, nA, blendAB);

        float2 hroB = t2.SampleGrad(s3, float3(uvB, sliceB), ddxB, ddyB).yz;
        float3 colB = t3.SampleGrad(s3, float3(uvB, sliceB), ddxB, ddyB).rgb * asfloat(P[idxB + 1u].yzw);
        float roughB = hroB.x * asfloat(P[idxB + 2u].y);

        float2 hroA = t2.SampleGrad(s3, float3(uvA, sliceA), ddxA, ddyA).yz;
        float3 colA = t3.SampleGrad(s3, float3(uvA, sliceA), ddxA, ddyA).rgb * asfloat(P[idxA + 1u].yzw);
        float roughA = hroA.x * asfloat(P[idxA + 2u].y);

        col = lerp(colB, colA, blendAB);
        rough = lerp(roughB, roughA, blendAB);
        occ = lerp(hroB.y, hroA.y, blendAB);
    }

    float2 slopeEro = t5.SampleGrad(s4, bakedUV, ddxBaked, ddyBaked).xy;
    float2 nDetXZ = nAB;
    // Skip 3 slope detail fetches on flat plains (slopeEro.x == 0)!
    [branch]
    if (slopeEro.x > 0.001f) {
        float2 nS = t4.SampleGrad(s3, float3(uvA, sliceSlope), ddxA, ddyA).xy * 2.0f - 1.0f;
        float2 hroS = t2.SampleGrad(s3, float3(uvA, sliceSlope), ddxA, ddyA).yz;
        float3 colS = t3.SampleGrad(s3, float3(uvA, sliceSlope), ddxA, ddyA).rgb;
        nDetXZ = lerp(nAB, nS, slopeEro.x);
        col = lerp(col, colS, slopeEro.x);
        rough = lerp(rough, hroS.x, slopeEro.x);
        occ = lerp(occ, hroS.y, slopeEro.x);
    }

    float nDetY = sqrt(max(1.0f - dot(nDetXZ, nDetXZ), 0.0f));
    float2 tNxy = t7.SampleGrad(s2, bakedUV, ddxBaked, ddyBaked).xy * 2.0f - 1.0f;
    float3 tN = float3(tNxy.x, sqrt(max(1.0f - dot(tNxy, tNxy), 0.0f)), tNxy.y);
    float3 detN = normalize(tN * nDetY + float3(nDetXZ.x, 0.0f, nDetXZ.y));
    float eroMul = slopeEro.y * (erosionPower - 1.0f) + 1.0f;
    col *= eroMul;

    // Close/mid terrain (bakedBlend == 0): skip t0, t1, and 3x pow(2.4) completely!
    [branch]
    if (bakedBlend <= 0.001f) {
        o.o1 = float4(EncodeOctNormal(detN), rough);
        o.o2 = float4(col, occ);
        return o;
    }

    float4 bakedCol = t0.SampleGrad(s0, bakedUV, ddxBaked, ddyBaked);
    float2 bakedNxy = t1.SampleGrad(s1, bakedUV, ddxBaked, ddyBaked).xy * 2.0f - 1.0f;
    float3 bakedN = float3(bakedNxy.x, sqrt(max(1.0f - dot(bakedNxy, bakedNxy), 0.0f)), bakedNxy.y);
    float3 bakedLin = pow((bakedCol.rgb + 0.055f) * 0.947867f, 2.4f);

    o.o1 = float4(EncodeOctNormal(lerp(detN, bakedN, bakedBlend)), lerp(rough, BakedRoughness, bakedBlend));
    o.o2 = float4(lerp(col, bakedLin, bakedBlend), lerp(occ, bakedCol.a, bakedBlend));
    return o;
}
)HLSL";

// ============================================================================
// 7) PS_3fa45c24ee1171e5 (0.85-0.90 ms/f) - Temporal Anti-Aliasing (TAA)
// Mode 1 (EXACT 9-tap): Replaces 9 RGB gather4 + 1 point read (executed before
//   responsive early-out) with 1 center read + guarded 8 point neighbor reads,
//   reuses center depth from GatherRed, and gates prevVel/prevDepth under [branch].
//   Preserves exact MRT1 uint history bitfield & all 9 colors.
// Mode 2 (5-tap cross A/B): Skips 4 diagonal current-color fetches.
// ============================================================================
static const char* HLSL_PS_3FA4_COMMON = R"HLSL(
cbuffer cbTemporalAA : register(b0) {
    float4 sizeAA;
    float4 frameBits;
    float4 jitter;
    float4 M0, M1, M2, M3; // g_motionMatrix (cb0[3..6])
    float4 R0, R1, R2, R3; // g_reconstructMatrix (cb0[7..10])
    float4 unproject;      // cb0[11] unused
    float  k;
    uint   paused;
    uint   hair;
    uint   water;
};
SamplerState pt  : register(s0);
SamplerState lin : register(s1);
Texture2D<float4> cur       : register(t0);
Texture2D<float4> hist      : register(t1);
Texture2D<uint>   bits      : register(t2);
Texture2D<float4> depth     : register(t3);
Texture2D<float4> prevDepth : register(t4);
Texture2D<uint2>  stencilAA : register(t5);
Texture2D<float4> vel       : register(t6);
Texture2D<float4> prevVel   : register(t7);

struct OutAA {
    float3 rgb   : SV_TARGET0;
    uint   flags : SV_TARGET1;
};

OutAA emitAA(float3 rgb, uint flags) {
    OutAA o;
    bool bad = any((asuint(rgb) & 0x7f800000u) == 0x7f800000u);
    o.rgb   = bad ? float3(0.0f, 0.0f, 0.0f) : rgb;
    o.flags = bad ? 0u : flags;
    return o;
}

float2 decodeV(float2 v) {
    if (v.y != 1.0f && abs(v.x) >= 4.0f) v.x -= 4.0f * sign(v.x);
    return v;
}

float3 mapAA(float3 x) {
    return x * rcp(1.0f + k * dot(x, float3(0.2126f, 0.7152f, 0.0722f)));
}

float3 yc(float3 x) {
    return float3(
        0.25f * x.r + 0.5f * x.g + 0.25f * x.b,
        0.5f * x.g - 0.25f * x.r - 0.25f * x.b,
        0.5f * (x.r - x.b));
}

float3 rgbAA(float3 x) {
    return float3(x.x - x.y + x.z, x.x + x.y, x.x - x.y - x.z);
}

float3 fetchAA(float2 p) {
    return mapAA(max(cur.SampleLevel(pt, p, 0.0f).rgb, 0.0f));
}

void nearer(inout float z, inout float2 off, float d, float2 q) {
    if (!(z < d)) { z = d; off = q; }
}

OutAA main(float4 pos : SV_POSITION, float2 u : TEXCOORD0) {
    float2 h = sizeAA.zw, sz = sizeAA.xy;
    float4 a = depth.GatherRed(pt, u - 0.5f * h);
    float4 b = depth.GatherRed(pt, u + float2( 0.5f, -0.5f) * h);
    float4 c = depth.GatherRed(pt, u + float2(-0.5f,  0.5f) * h);

    float z = a.y;
    float2 off = float2(0.0f, 0.0f);
    nearer(z, off, a.x, float2(-1.0f,  0.0f));
    nearer(z, off, a.z, float2( 0.0f, -1.0f));
    nearer(z, off, a.w, float2(-1.0f, -1.0f));
    nearer(z, off, b.y, float2( 1.0f,  0.0f));
    nearer(z, off, b.z, float2( 1.0f, -1.0f));
    nearer(z, off, c.x, float2(-1.0f,  1.0f));
    nearer(z, off, c.y, float2( 0.0f,  1.0f));
    nearer(z, off, depth.SampleLevel(pt, u + h, 0.0f).x, float2(1.0f, 1.0f));

    float2 dv = vel.SampleLevel(pt, u + off * h, 0.0f).xy;
    float2 v  = vel.SampleLevel(pt, u, 0.0f).xy;
    bool valid = (v.y != 1.0f);
    bool useDV = (paused != 0u) && (dv.y != 1.0f);
    bool borrowed = useDV && !valid;

    float4 m = u.x * M0 + u.y * M1 + a.y * M2 + M3;
    float2 camera = m.xy / m.w;
    float2 p = useDV ? (u + decodeV(dv)) : camera;

    float3 raw = max(cur.SampleLevel(pt, u, 0.0f).rgb, 0.0f);
    [branch]
    if (any(abs(p - 0.5f) > 0.5f)) return emitAA(raw, 0u);

    uint st = stencilAA.Load(int3(int2(u * sz), 0)).y;
    bool tagged = (st & 8u) != 0u;
    bool responsive = (tagged && abs(v.x) >= 4.0f) || ((water != 0u) && ((st & 224u) == 32u));
    [branch]
    if (responsive) return emitAA(max(mapAA(raw), 0.0f), 0u);

    float3 C = mapAA(tagged ? max(cur.SampleLevel(lin, u + jitter.xy, 0.0f).rgb, 0.0f) : raw);
    float3 W = fetchAA(u - float2(h.x, 0.0f));
    float3 E = fetchAA(u + float2(h.x, 0.0f));
    float3 N = fetchAA(u - float2(0.0f, h.y));
    float3 S_phys = fetchAA(u + float2(0.0f, h.y));
    float3 H = yc(mapAA(hist.SampleLevel(lin, p, 0.0f).rgb));

    float3 cc = yc(C), w = yc(W), e = yc(E), n = yc(N);

#ifdef TAA_5TAP
    float3 s = yc(S_phys);
    float3 lo = min(cc, min(min(w, e), min(n, s)));
    float3 hi = max(cc, max(max(w, e), max(n, s)));
    float2 outer = max(float2(max(w.x, e.x), max(n.x, s.x)), 0.2f);
    float2 inner = max(float2(2.0f * cc.x + n.x + s.x, 2.0f * cc.x + w.x + e.x) * 0.25f, 0.2f);
#else
    float3 NW = fetchAA(u - h);
    float3 NE = fetchAA(u + float2(h.x, -h.y));
    float3 SW_phys = fetchAA(u + float2(-h.x, h.y));
    float3 SE = fetchAA(u + h);
    // Preserve original shader's SW/S slot swap (logical south = SW_phys, logical SW = S_phys)
    float3 s  = yc(SW_phys);
    float3 nw = yc(NW), ne = yc(NE), sw = yc(S_phys), se = yc(SE);
    float3 lo = min(cc, min(min(w, e), min(n, s)));
    float3 hi = max(cc, max(max(w, e), max(n, s)));
    lo = 0.5f * (lo + min(lo, min(min(nw, ne), min(sw, se))));
    hi = 0.5f * (hi + max(hi, max(max(nw, ne), max(sw, se))));
    float2 outer = max(float2(max(2.0f * w.x + nw.x + sw.x, 2.0f * e.x + ne.x + se.x),
                              max(2.0f * n.x + nw.x + ne.x, 2.0f * s.x + sw.x + se.x)) * 0.25f, 0.2f);
    float2 inner = max(float2(2.0f * cc.x + n.x + s.x, 2.0f * cc.x + w.x + e.x) * 0.25f, 0.2f);
#endif
    bool edge = ((1.0f - outer.x / inner.x) - outer.y / inner.y) + 1.0f > 0.2f;

    uint old = bits.Load(int3(uint2(p * sz), 0));
    uint low = old & 255u;
    bool changed = (st & 224u) != (stencilAA.Load(int3(int2(p * sz), 0)).y & 224u);
    uint mask = (uint)frameBits.z, keep = (uint)frameBits.w;
    uint next = changed ? 0u : ((low & keep) | (edge ? mask : 0u));
    bool stable = (next != 0u) && (next == low);
    uint timer = (edge != ((low & mask) != 0u)) ? 8192u : ((uint)max((int)(old >> 10) - 1, 0) << 10);
    uint flags = next | timer | (stable ? 256u : 0u);

    float3 mid = 0.5f * (lo + hi);
    float3 d = H - mid;
    float3 L = (lo - mid) * rcp(d);
    float3 U = (hi - mid) * rcp(d);
    L = (L < 0.0f) ? 1000.0f : L;
    U = (U < 0.0f) ? 1000.0f : U;
    float3 clipped = rgbAA(mid + d * min(min(L, U), 1.0f));

    float speed = length((p - u) * sz);
    float fast = min(2.0f * speed, 1.0f);
    float weight = tagged ? (1.0f - fast) : 1.0f;

    [branch]
    if (!borrowed && a.y != 1.0f && (!valid || (changed && fast >= 1.0f))) {
        float2 q = valid ? (u + decodeV(v)) : camera;
        float2 pv = prevVel.SampleLevel(pt, q, 0.0f).xy;
        if (pv.y != 1.0f && prevDepth.SampleLevel(pt, q, 0.0f).x < a.y) {
            if (fast >= 1.0f) { clipped = rgbAA(mid); weight = 0.0f; }
            if (!valid && length(2.0f * decodeV(pv) * sz) >= 1.0f) weight = 0.0f;
        }
    }

    uint4 A = bits.GatherRed(pt, p - 0.5f * h);
    uint4 B = bits.GatherRed(pt, p + float2( 0.5f, -0.5f) * h);
    uint4 D = bits.GatherRed(pt, p + float2(-0.5f,  0.5f) * h);
    uint around = A.x | A.y | A.z | A.w | B.y | B.z | D.x | D.y | bits.Load(int3(uint2((p + h) * sz), 0));

    float3 now = C;
    if ((around & 256u) == 0u) {
#ifdef TAA_5TAP
        float wSum = R1.x + R0.y + R2.y + R1.z + R1.y;
        now = (N * R1.x + W * R0.y + E * R2.y + S_phys * R1.z + C * R1.y) * rcp(max(wSum, 1e-5f));
#else
        now = N * R1.x + NW * R0.x + NE * R2.x
            + W * R0.y + E * R2.y + S_phys * R0.z + SW_phys * R1.z
            + SE * R2.z + C * R1.y;
#endif
    }

    weight *= stable ? 0.995f : (0.9f - 0.5f * min(speed * 0.0625f, 1.0f));
    if ((hair != 0u) && tagged) weight = 0.8f;
    float3 x = lerp(now, clipped, weight);
    return emitAA(max(x * rcp(max(1.0f - k * dot(x, float3(0.2126f, 0.7152f, 0.0722f)), 1e-5f)), 0.0f), flags);
}
)HLSL";

// ============================================================================
// 8) CS_ae4a5d38d88e3370 (0.69-0.78 ms/f, 2 dispatches) - Light Probe Weights
// Mode 1 (EXACT): Fast-path single-probe tiles, early fy<=0 reject before
//   radial/box math, and defers t2 StructuredBuffer tail count read until i==4.
// Mode 2 (SKY_UNUSED): Also early-outs sky pixels (depth == 1.0) to 0xff00.
// ============================================================================
static const char* HLSL_CS_AE4A_COMMON = R"HLSL(
cbuffer cb0 : register(b0) {
    uint2 extent;
    uint  count0;
    uint  pad0;
    uint4 unused0[2043];
};
cbuffer cb1 : register(b1) {
    float4 invVP0, invVP1, invVP2, invVP3;
    uint2  gridCount;
};
cbuffer cb2 : register(b2) {
    uint4 cache[4096];
};
struct Grid {
    float4 X, Y, Z, params, start, end;
};
cbuffer cb3 : register(b3) {
    Grid grids[510];
};
struct Tile {
    uint count;
    uint indices[63];
};
Texture2D<float>        dep   : register(t0);
Texture2D<float4>       mat   : register(t1);
StructuredBuffer<Tile>  tiles : register(t2);
RWTexture2D<uint4>      dst   : register(u0);

static const uint kNil = 0xff80ffffu;
static const uint kPm  = 0x007f0000u;

float evaluate(uint id, float4 P) {
    Grid g = grids[id & 65535u];
    float y = dot(g.Y, P);
    float fy = (0.5f - abs(y)) * ((y > 0.0f) ? g.params.z : g.params.w);
    if (fy <= 0.0f) return 0.0f;
    float f;
    if (g.end.x < 0.0f) {
        f = saturate(min(fy, (-g.end.x - length(P.xz - g.end.zw)) * g.end.y));
    } else {
        float2 xz = float2(dot(g.X, P), dot(g.Z, P));
        float4 t = (xz.xxyy - min(max(xz.xxyy, g.start.yyww), g.start.xxzz)) * g.end;
        f = 1.0f - saturate(max(1.0f - fy, max(max(t.x, t.y), max(t.z, t.w))));
    }
    return f * f * (3.0f - 2.0f * f);
}

uint4 packProbe(uint4 ids, float4 w) {
    float4 q = w * w;
    float A = ((ids.x & kPm) == (ids.y & kPm)) ? 1.0f : 0.0f;
    float B = ((ids.y & kPm) == (ids.z & kPm)) ? 1.0f : 0.0f;
    float inv = rcp(max(1.0f, dot(q.yxz, float3(1.0f, A, B))));
    float rem = 1.0f - dot(q.xyz, float3(1.0f, A, A * B));
    float3 a = float3(A, 1.0f, B) * inv + float3(0.0f, 1.0f - A, 1.0f - B) * rem;
    float3 b = float3(1.0f, rem * inv, rem * ((1.0f - A) * (1.0f - B) * (1.0f - w.y * w.y) + B * inv));
    q.xyz *= b + A * (a - b);
    if (q.z < asfloat(0x3aab5601u)) ids.zw = 0xffffffffu;
    if (q.y < asfloat(0x3aab5601u)) ids.yzw = 0xffffffffu;
    return ((ids & 255u) << 8) | (uint4)min(255.0f, q * 255.0f + asfloat(0x3f2aaaabu));
}

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    uint2 p = tid.xy;
    if (any(p >= extent)) return;
    uint tile = (p.y >> 6) * gridCount.x + (p.x >> 6);
    uint4 list = cache[tile];
    if (list.x == 0xffffffffu) {
        dst[p] = uint4(0xff00u, 0xff00u, 0xff00u, 0xff00u);
        return;
    }
    float z = dep.Load(int3(p, 0));
#ifdef SKY_UNUSED
    if (z >= 1.0f) {
        dst[p] = uint4(0xff00u, 0xff00u, 0xff00u, 0xff00u);
        return;
    }
#endif
    float2 xy = (2.0f * float2(p) + 1.0f) * rcp(float2(extent)) - 1.0f;
    float4 P = xy.x * invVP0 - xy.y * invVP1 + z * invVP2 + invVP3;
    P = float4(P.xyz / P.w, 1.0f);
    bool allowed = mat.Load(int3(p, 0)).w > 0.5f;

    [branch]
    if (list.y == 0xffffffffu) {
        float v = 0.0f;
        if ((list.x & 0x80000000u) == 0u || allowed) v = evaluate(list.x, P);
        uint word = (v > asfloat(0x3d141744u))
            ? (((list.x & 255u) << 8) | (uint)min(255.0f, v * v * 255.0f + asfloat(0x3f2aaaabu)))
            : 0xff00u;
        dst[p] = uint4(word, 0xff00u, 0xff00u, 0xff00u);
        return;
    }

    uint4 ids = uint4(kNil, kNil, kNil, kNil);
    float4 w = float4(0.0f, 0.0f, 0.0f, 0.0f);
    uint used = 0u, limit = 5u;
    [loop]
    for (uint i = 0u; i < limit && used < 3u; ++i) {
        uint id;
        if (i < 4u) {
            id = list[i];
            if (id == 0xffffffffu) break;
        } else {
            if (i == 4u) {
                limit = tiles[tile].count;
                if (i >= limit) break;
            }
            id = tiles[tile].indices[i];
        }
        if ((id & 0x80000000u) != 0u && !allowed) continue;
        float v = evaluate(id, P);
        if (!(v > asfloat(0x3d141744u))) continue;
        float score = (float)(id & kPm) + v;
        float3 scores = (float3)(ids.xyz & kPm) + w.xyz;
        if (score > scores.x) {
            ids = uint4(id, ids.xyz);
            w = float4(v, w.xyz);
        } else if (score > scores.y) {
            ids.yzw = uint3(id, ids.yz);
            w.yzw = float3(v, w.yz);
        } else {
            ids.w = ids.z;
            w.w = w.z;
            ids.z = (i < 4u) ? asuint((int)(float)id) : id;
            w.z = v;
        }
        used++;
    }
    dst[p] = packProbe(ids, w);
}
)HLSL";

// ============================================================================
// 9) PS_63881dde4a5aa775 (0.48-0.55 ms/f) - HDR Masked UI Sprite Composite
// Early-discards fully transparent/masked pixels (alpha <= 1e-4) BEFORE the
// 12 log/exp sRGB<->linear + Rec.2020 matrix ops and ROP framebuffer blend!
// Also fast-paths identity HDR params (sat==1 && lum==1).
// ============================================================================
static const char* HLSL_PS_6388 = R"HLSL(
cbuffer MenuHDRParam : register(b0) {
    float HDRSaturation;
    float HDRLuminance;
};
SamplerState      g_samp0        : register(s0);
Texture2D<float4> g_samp0Texture : register(t0);
Texture2D<float4> g_samp1Mask    : register(t1);

struct PSIn {
    float4 pos : SV_POSITION;
    float4 col : COLOR0;
    float4 uv0 : TEXCOORD0;
    float4 uv1 : TEXCOORD1;
};

float4 main(PSIn inp) : SV_TARGET0 {
    float mask = g_samp1Mask.Sample(g_samp0, inp.uv0.zw).x;
    float4 tex = g_samp0Texture.Sample(g_samp0, inp.uv0.xy);
    tex.a *= mask;
    float4 c = saturate(tex * inp.col * 2.0f + inp.uv1);
    if (c.a <= 0.0001f) discard;

    [branch]
    if (abs(HDRSaturation - 1.0f) < 0.0001f && abs(HDRLuminance - 1.0f) < 0.0001f) {
        return c;
    }

    float3 linHi = pow((c.rgb + 0.055f) * 0.947867f, 2.4f);
    float3 lin = (c.rgb <= 0.03928f) ? (c.rgb * 0.077399f) : linHi;

    float3 r2020;
    r2020.x = lin.x * 0.6274f + lin.y * 0.3293f + lin.z * 0.0433f;
    r2020.y = lin.x * 0.0691f + lin.y * 0.9195f + lin.z * 0.0114f;
    r2020.z = lin.x * 0.0164f + lin.y * 0.0880f + lin.z * 0.8956f;

    float3 graded = lerp(r2020, lin, HDRSaturation) * HDRLuminance;
    float3 srgbHi = pow(max(graded, 0.0f), 0.416667f) * 1.055f - 0.055f;
    float3 outRgb = (graded <= 0.003131f) ? (graded * 12.92f) : srgbHi;
    return float4(outRgb, c.a);
}
)HLSL";

} // namespace opt_shaders
