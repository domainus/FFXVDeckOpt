#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>
#include <xinput.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "dxbc_utils.h"
#include "opt_shaders.h"

// ============================================================================
// FFXVDeckOpt v2 - Low-Level D3D11 Profiler, Frame Tracer & Live Shader Optimizer
// Target: Final Fantasy XV Windows Edition (Steam Deck OLED, Proton/DXVK)
//
// Design:
//   - Chains cleanly to C:\windows\system32\d3d11.dll (Proton DXVK).
//   - In-place COM vtable hooks (zero COM wrapper indirection) so Lumenveil
//     (dxgi.dll), FSR 4.1.2 Lite (amdxc64.dll), Special K (dinput8.dll), and
//     MAKO (Vulkan layer) all see real DXVK COM pointers and coexist cleanly.
//   - Hooks BOTH Immediate AND Deferred ID3D11DeviceContext vtables (FFXV's
//     Luminous Engine records draws on multi-threaded deferred contexts and
//     submits them via ExecuteCommandList).
//   - Zero-overhead idle path; live commands via ffxv_opt_cmd.txt:
//       bench <frames>        : clean CPU/frame-time/API benchmark
//       profile <frames>      : hardware D3D11_QUERY_TIMESTAMP GPU pass profile
//                               + automatic DXBC & ASM dump of top 25 shaders
//       screenshot <tag>      : backbuffer BMP capture for A/B visual checks
//       status                : write quick status heartbeat
// ============================================================================

static HMODULE g_realD3D11 = nullptr;
static HMODULE g_d3dCompiler = nullptr;
static ID3D11Device* g_device = nullptr;
static ID3D11DeviceContext* g_immCtx = nullptr;
static IDXGISwapChain* g_swapChain = nullptr;

static std::mutex g_logMutex;
static FILE* g_logFile = nullptr;

static double NowMs() {
    static double invFreqMs = 0.0;
    if (invFreqMs == 0.0) {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        invFreqMs = 1000.0 / (double)f.QuadPart;
    }
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * invFreqMs;
}

static void EnsureOutDir() {
    CreateDirectoryA("Z:\\home\\deck\\ffxv_opt", nullptr);
}

static void Logf(const char* fmt, ...) {
    std::lock_guard<std::mutex> lk(g_logMutex);
    EnsureOutDir();
    if (!g_logFile) g_logFile = fopen("Z:\\home\\deck\\ffxv_opt\\ffxv_opt.log", "w");
    if (!g_logFile) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_logFile, fmt, ap);
    va_end(ap);
    fflush(g_logFile);
}

static uint64_t HashFNV1a(const void* data, SIZE_T len) {
    const uint8_t* p = (const uint8_t*)data;
    uint64_t h = 14695981039346656037ULL;
    for (SIZE_T i = 0; i < len; ++i) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static bool PatchVtable(void* obj, size_t idx, void* hook, void** orig) {
    if (!obj) return false;
    void** vt = *(void***)obj;
    if (!vt || vt[idx] == hook) return false;
    DWORD oldProt = 0;
    if (!VirtualProtect(&vt[idx], sizeof(void*), PAGE_EXECUTE_READWRITE, &oldProt)) return false;
    if (orig && !*orig) *orig = vt[idx];
    vt[idx] = hook;
    DWORD tmp = 0;
    VirtualProtect(&vt[idx], sizeof(void*), oldProt, &tmp);
    return true;
}

// ============================================================================
// Resource & Shader Metadata Registries
// ============================================================================
struct ShaderMeta {
    char kind = '?';  // 'P', 'C', 'V'
    uint64_t hash = 0;
    std::vector<uint8_t> bytecode;
};

struct Tex2DMeta {
    UINT w = 0, h = 0, d = 1, mips = 1, arraySize = 1;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    UINT bindFlags = 0;
};

struct OptConfig {
    std::atomic<int> f95f{0};      // 1 = HLSL boundary-reuse volumetric integration (exact)
    std::atomic<int> e7f8{0};      // 1 = HLSL LDS [8][9] coalesced FFT transpose (exact)
    std::atomic<int> bffa{0};      // 1 = clouds 24-72, 2 = 20-52, 3 = 20-52 + v6 M1 zero-density skip
    std::atomic<int> a962{0};      // 1 = HLSL uniform-branched color grading + HDR sRGB skip (exact)
    std::atomic<int> ae71{0};      // 1 = HLSL 6-tap early-out, 2 = HLSL 4-tap early-out
    std::atomic<int> sss_0d7a{0};  // 1 = HLSL SSSS non-skin early-out (spec.y!=0 || spec.z==0)
    std::atomic<int> ter_2658{0};  // 1 = HLSL zero-weight guarded terrain (exact), 2 = 1.45x fast baked
    std::atomic<int> sao_a635{0};  // 1 = DXBC half-sample normalized temporal SAO
    std::atomic<int> taa_3fa4{0};  // 1 = HLSL exact 9-tap TAA, 2 = HLSL 5-tap cross TAA
    std::atomic<int> prb_ae4a{0};  // 1/2 = HLSL (regressed), 3 = v6 DXBC in-place fy>0 (0 extra temps, bit-exact)
    std::atomic<int> ssr_1b60{0};  // 1 = DXBC exact-order alpha-first temporal SSR reorder
    std::atomic<int> ssr_70e2{0};  // 1 = DXBC 1.5x water SSR stride, 2 = 2.0x stride
    std::atomic<int> wat_9a9a{0};  // 1=PCF, 2=+M1(foam), 3=+M1+M3(SSR), 4=+M1+M2(prb), 5=+M1+M3+M4(wave), 6=+M6(fog)
    std::atomic<int> char_v6{0};   // 1 = v6 M1 blood/dirt skip, 2 = v6 M2 + stone/sweat skip (a6d7/0f77/cb97)
    std::atomic<int> ocn_f42b{0};  // 1 = v6 M4 distant wave skip, 2 = v6 M5 LightweightMode bypass
    std::atomic<int> fog_d92a{0};  // 1 = v6 M6 1-tap trilinear 3D fog composite
    std::atomic<int> ui_6388{0};   // 1 = HLSL UI HDR alpha==0 early-discard + identity fast-path
    std::atomic<int> ui_res{0};    // 0 = disabled (breaks minimap pos when non-zero)
    std::atomic<int> csm{0};       // 1 = stagger far directional shadow cascades (C2 1/2-rate, C3 1/4-rate)
    std::atomic<int> nullps{0};    // 1 = NULL PS on DSV-only 9fff draws
    std::atomic<int> state{0};     // 1 = filter redundant shaders, 2 = + IA/OM/RS state objects
    std::atomic<int> vol_rate{1};  // 1 = full rate, 2..4 = 1/N-rate 3D volumetric fog froxels
    std::atomic<int> sky_rate{1};  // 1 = full rate, 4 = 1/4-rate persistent sky cubemap + SH
    std::atomic<int> fft_rate{1};  // 1 = full rate, 2 = 1/2-rate self-contained ocean 2D FFT
};
static OptConfig g_opt;
static std::atomic<int> g_cadenceWarmup{30};

struct OptShaderVariants {
    ID3D11PixelShader* ps[8] = {};
    ID3D11ComputeShader* cs[5] = {};
};

static std::mutex g_resMutex;
static std::unordered_map<const void*, ShaderMeta> g_shaders;
static std::unordered_map<uint64_t, ShaderMeta> g_shadersByHash;
static std::unordered_map<const void*, OptShaderVariants> g_optVariants;
static std::unordered_map<const void*, Tex2DMeta> g_tex2d;
static std::unordered_map<const void*, Tex2DMeta> g_viewTex;       // RTV/DSV/UAV/SRV -> Tex meta
static std::unordered_map<const void*, const void*> g_viewRes;     // View -> underlying ID3D11Resource*
static std::unordered_map<const void*, int> g_csmDsvSlice;         // CSM DSV -> cascade slice 0..3
static std::unordered_set<const void*> g_uiMaskTexs;               // Downscaled 1920x1080->1280x720 R8 UI mask tex
static std::unordered_set<const void*> g_uiMaskRtvs;               // RTVs targeting downscaled UI mask tex
static std::atomic<bool> g_hasUiMaskScaled{false};

static bool LookupIsUiMaskRtv(ID3D11RenderTargetView* rtv) {
    if (!rtv || !g_hasUiMaskScaled.load(std::memory_order_relaxed)) return false;
    std::lock_guard<std::mutex> lk(g_resMutex);
    return g_uiMaskRtvs.count(rtv) != 0;
}

static int LookupCsmSlice(ID3D11DepthStencilView* dsv) {
    if (!dsv) return -1;
    std::lock_guard<std::mutex> lk(g_resMutex);
    auto it = g_csmDsvSlice.find(dsv);
    return (it != g_csmDsvSlice.end()) ? it->second : -1;
}

static std::string DescribeResPtr(const void* res) {
    if (!res) return "null";
    std::lock_guard<std::mutex> lk(g_resMutex);
    char buf[96];
    auto it = g_tex2d.find(res);
    if (it != g_tex2d.end()) {
        if (it->second.d > 1)
            snprintf(buf, sizeof(buf), "%p(%ux%ux%u f%u)", res, it->second.w, it->second.h, it->second.d, (unsigned)it->second.fmt);
        else
            snprintf(buf, sizeof(buf), "%p(%ux%u a%u f%u)", res, it->second.w, it->second.h, it->second.arraySize, (unsigned)it->second.fmt);
        return buf;
    }
    snprintf(buf, sizeof(buf), "%p(buf)", res);
    return buf;
}

static std::string DescribeViewPtr(const void* view) {
    if (!view) return "null";
    const void* res = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_resMutex);
        auto it = g_viewRes.find(view);
        if (it != g_viewRes.end()) res = it->second;
    }
    if (res) return DescribeResPtr(res);
    char buf[48];
    snprintf(buf, sizeof(buf), "v:%p", view);
    return buf;
}

static uint64_t LookupShaderHash(const void* ptr) {
    if (!ptr) return 0;
    std::lock_guard<std::mutex> lk(g_resMutex);
    auto it = g_shaders.find(ptr);
    return (it != g_shaders.end()) ? it->second.hash : 0;
}

static ID3D11PixelShader* ResolveOptPS(ID3D11PixelShader* orig, uint64_t& outHash) {
    outHash = 0;
    if (!orig) return nullptr;
    std::lock_guard<std::mutex> lk(g_resMutex);
    auto it = g_shaders.find(orig);
    if (it != g_shaders.end()) outHash = it->second.hash;
    int sel = 0;
    if (outHash == 0xa9626ae53dc6bb52ULL) sel = g_opt.a962.load(std::memory_order_relaxed);
    else if (outHash == 0xae71bf5825ec397aULL) sel = g_opt.ae71.load(std::memory_order_relaxed);
    else if (outHash == 0x0d7aae2e1e45b3eeULL) sel = g_opt.sss_0d7a.load(std::memory_order_relaxed);
    else if (outHash == 0x26588c81928310d2ULL) sel = g_opt.ter_2658.load(std::memory_order_relaxed);
    else if (outHash == 0xa63544fc32285a78ULL) sel = g_opt.sao_a635.load(std::memory_order_relaxed);
    else if (outHash == 0x3fa45c24ee1171e5ULL) sel = g_opt.taa_3fa4.load(std::memory_order_relaxed);
    else if (outHash == 0x1b60ae04e009c09fULL) sel = g_opt.ssr_1b60.load(std::memory_order_relaxed);
    else if (outHash == 0x70e2253a8c6b65e6ULL) sel = g_opt.ssr_70e2.load(std::memory_order_relaxed);
    else if (outHash == 0x9a9ac3e109d5fc3dULL) sel = g_opt.wat_9a9a.load(std::memory_order_relaxed);
    else if (outHash == 0xa6d73581576e1034ULL || outHash == 0x0f778138d2cdb427ULL || outHash == 0xcb97acfa8e7133e0ULL)
        sel = g_opt.char_v6.load(std::memory_order_relaxed);
    else if (outHash == 0xf42b54c35ba5fd5eULL) sel = g_opt.ocn_f42b.load(std::memory_order_relaxed);
    else if (outHash == 0xd92abbacc48d054bULL) sel = g_opt.fog_d92a.load(std::memory_order_relaxed);
    else if (outHash == 0x63881dde4a5aa775ULL) sel = g_opt.ui_6388.load(std::memory_order_relaxed);
    if (sel > 0 && sel < 8) {
        auto vit = g_optVariants.find(orig);
        if (vit != g_optVariants.end() && vit->second.ps[sel]) return vit->second.ps[sel];
    }
    return orig;
}

static ID3D11ComputeShader* ResolveOptCS(ID3D11ComputeShader* orig, uint64_t& outHash) {
    outHash = 0;
    if (!orig) return nullptr;
    std::lock_guard<std::mutex> lk(g_resMutex);
    auto it = g_shaders.find(orig);
    if (it != g_shaders.end()) outHash = it->second.hash;
    int sel = 0;
    if (outHash == 0xf95fcb5f42008421ULL) sel = g_opt.f95f.load(std::memory_order_relaxed);
    else if (outHash == 0xe7f85c3aa46653a5ULL) sel = g_opt.e7f8.load(std::memory_order_relaxed);
    else if (outHash == 0xbffa24871e119bd0ULL) sel = g_opt.bffa.load(std::memory_order_relaxed);
    else if (outHash == 0xae4a5d38d88e3370ULL) sel = g_opt.prb_ae4a.load(std::memory_order_relaxed);
    if (sel > 0 && sel < 5) {
        auto vit = g_optVariants.find(orig);
        if (vit != g_optVariants.end() && vit->second.cs[sel]) return vit->second.cs[sel];
    }
    return orig;
}

static bool IsVolFogCS(uint64_t h) {
    return h == 0x8a4d09f9e3a30d0fULL || h == 0xf1f6d013c27462f8ULL ||
           h == 0xf5569863858f532aULL || h == 0xc873ee22deb6da81ULL ||
           h == 0xf95fcb5f42008421ULL;
}

static bool IsSkyCubeCS(uint64_t h) {
    return h == 0x546ef407629e4346ULL || h == 0x4991f85695146e74ULL ||
           h == 0x90006913b065e7ceULL || h == 0xef9323f4d1b6fd50ULL ||
           h == 0x01cd5577c17c8388ULL;
}

static bool IsOceanFftCS(uint64_t h) {
    return h == 0x30293253c5478c5eULL || h == 0x0b48ad8e980dfa69ULL ||
           h == 0xe7f85c3aa46653a5ULL;
}

static std::string LookupRTDesc(ID3D11RenderTargetView* rtv, ID3D11DepthStencilView* dsv) {
    std::lock_guard<std::mutex> lk(g_resMutex);
    char buf[64];
    if (rtv) {
        auto it = g_viewTex.find(rtv);
        if (it != g_viewTex.end()) {
            snprintf(buf, sizeof(buf), "%ux%u f%u", it->second.w, it->second.h, (unsigned)it->second.fmt);
            return buf;
        }
    }
    if (dsv) {
        auto it = g_viewTex.find(dsv);
        if (it != g_viewTex.end()) {
            snprintf(buf, sizeof(buf), "D:%ux%u f%u", it->second.w, it->second.h, (unsigned)it->second.fmt);
            return buf;
        }
    }
    return "-";
}

// ============================================================================
// Per-Context State (Immediate + Multi-Threaded Deferred Contexts)
// ============================================================================
struct CtxState {
    uint64_t psHash = 0;
    uint64_t csHash = 0;
    uint64_t vsHash = 0;
    ID3D11PixelShader* lastBoundPS = nullptr;
    ID3D11VertexShader* lastBoundVS = nullptr;
    ID3D11ComputeShader* lastBoundCS = nullptr;
    bool hasPS = false, hasVS = false, hasCS = false;
    ID3D11InputLayout* lastIL = nullptr;
    bool hasIL = false;
    D3D11_PRIMITIVE_TOPOLOGY lastTopo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    bool hasTopo = false;
    ID3D11BlendState* lastBlend = nullptr;
    FLOAT lastBlendFactor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    UINT lastSampleMask = 0xffffffffu;
    bool hasBlend = false;
    ID3D11DepthStencilState* lastDS = nullptr;
    UINT lastStencilRef = 0;
    bool hasDS = false;
    ID3D11RasterizerState* lastRS = nullptr;
    bool hasRS = false;

    ID3D11RenderTargetView* rtv0 = nullptr;
    ID3D11DepthStencilView* dsv = nullptr;
    int dsvCsmSlice = -1;
    bool isUiMaskRT = false;
    UINT rawVpCount = 0;
    D3D11_VIEWPORT rawVps[16] = {};
    UINT rawScCount = 0;
    D3D11_RECT rawSc[16] = {};
    ID3D11ShaderResourceView* csSRVs[8] = {};
    ID3D11UnorderedAccessView* csUAVs[4] = {};
    uint32_t vpW = 0, vpH = 0;
    // Deferred command list tracking
    uint32_t draws = 0;
    uint32_t dispatches = 0;
    std::unordered_map<uint64_t, uint32_t> psCounts;
    std::unordered_map<uint64_t, uint32_t> csCounts;
    std::string lastRT;
};

struct CmdListMeta {
    uint32_t draws = 0;
    uint32_t dispatches = 0;
    uint64_t dominantHash = 0;
    char dominantKind = 'L'; // 'P', 'C', or 'L'
    uint32_t dominantCount = 0;
    std::string rtDesc;
};

static std::mutex g_ctxMutex;
static std::unordered_map<ID3D11DeviceContext*, CtxState> g_defState;
static std::unordered_map<ID3D11CommandList*, CmdListMeta> g_cmdLists;
static CtxState g_immState;

static CtxState& GetDefStateLocked(ID3D11DeviceContext* ctx) {
    return g_defState[ctx];
}

// ============================================================================
// Profiler State & Hardware GPU Timestamp Query Ring
// ============================================================================
enum class ProfMode : int { Idle = 0, Bench = 1, GpuProfile = 2 };
static std::atomic<int> g_profMode{(int)ProfMode::Idle};
static int g_targetFrames = 0;
static int g_framesDone = 0;
static std::string g_screenshotTag;

struct PassAgg {
    double gpuMs = 0.0;
    uint64_t calls = 0;
    uint64_t subDraws = 0;
    uint64_t hash = 0;
    char kind = '?';
    std::string rtDesc;
    std::string label;
};

struct ApiCounters {
    uint64_t draws = 0, dispatches = 0, execCL = 0, stateSkipped = 0;
    uint64_t maps = 0, updateSubres = 0, copies = 0, clears = 0, flushes = 0, getData = 0;
    double mapMs = 0.0, updateSubresMs = 0.0, getDataMs = 0.0, flushMs = 0.0, execCLCpuMs = 0.0;
    double preDrawMs = 0.0, renderMs = 0.0;
};

struct FrameDetail {
    int idx = 0;
    double totalMs = 0.0, preDrawMs = 0.0, renderMs = 0.0, presentMs = 0.0;
    double mapMs = 0.0, updSubMs = 0.0;
    uint32_t draws = 0, maps = 0, updSubs = 0, creates = 0;
};

static std::vector<double> g_frameMs;
static std::vector<double> g_cpuMs;
static std::vector<double> g_presentWaitMs;
static std::vector<double> g_gpuFrameMs;
static std::vector<FrameDetail> g_frameDetails;
static FrameDetail g_curFrameDetail;
static std::atomic<uint32_t> g_frameCreates{0};
static ApiCounters g_api;
static std::unordered_map<std::string, PassAgg> g_passAgg;
static std::unordered_set<uint64_t> g_dumpedHashes;

// 1-frame ordered pass dependency tracer
static std::atomic<bool> g_traceRequested{false};
static bool g_tracingFrame = false;
static std::vector<std::string> g_traceLines;
struct TraceDrawCoalesce {
    bool active = false;
    uint64_t psHash = 0;
    uint64_t vsHash = 0;
    ID3D11RenderTargetView* rtv0 = nullptr;
    ID3D11DepthStencilView* dsv = nullptr;
    int dsvCsmSlice = -1;
    uint32_t vpW = 0, vpH = 0;
    uint32_t count = 0;
};
static TraceDrawCoalesce g_traceDraw;

static void FlushTraceDraw() {
    if (!g_traceDraw.active) return;
    char buf[320];
    std::string rtvS = g_traceDraw.rtv0 ? DescribeViewPtr(g_traceDraw.rtv0) : "null";
    std::string dsvS = g_traceDraw.dsv ? DescribeViewPtr(g_traceDraw.dsv) : "null";
    snprintf(buf, sizeof(buf), "DRAW x%-4u PS_%016llx VS_%016llx VP=%ux%u RTV0=%s DSV=%s",
             g_traceDraw.count, (unsigned long long)g_traceDraw.psHash, (unsigned long long)g_traceDraw.vsHash,
             g_traceDraw.vpW, g_traceDraw.vpH, rtvS.c_str(), dsvS.c_str());
    g_traceLines.emplace_back(buf);
    g_traceDraw = {};
}

static void TraceAddDraw() {
    if (!g_tracingFrame) return;
    if (g_traceDraw.active &&
        g_traceDraw.psHash == g_immState.psHash &&
        g_traceDraw.rtv0 == g_immState.rtv0 &&
        g_traceDraw.dsv == g_immState.dsv &&
        g_traceDraw.vpW == g_immState.vpW &&
        g_traceDraw.vpH == g_immState.vpH) {
        g_traceDraw.count++;
        return;
    }
    FlushTraceDraw();
    g_traceDraw.active = true;
    g_traceDraw.psHash = g_immState.psHash;
    g_traceDraw.vsHash = g_immState.vsHash;
    g_traceDraw.rtv0 = g_immState.rtv0;
    g_traceDraw.dsv = g_immState.dsv;
    g_traceDraw.vpW = g_immState.vpW;
    g_traceDraw.vpH = g_immState.vpH;
    g_traceDraw.count = 1;
}

static void TraceAddDispatch(UINT x, UINT y, UINT z, bool indirect) {
    if (!g_tracingFrame) return;
    FlushTraceDraw();
    std::string uavs, srvs;
    for (int i = 0; i < 4; ++i) {
        if (g_immState.csUAVs[i]) {
            if (!uavs.empty()) uavs += ",";
            uavs += "u" + std::to_string(i) + "=" + DescribeViewPtr(g_immState.csUAVs[i]);
        }
    }
    for (int i = 0; i < 4; ++i) {
        if (g_immState.csSRVs[i]) {
            if (!srvs.empty()) srvs += ",";
            srvs += "t" + std::to_string(i) + "=" + DescribeViewPtr(g_immState.csSRVs[i]);
        }
    }
    char buf[512];
    if (indirect)
        snprintf(buf, sizeof(buf), "DISP_IND    CS_%016llx UAV[%s] SRV[%s]",
                 (unsigned long long)g_immState.csHash, uavs.c_str(), srvs.c_str());
    else
        snprintf(buf, sizeof(buf), "DISP(%u,%u,%u) CS_%016llx UAV[%s] SRV[%s]",
                 x, y, z, (unsigned long long)g_immState.csHash, uavs.c_str(), srvs.c_str());
    g_traceLines.emplace_back(buf);
}

static void TraceAddOp(const char* kind, const std::string& detail) {
    if (!g_tracingFrame) return;
    FlushTraceDraw();
    g_traceLines.emplace_back(std::string(kind) + " " + detail);
}

static constexpr int QUERY_RING = 4;
static constexpr int MAX_GPU_EVENTS = 8192;

struct GpuEvent {
    std::string key;
    std::string label;
    std::string rtDesc;
    uint64_t hash = 0;
    char kind = '?';
    uint32_t subDraws = 1;
};

struct QueryFrame {
    ID3D11Query* disjoint = nullptr;
    ID3D11Query* frameStart = nullptr;
    ID3D11Query* frameEnd = nullptr;
    std::vector<ID3D11Query*> ts; // 2 * MAX_GPU_EVENTS
    std::vector<GpuEvent> events;
    bool active = false;
    bool pending = false;
};

static QueryFrame g_qframes[QUERY_RING];
static int g_qWriteIdx = 0;
static bool g_queriesInited = false;
static bool g_seenFirstDraw = false;
static double g_firstDrawMs = 0.0;
static double g_lastPresentEnter = 0.0;
static double g_lastPresentExit = 0.0;
static uint64_t g_totalFrames = 0;
static uint64_t g_liveFrameDraws = 0, g_liveFrameCL = 0;
static double g_liveLastTime = 0.0;
static uint64_t g_liveLastFrames = 0;

// ============================================================================
// Original Vtable Function Pointers
// ============================================================================
typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateTexture2D)(ID3D11Device*, const D3D11_TEXTURE2D_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Texture2D**);
typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateTexture3D)(ID3D11Device*, const D3D11_TEXTURE3D_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Texture3D**);
typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateSRV)(ID3D11Device*, ID3D11Resource*, const D3D11_SHADER_RESOURCE_VIEW_DESC*, ID3D11ShaderResourceView**);
typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateUAV)(ID3D11Device*, ID3D11Resource*, const D3D11_UNORDERED_ACCESS_VIEW_DESC*, ID3D11UnorderedAccessView**);
typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateRTV)(ID3D11Device*, ID3D11Resource*, const D3D11_RENDER_TARGET_VIEW_DESC*, ID3D11RenderTargetView**);
typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateDSV)(ID3D11Device*, ID3D11Resource*, const D3D11_DEPTH_STENCIL_VIEW_DESC*, ID3D11DepthStencilView**);
typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateVS)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11VertexShader**);
typedef HRESULT (STDMETHODCALLTYPE *PFN_CreatePS)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11PixelShader**);
typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateCS)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11ComputeShader**);
typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateDeferredContext)(ID3D11Device*, UINT, ID3D11DeviceContext**);

typedef void (STDMETHODCALLTYPE *PFN_PSSetShader)(ID3D11DeviceContext*, ID3D11PixelShader*, ID3D11ClassInstance* const*, UINT);
typedef void (STDMETHODCALLTYPE *PFN_VSSetShader)(ID3D11DeviceContext*, ID3D11VertexShader*, ID3D11ClassInstance* const*, UINT);
typedef void (STDMETHODCALLTYPE *PFN_CSSetShader)(ID3D11DeviceContext*, ID3D11ComputeShader*, ID3D11ClassInstance* const*, UINT);
typedef void (STDMETHODCALLTYPE *PFN_CSSetSRV)(ID3D11DeviceContext*, UINT, UINT, ID3D11ShaderResourceView* const*);
typedef void (STDMETHODCALLTYPE *PFN_CSSetUAV)(ID3D11DeviceContext*, UINT, UINT, ID3D11UnorderedAccessView* const*, const UINT*);
typedef void (STDMETHODCALLTYPE *PFN_ClearUAVUint)(ID3D11DeviceContext*, ID3D11UnorderedAccessView*, const UINT[4]);
typedef void (STDMETHODCALLTYPE *PFN_ClearUAVFloat)(ID3D11DeviceContext*, ID3D11UnorderedAccessView*, const FLOAT[4]);
typedef void (STDMETHODCALLTYPE *PFN_DrawIndexed)(ID3D11DeviceContext*, UINT, UINT, INT);
typedef void (STDMETHODCALLTYPE *PFN_Draw)(ID3D11DeviceContext*, UINT, UINT);
typedef HRESULT (STDMETHODCALLTYPE *PFN_Map)(ID3D11DeviceContext*, ID3D11Resource*, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE*);
typedef void (STDMETHODCALLTYPE *PFN_DrawIndexedInstanced)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT);
typedef void (STDMETHODCALLTYPE *PFN_DrawInstanced)(ID3D11DeviceContext*, UINT, UINT, UINT, UINT);
typedef HRESULT (STDMETHODCALLTYPE *PFN_GetData)(ID3D11DeviceContext*, ID3D11Asynchronous*, void*, UINT, UINT);
typedef void (STDMETHODCALLTYPE *PFN_OMSetRT)(ID3D11DeviceContext*, UINT, ID3D11RenderTargetView* const*, ID3D11DepthStencilView*);
typedef void (STDMETHODCALLTYPE *PFN_OMSetRTUAV)(ID3D11DeviceContext*, UINT, ID3D11RenderTargetView* const*, ID3D11DepthStencilView*, UINT, UINT, ID3D11UnorderedAccessView* const*, const UINT*);
typedef void (STDMETHODCALLTYPE *PFN_DrawIndexedInstancedIndirect)(ID3D11DeviceContext*, ID3D11Buffer*, UINT);
typedef void (STDMETHODCALLTYPE *PFN_DrawInstancedIndirect)(ID3D11DeviceContext*, ID3D11Buffer*, UINT);
typedef void (STDMETHODCALLTYPE *PFN_Dispatch)(ID3D11DeviceContext*, UINT, UINT, UINT);
typedef void (STDMETHODCALLTYPE *PFN_DispatchIndirect)(ID3D11DeviceContext*, ID3D11Buffer*, UINT);
typedef void (STDMETHODCALLTYPE *PFN_RSSetVP)(ID3D11DeviceContext*, UINT, const D3D11_VIEWPORT*);
typedef void (STDMETHODCALLTYPE *PFN_RSSetScissorRects)(ID3D11DeviceContext*, UINT, const D3D11_RECT*);
typedef void (STDMETHODCALLTYPE *PFN_IASetInputLayout)(ID3D11DeviceContext*, ID3D11InputLayout*);
typedef void (STDMETHODCALLTYPE *PFN_IASetPrimitiveTopology)(ID3D11DeviceContext*, D3D11_PRIMITIVE_TOPOLOGY);
typedef void (STDMETHODCALLTYPE *PFN_OMSetBlendState)(ID3D11DeviceContext*, ID3D11BlendState*, const FLOAT[4], UINT);
typedef void (STDMETHODCALLTYPE *PFN_OMSetDepthStencilState)(ID3D11DeviceContext*, ID3D11DepthStencilState*, UINT);
typedef void (STDMETHODCALLTYPE *PFN_RSSetState)(ID3D11DeviceContext*, ID3D11RasterizerState*);
typedef void (STDMETHODCALLTYPE *PFN_ClearState)(ID3D11DeviceContext*);
typedef void (STDMETHODCALLTYPE *PFN_CopySubres)(ID3D11DeviceContext*, ID3D11Resource*, UINT, UINT, UINT, UINT, ID3D11Resource*, UINT, const D3D11_BOX*);
typedef void (STDMETHODCALLTYPE *PFN_CopyRes)(ID3D11DeviceContext*, ID3D11Resource*, ID3D11Resource*);
typedef void (STDMETHODCALLTYPE *PFN_UpdateSubres)(ID3D11DeviceContext*, ID3D11Resource*, UINT, const D3D11_BOX*, const void*, UINT, UINT);
typedef void (STDMETHODCALLTYPE *PFN_ClearRTV)(ID3D11DeviceContext*, ID3D11RenderTargetView*, const FLOAT[4]);
typedef void (STDMETHODCALLTYPE *PFN_ClearDSV)(ID3D11DeviceContext*, ID3D11DepthStencilView*, UINT, FLOAT, UINT8);
typedef void (STDMETHODCALLTYPE *PFN_ExecuteCommandList)(ID3D11DeviceContext*, ID3D11CommandList*, BOOL);
typedef void (STDMETHODCALLTYPE *PFN_Flush)(ID3D11DeviceContext*);
typedef HRESULT (STDMETHODCALLTYPE *PFN_FinishCommandList)(ID3D11DeviceContext*, BOOL, ID3D11CommandList**);

typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateSwapChain)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateSwapChainForHwnd)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);
typedef HRESULT (STDMETHODCALLTYPE *PFN_Present)(IDXGISwapChain*, UINT, UINT);

static PFN_CreateTexture2D o_CreateTexture2D = nullptr;
static PFN_CreateTexture3D o_CreateTexture3D = nullptr;
static PFN_CreateSRV o_CreateSRV = nullptr;
static PFN_CreateUAV o_CreateUAV = nullptr;
static PFN_CreateRTV o_CreateRTV = nullptr;
static PFN_CreateDSV o_CreateDSV = nullptr;
static PFN_CreateVS o_CreateVS = nullptr;
static PFN_CreatePS o_CreatePS = nullptr;
static PFN_CreateCS o_CreateCS = nullptr;
static PFN_CreateDeferredContext o_CreateDeferredContext = nullptr;

// Immediate context originals
static PFN_PSSetShader o_PSSetShader = nullptr;
static PFN_VSSetShader o_VSSetShader = nullptr;
static PFN_CSSetShader o_CSSetShader = nullptr;
static PFN_CSSetSRV o_CSSetSRV = nullptr;
static PFN_CSSetUAV o_CSSetUAV = nullptr;
static PFN_ClearUAVUint o_ClearUAVUint = nullptr;
static PFN_ClearUAVFloat o_ClearUAVFloat = nullptr;
static PFN_DrawIndexed o_DrawIndexed = nullptr;
static PFN_Draw o_Draw = nullptr;
static PFN_Map o_Map = nullptr;
static PFN_DrawIndexedInstanced o_DrawIndexedInstanced = nullptr;
static PFN_DrawInstanced o_DrawInstanced = nullptr;
static PFN_GetData o_GetData = nullptr;
static PFN_OMSetRT o_OMSetRT = nullptr;
static PFN_OMSetRTUAV o_OMSetRTUAV = nullptr;
static PFN_DrawIndexedInstancedIndirect o_DrawIndexedInstancedIndirect = nullptr;
static PFN_DrawInstancedIndirect o_DrawInstancedIndirect = nullptr;
static PFN_Dispatch o_Dispatch = nullptr;
static PFN_DispatchIndirect o_DispatchIndirect = nullptr;
static PFN_RSSetVP o_RSSetVP = nullptr;
static PFN_RSSetScissorRects o_RSSetScissorRects = nullptr;
static PFN_IASetInputLayout o_IASetInputLayout = nullptr;
static PFN_IASetPrimitiveTopology o_IASetPrimitiveTopology = nullptr;
static PFN_OMSetBlendState o_OMSetBlendState = nullptr;
static PFN_OMSetDepthStencilState o_OMSetDepthStencilState = nullptr;
static PFN_RSSetState o_RSSetState = nullptr;
static PFN_ClearState o_ClearState = nullptr;

static inline void InvalidateImmStateCache() {
    g_immState.lastBoundPS = nullptr; g_immState.hasPS = false;
    g_immState.lastBoundVS = nullptr; g_immState.hasVS = false;
    g_immState.lastBoundCS = nullptr; g_immState.hasCS = false;
    g_immState.lastIL = nullptr;      g_immState.hasIL = false;
    g_immState.lastTopo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED; g_immState.hasTopo = false;
    g_immState.lastBlend = nullptr;   g_immState.hasBlend = false;
    g_immState.lastDS = nullptr;      g_immState.hasDS = false;
    g_immState.lastRS = nullptr;      g_immState.hasRS = false;
}
static PFN_CopySubres o_CopySubres = nullptr;
static PFN_CopyRes o_CopyRes = nullptr;
static PFN_UpdateSubres o_UpdateSubres = nullptr;
static PFN_ClearRTV o_ClearRTV = nullptr;
static PFN_ClearDSV o_ClearDSV = nullptr;
static PFN_ExecuteCommandList o_ExecuteCommandList = nullptr;
static PFN_Flush o_Flush = nullptr;

// Deferred context originals (separate vtable in DXVK!)
static PFN_PSSetShader o_Def_PSSetShader = nullptr;
static PFN_VSSetShader o_Def_VSSetShader = nullptr;
static PFN_CSSetShader o_Def_CSSetShader = nullptr;
static PFN_DrawIndexed o_Def_DrawIndexed = nullptr;
static PFN_Draw o_Def_Draw = nullptr;
static PFN_DrawIndexedInstanced o_Def_DrawIndexedInstanced = nullptr;
static PFN_DrawInstanced o_Def_DrawInstanced = nullptr;
static PFN_DrawIndexedInstancedIndirect o_Def_DrawIndexedInstancedIndirect = nullptr;
static PFN_DrawInstancedIndirect o_Def_DrawInstancedIndirect = nullptr;
static PFN_Dispatch o_Def_Dispatch = nullptr;
static PFN_DispatchIndirect o_Def_DispatchIndirect = nullptr;
static PFN_OMSetRT o_Def_OMSetRT = nullptr;
static PFN_OMSetRTUAV o_Def_OMSetRTUAV = nullptr;
static PFN_FinishCommandList o_Def_FinishCommandList = nullptr;

static PFN_CreateSwapChain o_CreateSwapChain = nullptr;
static PFN_CreateSwapChainForHwnd o_CreateSwapChainForHwnd = nullptr;
static PFN_Present o_Present = nullptr;
static std::unordered_map<void**, PFN_Present> g_origPresentByVt;
static thread_local int t_presentDepth = 0;

// ============================================================================
// GPU Query Management & DXBC Dumping
// ============================================================================
static void EnsureQueries(ID3D11Device* dev) {
    if (g_queriesInited || !dev) return;
    D3D11_QUERY_DESC qdDisj = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
    D3D11_QUERY_DESC qdTs   = { D3D11_QUERY_TIMESTAMP, 0 };
    for (int i = 0; i < QUERY_RING; ++i) {
        dev->CreateQuery(&qdDisj, &g_qframes[i].disjoint);
        dev->CreateQuery(&qdTs, &g_qframes[i].frameStart);
        dev->CreateQuery(&qdTs, &g_qframes[i].frameEnd);
        g_qframes[i].ts.resize(MAX_GPU_EVENTS * 2, nullptr);
        for (int j = 0; j < MAX_GPU_EVENTS * 2; ++j) {
            dev->CreateQuery(&qdTs, &g_qframes[i].ts[j]);
        }
        g_qframes[i].events.reserve(MAX_GPU_EVENTS);
    }
    g_queriesInited = true;
    Logf("[PROF] Initialized %d GPU timestamp query rings (%d events/frame)\n", QUERY_RING, MAX_GPU_EVENTS);
}

static int BeginGpuEvent(ID3D11DeviceContext* ctx, const char* key, const char* label, const std::string& rtDesc, uint64_t hash, char kind, uint32_t subDraws = 1) {
    if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::GpuProfile || ctx != g_immCtx) return -1;
    QueryFrame& qf = g_qframes[g_qWriteIdx];
    if (!qf.active || (int)qf.events.size() >= MAX_GPU_EVENTS) return -1;
    int idx = (int)qf.events.size();
    qf.events.push_back({ key, label, rtDesc, hash, kind, subDraws });
    ctx->End(qf.ts[idx * 2]);
    return idx;
}

static void EndGpuEvent(ID3D11DeviceContext* ctx, int idx) {
    if (idx < 0) return;
    QueryFrame& qf = g_qframes[g_qWriteIdx];
    if (qf.active && idx < MAX_GPU_EVENTS) ctx->End(qf.ts[idx * 2 + 1]);
}

static void ConsumeQueryFrame(ID3D11DeviceContext* ctx, QueryFrame& qf) {
    if (!qf.pending || !qf.disjoint) return;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disj{};
    // Wait briefly if needed to collect completed ring frame
    for (int spin = 0; spin < 200; ++spin) {
        HRESULT hr = o_GetData ? o_GetData(ctx, qf.disjoint, &disj, sizeof(disj), 0)
                               : ctx->GetData(qf.disjoint, &disj, sizeof(disj), 0);
        if (hr == S_OK) break;
        if (spin == 199) { qf.pending = false; qf.events.clear(); return; }
        Sleep(1);
    }
    if (!disj.Disjoint && disj.Frequency > 0) {
        double toMs = 1000.0 / (double)disj.Frequency;
        UINT64 fs = 0, fe = 0;
        auto getU64 = [&](ID3D11Query* q, UINT64& out) {
            HRESULT hr = o_GetData ? o_GetData(ctx, q, &out, sizeof(out), 0) : ctx->GetData(q, &out, sizeof(out), 0);
            return hr == S_OK;
        };
        if (getU64(qf.frameStart, fs) && getU64(qf.frameEnd, fe) && fe >= fs) {
            g_gpuFrameMs.push_back((double)(fe - fs) * toMs);
        }
        for (size_t i = 0; i < qf.events.size(); ++i) {
            UINT64 t0 = 0, t1 = 0;
            if (getU64(qf.ts[i * 2], t0) && getU64(qf.ts[i * 2 + 1], t1) && t1 >= t0) {
                const auto& ev = qf.events[i];
                auto& agg = g_passAgg[ev.key];
                agg.gpuMs += (double)(t1 - t0) * toMs;
                agg.calls += 1;
                agg.subDraws += ev.subDraws;
                agg.hash = ev.hash;
                agg.kind = ev.kind;
                if (agg.label.empty()) agg.label = ev.label;
                if (agg.rtDesc.empty() || agg.rtDesc == "-") agg.rtDesc = ev.rtDesc;
            }
        }
    }
    qf.pending = false;
    qf.events.clear();
}

static void DumpShaderToDisk(uint64_t hash) {
    if (!hash || g_dumpedHashes.count(hash)) return;
    ShaderMeta meta;
    {
        std::lock_guard<std::mutex> lk(g_resMutex);
        auto it = g_shadersByHash.find(hash);
        if (it == g_shadersByHash.end()) return;
        meta = it->second;
    }
    EnsureOutDir();
    CreateDirectoryA("Z:\\home\\deck\\ffxv_opt\\dumps", nullptr);
    char binPath[256], asmPath[256];
    snprintf(binPath, sizeof(binPath), "Z:\\home\\deck\\ffxv_opt\\dumps\\%cS_%016llx.dxbc", meta.kind, (unsigned long long)hash);
    snprintf(asmPath, sizeof(asmPath), "Z:\\home\\deck\\ffxv_opt\\dumps\\%cS_%016llx.asm", meta.kind, (unsigned long long)hash);

    if (FILE* f = fopen(binPath, "wb")) {
        fwrite(meta.bytecode.data(), 1, meta.bytecode.size(), f);
        fclose(f);
    }

    if (!g_d3dCompiler) g_d3dCompiler = LoadLibraryA("d3dcompiler_47.dll");
    if (g_d3dCompiler) {
        typedef HRESULT (WINAPI *PFN_D3DDisassemble)(LPCVOID, SIZE_T, UINT, LPCSTR, ID3DBlob**);
        auto pDisasm = (PFN_D3DDisassemble)GetProcAddress(g_d3dCompiler, "D3DDisassemble");
        if (pDisasm) {
            ID3DBlob* blob = nullptr;
            if (SUCCEEDED(pDisasm(meta.bytecode.data(), meta.bytecode.size(), 0, nullptr, &blob)) && blob) {
                if (FILE* f = fopen(asmPath, "wb")) {
                    fwrite(blob->GetBufferPointer(), 1, blob->GetBufferSize(), f);
                    fclose(f);
                }
                blob->Release();
            }
        }
    }
    g_dumpedHashes.insert(hash);
}

static double Percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    size_t idx = (size_t)std::min<double>((double)(v.size() - 1), std::floor(p * (double)(v.size() - 1)));
    return v[idx];
}

static double Average(const std::vector<double>& v) {
    if (v.empty()) return 0.0;
    double s = 0.0;
    for (double x : v) s += x;
    return s / (double)v.size();
}

static void WriteReport(ProfMode mode) {
    EnsureOutDir();
    FILE* f = fopen("Z:\\home\\deck\\ffxv_opt\\ffxv_opt_report.txt.tmp", "w");
    if (!f) return;
    int nf = std::max(1, g_framesDone);
    double avgFrame = Average(g_frameMs);
    double fps = avgFrame > 0.0 ? 1000.0 / avgFrame : 0.0;

    fprintf(f, "=== FFXVDeckOpt v6 %s Report (%d frames) ===\n",
            mode == ProfMode::GpuProfile ? "GPU Profile" : "Clean Benchmark", g_framesDone);
    fprintf(f, "  Active Opts  : f95f=%d 0d7a=%d 2658=%d a635=%d bffa=%d a962=%d ae71=%d 3fa4=%d ae4a=%d 70e2=%d 9a9a=%d char=%d f42b=%d d92a=%d csm=%d sky=%d fft=%d vol=%d state=%d\n",
            g_opt.f95f.load(), g_opt.sss_0d7a.load(), g_opt.ter_2658.load(), g_opt.sao_a635.load(),
            g_opt.bffa.load(), g_opt.a962.load(), g_opt.ae71.load(),
            g_opt.taa_3fa4.load(), g_opt.prb_ae4a.load(), g_opt.ssr_70e2.load(),
            g_opt.wat_9a9a.load(), g_opt.char_v6.load(), g_opt.ocn_f42b.load(), g_opt.fog_d92a.load(),
            g_opt.csm.load(), g_opt.sky_rate.load(), g_opt.fft_rate.load(), g_opt.vol_rate.load(), g_opt.state.load());
    fprintf(f, "  FPS          : %.2f\n", fps);
    fprintf(f, "  Frame Time   : avg=%.3f ms | p50=%.3f ms | p95=%.3f ms | p99=%.3f ms | max=%.3f ms\n",
            avgFrame, Percentile(g_frameMs, 0.50), Percentile(g_frameMs, 0.95),
            Percentile(g_frameMs, 0.99), Percentile(g_frameMs, 1.00));
    fprintf(f, "  CPU Work     : avg=%.3f ms | p50=%.3f ms | p99=%.3f ms\n",
            Average(g_cpuMs), Percentile(g_cpuMs, 0.50), Percentile(g_cpuMs, 0.99));
    fprintf(f, "  Present Wait : avg=%.3f ms | p50=%.3f ms | p99=%.3f ms\n",
            Average(g_presentWaitMs), Percentile(g_presentWaitMs, 0.50), Percentile(g_presentWaitMs, 0.99));
    fprintf(f, "  PreDraw/Rend : PreDraw=%.3f ms | Render=%.3f ms\n",
            g_api.preDrawMs / nf, g_api.renderMs / nf);
    fprintf(f, "  API/frame    : ImmDraws=%.1f ImmDisp=%.1f ExecCL=%.1f StateSkip=%.1f Maps=%.1f(%.2fms) UpdSub=%.1f(%.2fms) Copies=%.1f Clears=%.1f GetData=%.1f(%.2fms) Flush=%.1f(%.2fms)\n",
            (double)g_api.draws / nf, (double)g_api.dispatches / nf, (double)g_api.execCL / nf,
            (double)g_api.stateSkipped / nf,
            (double)g_api.maps / nf, g_api.mapMs / nf,
            (double)g_api.updateSubres / nf, g_api.updateSubresMs / nf,
            (double)g_api.copies / nf, (double)g_api.clears / nf,
            (double)g_api.getData / nf, g_api.getDataMs / nf,
            (double)g_api.flushes / nf, g_api.flushMs / nf);

    if (mode == ProfMode::GpuProfile) {
        double avgGpu = Average(g_gpuFrameMs);
        int ng = std::max(1, (int)g_gpuFrameMs.size());
        fprintf(f, "\n  GPU Frame    : avg=%.3f ms | p50=%.3f ms | p95=%.3f ms | p99=%.3f ms (n=%d)\n",
                avgGpu, Percentile(g_gpuFrameMs, 0.50), Percentile(g_gpuFrameMs, 0.95),
                Percentile(g_gpuFrameMs, 0.99), (int)g_gpuFrameMs.size());

        std::vector<PassAgg> passes;
        passes.reserve(g_passAgg.size());
        for (auto& kv : g_passAgg) passes.push_back(kv.second);
        std::sort(passes.begin(), passes.end(), [](const PassAgg& a, const PassAgg& b) {
            return a.gpuMs > b.gpuMs;
        });

        double sumPasses = 0.0;
        for (const auto& p : passes) sumPasses += p.gpuMs / ng;
        fprintf(f, "  Sum of Passes: %.3f ms (%.1f%% of GPU frame, %zu unique passes)\n\n",
                sumPasses, avgGpu > 0.0 ? (100.0 * sumPasses / avgGpu) : 0.0, passes.size());

        fprintf(f, "  Top 45 GPU Passes (ms/frame):\n");
        fprintf(f, "  %-36s %8s %6s %8s %9s  %s\n", "Pass / Shader", "ms/f", "%GPU", "calls/f", "subDraws", "RT/Target");
        fprintf(f, "  ----------------------------------------------------------------------------------------\n");
        int dumped = 0;
        for (size_t i = 0; i < std::min<size_t>(45, passes.size()); ++i) {
            const auto& p = passes[i];
            double msf = p.gpuMs / ng;
            double pct = avgGpu > 0.0 ? (100.0 * msf / avgGpu) : 0.0;
            fprintf(f, "  %-36s %8.3f %5.1f%% %8.1f %9.1f  %s\n",
                    p.label.c_str(), msf, pct, (double)p.calls / ng, (double)p.subDraws / ng, p.rtDesc.c_str());
            if (p.hash && dumped < 45) {
                DumpShaderToDisk(p.hash);
                dumped++;
            }
        }
        fprintf(f, "\n  Dumped top %d hot shaders (DXBC + ASM) to ffxv_opt_dumps/\n", dumped);
    } else if (!g_frameDetails.empty()) {
        std::vector<FrameDetail> top = g_frameDetails;
        std::sort(top.begin(), top.end(), [](const FrameDetail& a, const FrameDetail& b) {
            return a.totalMs > b.totalMs;
        });
        fprintf(f, "\n  Top 5 Slowest Frames:\n");
        for (size_t i = 0; i < std::min<size_t>(5, top.size()); ++i) {
            const auto& d = top[i];
            fprintf(f, "    #%d: total=%.2fms (preDraw=%.2f render=%.2f present=%.2f) draws=%u maps=%u(%.2fms) updSub=%u(%.2fms) creates=%u\n",
                    d.idx, d.totalMs, d.preDrawMs, d.renderMs, d.presentMs,
                    d.draws, d.maps, d.mapMs, d.updSubs, d.updSubMs, d.creates);
        }
    }
    fclose(f);
    MoveFileExA("Z:\\home\\deck\\ffxv_opt\\ffxv_opt_report.txt.tmp",
                "Z:\\home\\deck\\ffxv_opt\\ffxv_opt_report.txt", MOVEFILE_REPLACE_EXISTING);
    Logf("[PROF] Wrote ffxv_opt_report.txt (FPS=%.2f, frames=%d)\n", fps, g_framesDone);
}

static void SaveScreenshotBMP(IDXGISwapChain* sc, const std::string& tag) {
    if (!sc || !g_device || !g_immCtx) return;
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb)) || !bb) return;
    D3D11_TEXTURE2D_DESC desc{};
    bb->GetDesc(&desc);
    D3D11_TEXTURE2D_DESC st = desc;
    st.Usage = D3D11_USAGE_STAGING;
    st.BindFlags = 0;
    st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    st.MiscFlags = 0;
    ID3D11Texture2D* staging = nullptr;
    if (SUCCEEDED(g_device->CreateTexture2D(&st, nullptr, &staging)) && staging) {
        if (o_CopyRes) o_CopyRes(g_immCtx, staging, bb); else g_immCtx->CopyResource(staging, bb);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        HRESULT hr = o_Map ? o_Map(g_immCtx, staging, 0, D3D11_MAP_READ, 0, &mapped)
                           : g_immCtx->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
        if (SUCCEEDED(hr)) {
            EnsureOutDir();
            CreateDirectoryA("Z:\\home\\deck\\ffxv_opt\\shots", nullptr);
            char path[256];
            snprintf(path, sizeof(path), "Z:\\home\\deck\\ffxv_opt\\shots\\%s.bmp", tag.c_str());
            UINT w = desc.Width, h = desc.Height;
            UINT rowBytes = ((w * 3 + 3) & ~3u);
            std::vector<uint8_t> rgb(rowBytes * h, 0);
            auto fp16ToF32 = [](uint16_t h16) -> float {
                uint32_t s = (h16 >> 15) & 1u, e = (h16 >> 10) & 31u, m = h16 & 1023u;
                if (e == 0) return s ? -0.f : 0.f;
                if (e == 31) return 1.f;
                uint32_t f = (s << 31) | ((e + 112) << 23) | (m << 13);
                float out; memcpy(&out, &f, 4); return out;
            };
            auto toU8 = [](float v) -> uint8_t {
                v = std::max(0.f, std::min(1.f, v));
                return (uint8_t)std::lround(v * 255.f);
            };
            for (UINT y = 0; y < h; ++y) {
                const uint8_t* src = (const uint8_t*)mapped.pData + (size_t)y * mapped.RowPitch;
                uint8_t* dst = rgb.data() + (size_t)(h - 1 - y) * rowBytes;
                for (UINT x = 0; x < w; ++x) {
                    uint8_t r = 0, g = 0, b = 0;
                    if (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                        const uint16_t* p = (const uint16_t*)(src + x * 8);
                        // scRGB linear -> display-referred (1.0 = 80 nits, scale by 1/3.5 then Reinhard + sRGB)
                        auto tm = [](float x) { x = std::max(0.f, x) * 0.35f; x = x / (1.f + x); return std::pow(x, 1.f / 2.2f); };
                        r = toU8(tm(fp16ToF32(p[0])));
                        g = toU8(tm(fp16ToF32(p[1])));
                        b = toU8(tm(fp16ToF32(p[2])));
                    } else if (desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM) {
                        uint32_t v = *(const uint32_t*)(src + x * 4);
                        r = (uint8_t)((v & 1023u) >> 2);
                        g = (uint8_t)(((v >> 10) & 1023u) >> 2);
                        b = (uint8_t)(((v >> 20) & 1023u) >> 2);
                    } else {
                        r = src[x * 4 + 0]; g = src[x * 4 + 1]; b = src[x * 4 + 2];
                    }
                    dst[x * 3 + 0] = b; dst[x * 3 + 1] = g; dst[x * 3 + 2] = r;
                }
            }
            if (FILE* f = fopen(path, "wb")) {
                BITMAPFILEHEADER bfh{};
                BITMAPINFOHEADER bih{};
                bfh.bfType = 0x4D42;
                bfh.bfOffBits = sizeof(bfh) + sizeof(bih);
                bfh.bfSize = bfh.bfOffBits + (DWORD)rgb.size();
                bih.biSize = sizeof(bih);
                bih.biWidth = (LONG)w;
                bih.biHeight = (LONG)h;
                bih.biPlanes = 1;
                bih.biBitCount = 24;
                fwrite(&bfh, sizeof(bfh), 1, f);
                fwrite(&bih, sizeof(bih), 1, f);
                fwrite(rgb.data(), 1, rgb.size(), f);
                fclose(f);
                Logf("[SHOT] Saved %s (%ux%u fmt=%u)\n", path, w, h, (unsigned)desc.Format);
            }
            g_immCtx->Unmap(staging, 0);
        }
        staging->Release();
    }
    bb->Release();
}

static void ResetProfBuffers() {
    g_frameMs.clear();
    g_cpuMs.clear();
    g_presentWaitMs.clear();
    g_gpuFrameMs.clear();
    g_frameDetails.clear();
    g_curFrameDetail = {};
    g_api = {};
    g_passAgg.clear();
    g_framesDone = 0;
}

static void SetOptByName(const char* name, int val) {
    if (_stricmp(name, "f95f") == 0) g_opt.f95f.store(val);
    else if (_stricmp(name, "e7f8") == 0) g_opt.e7f8.store(val);
    else if (_stricmp(name, "bffa") == 0) g_opt.bffa.store(val);
    else if (_stricmp(name, "a962") == 0) g_opt.a962.store(val);
    else if (_stricmp(name, "ae71") == 0) g_opt.ae71.store(val);
    else if (_stricmp(name, "0d7a") == 0 || _stricmp(name, "sss_0d7a") == 0) g_opt.sss_0d7a.store(val);
    else if (_stricmp(name, "2658") == 0 || _stricmp(name, "ter_2658") == 0) g_opt.ter_2658.store(val);
    else if (_stricmp(name, "a635") == 0 || _stricmp(name, "sao_a635") == 0) g_opt.sao_a635.store(val);
    else if (_stricmp(name, "3fa4") == 0 || _stricmp(name, "taa_3fa4") == 0) g_opt.taa_3fa4.store(val);
    else if (_stricmp(name, "ae4a") == 0 || _stricmp(name, "prb_ae4a") == 0) g_opt.prb_ae4a.store(val);
    else if (_stricmp(name, "1b60") == 0 || _stricmp(name, "ssr_1b60") == 0) g_opt.ssr_1b60.store(val);
    else if (_stricmp(name, "70e2") == 0 || _stricmp(name, "ssr_70e2") == 0) g_opt.ssr_70e2.store(val);
    else if (_stricmp(name, "9a9a") == 0 || _stricmp(name, "wat_9a9a") == 0) g_opt.wat_9a9a.store(val);
    else if (_stricmp(name, "char") == 0 || _stricmp(name, "char_v6") == 0) g_opt.char_v6.store(val);
    else if (_stricmp(name, "f42b") == 0 || _stricmp(name, "ocn_f42b") == 0) g_opt.ocn_f42b.store(val);
    else if (_stricmp(name, "d92a") == 0 || _stricmp(name, "fog_d92a") == 0) g_opt.fog_d92a.store(val);
    else if (_stricmp(name, "6388") == 0 || _stricmp(name, "ui_6388") == 0) g_opt.ui_6388.store(val);
    else if (_stricmp(name, "ui_res") == 0) g_opt.ui_res.store(val);
    else if (_stricmp(name, "csm") == 0) g_opt.csm.store(val);
    else if (_stricmp(name, "nullps") == 0) g_opt.nullps.store(val);
    else if (_stricmp(name, "state") == 0) g_opt.state.store(val);
    else if (_stricmp(name, "vol_rate") == 0 || _stricmp(name, "vol_half") == 0) g_opt.vol_rate.store(val <= 1 ? 1 : val);
    else if (_stricmp(name, "sky_rate") == 0) g_opt.sky_rate.store(val <= 1 ? 1 : val);
    else if (_stricmp(name, "fft_rate") == 0) g_opt.fft_rate.store(val <= 1 ? 1 : val);
    else if (_stricmp(name, "all") == 0) {
        if (val == 0) {
            g_opt.f95f.store(0); g_opt.e7f8.store(0); g_opt.bffa.store(0);
            g_opt.a962.store(0); g_opt.ae71.store(0); g_opt.sss_0d7a.store(0);
            g_opt.ter_2658.store(0); g_opt.sao_a635.store(0); g_opt.csm.store(0);
            g_opt.taa_3fa4.store(0); g_opt.prb_ae4a.store(0); g_opt.ssr_1b60.store(0);
            g_opt.ssr_70e2.store(0); g_opt.wat_9a9a.store(0); g_opt.ui_6388.store(0);
            g_opt.char_v6.store(0); g_opt.ocn_f42b.store(0); g_opt.fog_d92a.store(0);
            g_opt.nullps.store(0); g_opt.state.store(0);
            g_opt.vol_rate.store(1); g_opt.sky_rate.store(1); g_opt.fft_rate.store(1);
        } else if (val == 1) { // Exact / high-fidelity preset
            g_opt.f95f.store(1); g_opt.e7f8.store(0); g_opt.bffa.store(3);
            g_opt.a962.store(1); g_opt.ae71.store(2); g_opt.sss_0d7a.store(1);
            g_opt.ter_2658.store(1); g_opt.sao_a635.store(0); g_opt.csm.store(0);
            g_opt.taa_3fa4.store(0); g_opt.prb_ae4a.store(3); g_opt.ssr_1b60.store(0);
            g_opt.ssr_70e2.store(0); g_opt.wat_9a9a.store(2); g_opt.ui_6388.store(0);
            g_opt.char_v6.store(2); g_opt.ocn_f42b.store(0); g_opt.fog_d92a.store(0);
            g_opt.nullps.store(0); g_opt.state.store(2);
            g_opt.vol_rate.store(1); g_opt.sky_rate.store(4); g_opt.fft_rate.store(2);
        } else if (val == 2) { // Proven v4 Deck OLED preset (A/B baseline)
            g_opt.f95f.store(1); g_opt.e7f8.store(0); g_opt.bffa.store(2);
            g_opt.a962.store(1); g_opt.ae71.store(2); g_opt.sss_0d7a.store(1);
            g_opt.ter_2658.store(1); g_opt.sao_a635.store(1); g_opt.csm.store(1);
            g_opt.taa_3fa4.store(0); g_opt.prb_ae4a.store(0); g_opt.ssr_1b60.store(0);
            g_opt.ssr_70e2.store(0); g_opt.wat_9a9a.store(0); g_opt.ui_6388.store(0);
            g_opt.char_v6.store(0); g_opt.ocn_f42b.store(0); g_opt.fog_d92a.store(0);
            g_opt.nullps.store(0); g_opt.state.store(1);
            g_opt.vol_rate.store(2); g_opt.sky_rate.store(4); g_opt.fft_rate.store(2);
        } else if (val == 3) { // Clean v5 winners preset
            g_opt.f95f.store(1); g_opt.e7f8.store(0); g_opt.bffa.store(2);
            g_opt.a962.store(1); g_opt.ae71.store(2); g_opt.sss_0d7a.store(1);
            g_opt.ter_2658.store(1); g_opt.sao_a635.store(1); g_opt.csm.store(1);
            g_opt.taa_3fa4.store(2); g_opt.prb_ae4a.store(0); g_opt.ssr_1b60.store(0);
            g_opt.ssr_70e2.store(2); g_opt.wat_9a9a.store(1); g_opt.ui_6388.store(0);
            g_opt.char_v6.store(0); g_opt.ocn_f42b.store(0); g_opt.fog_d92a.store(0);
            g_opt.nullps.store(0); g_opt.state.store(2);
            g_opt.vol_rate.store(4); g_opt.sky_rate.store(4); g_opt.fft_rate.store(2);
        } else if (val >= 4) { // Full v6 Deck OLED preset
            g_opt.f95f.store(1); g_opt.e7f8.store(0); g_opt.bffa.store(3);
            g_opt.a962.store(1); g_opt.ae71.store(2); g_opt.sss_0d7a.store(1);
            g_opt.ter_2658.store(1); g_opt.sao_a635.store(1); g_opt.csm.store(1);
            g_opt.taa_3fa4.store(2); g_opt.prb_ae4a.store(3); g_opt.ssr_1b60.store(0);
            g_opt.ssr_70e2.store(2); g_opt.wat_9a9a.store(3); g_opt.ui_6388.store(0);
            g_opt.char_v6.store(2); g_opt.ocn_f42b.store(1); g_opt.fog_d92a.store(0);
            g_opt.nullps.store(0); g_opt.state.store(2);
            g_opt.vol_rate.store(4); g_opt.sky_rate.store(4); g_opt.fft_rate.store(2);
        }
    }
    InvalidateImmStateCache();
}

static void LoadIniConfig() {
    const char* paths[] = { "FFXVDeckOpt.ini", "Z:\\home\\deck\\ffxv_opt\\FFXVDeckOpt.ini" };
    for (const char* p : paths) {
        FILE* f = fopen(p, "r");
        if (!f) continue;
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            char k[64] = {};
            int v = 0;
            if (line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
            if (sscanf(line, " %63[^= \t] = %d", k, &v) == 2) {
                SetOptByName(k, v);
            }
        }
        fclose(f);
        Logf("[INI] Loaded %s: f95f=%d 0d7a=%d 2658=%d a635=%d bffa=%d a962=%d ae71=%d 3fa4=%d ae4a=%d 1b60=%d 70e2=%d 9a9a=%d 6388=%d ui_res=%d csm=%d sky=%d fft=%d vol=%d state=%d\n",
             p, g_opt.f95f.load(), g_opt.sss_0d7a.load(), g_opt.ter_2658.load(), g_opt.sao_a635.load(),
             g_opt.bffa.load(), g_opt.a962.load(), g_opt.ae71.load(),
             g_opt.taa_3fa4.load(), g_opt.prb_ae4a.load(), g_opt.ssr_1b60.load(),
             g_opt.ssr_70e2.load(), g_opt.wat_9a9a.load(), g_opt.ui_6388.load(), g_opt.ui_res.load(),
             g_opt.csm.load(), g_opt.sky_rate.load(), g_opt.fft_rate.load(), g_opt.vol_rate.load(), g_opt.state.load());
        break;
    }
}

static std::atomic<uint16_t> g_padButtons{0};
static std::atomic<int> g_padHoldFrames{0};
static std::atomic<uint32_t> g_padPacket{1};
typedef DWORD (WINAPI *PFN_XInputGetState)(DWORD, XINPUT_STATE*);
static PFN_XInputGetState o_XInputGetState = nullptr;

static DWORD WINAPI hk_XInputGetState(DWORD idx, XINPUT_STATE* st) {
    DWORD ret = o_XInputGetState ? o_XInputGetState(idx, st) : ERROR_DEVICE_NOT_CONNECTED;
    if (idx == 0 && st) {
        int hold = g_padHoldFrames.load(std::memory_order_relaxed);
        if (hold > 0) {
            if (ret != ERROR_SUCCESS) { memset(st, 0, sizeof(*st)); ret = ERROR_SUCCESS; }
            st->dwPacketNumber = g_padPacket.fetch_add(1, std::memory_order_relaxed);
            st->Gamepad.wButtons |= g_padButtons.load(std::memory_order_relaxed);
        }
    }
    return ret;
}

static void HookXInputIAT() {
    HMODULE exe = GetModuleHandleA(nullptr);
    if (!exe) return;
    auto* base = (uint8_t*)exe;
    auto* dos = (IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    auto* nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (!rva) return;
    for (auto* imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + rva); imp->Name; ++imp) {
        const char* dll = (const char*)(base + imp->Name);
        if (_strnicmp(dll, "xinput", 6) != 0) continue;
        auto* thunk = (IMAGE_THUNK_DATA*)(base + imp->FirstThunk);
        auto* orig  = (IMAGE_THUNK_DATA*)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        for (; orig->u1.AddressOfData; ++orig, ++thunk) {
            if (IMAGE_SNAP_BY_ORDINAL(orig->u1.Ordinal)) continue;
            auto* ibn = (IMAGE_IMPORT_BY_NAME*)(base + orig->u1.AddressOfData);
            if (strcmp((const char*)ibn->Name, "XInputGetState") == 0) {
                DWORD oldP = 0;
                if (VirtualProtect(&thunk->u1.Function, sizeof(void*), PAGE_READWRITE, &oldP)) {
                    o_XInputGetState = (PFN_XInputGetState)thunk->u1.Function;
                    thunk->u1.Function = (ULONG_PTR)hk_XInputGetState;
                    VirtualProtect(&thunk->u1.Function, sizeof(void*), oldP, &oldP);
                    Logf("[HOOK] Hooked %s!XInputGetState via IAT\n", dll);
                }
            }
        }
    }
}

static void PollCommandFile() {
    FILE* f = fopen("Z:\\home\\deck\\ffxv_opt\\cmd.txt", "r");
    if (!f) return;
    char line[256] = {};
    if (fgets(line, sizeof(line), f)) {
        fclose(f);
        DeleteFileA("Z:\\home\\deck\\ffxv_opt\\cmd.txt");
        char cmd[64] = {}, arg[128] = {}, arg2[64] = {};
        int n = sscanf(line, "%63s %127s %63s", cmd, arg, arg2);
        if (n >= 1) {
            if (_stricmp(cmd, "bench") == 0) {
                ResetProfBuffers();
                g_targetFrames = (n >= 2 && atoi(arg) > 0) ? atoi(arg) : 240;
                g_profMode.store((int)ProfMode::Bench, std::memory_order_release);
                Logf("[CMD] Started clean bench (%d frames)\n", g_targetFrames);
            } else if (_stricmp(cmd, "profile") == 0) {
                EnsureQueries(g_device);
                ResetProfBuffers();
                g_dumpedHashes.clear();
                g_targetFrames = (n >= 2 && atoi(arg) > 0) ? atoi(arg) : 60;
                g_profMode.store((int)ProfMode::GpuProfile, std::memory_order_release);
                Logf("[CMD] Started GPU timestamp profile (%d frames)\n", g_targetFrames);
            } else if (_stricmp(cmd, "trace") == 0) {
                g_traceRequested.store(true, std::memory_order_release);
                Logf("[CMD] Queued 1-frame ordered pass trace\n");
            } else if (_stricmp(cmd, "opt") == 0 && n >= 3) {
                int v = atoi(arg2);
                SetOptByName(arg, v);
                Logf("[CMD] Set opt %s = %d (f95f=%d 0d7a=%d 2658=%d bffa=%d a962=%d ae71=%d sky=%d fft=%d vol=%d state=%d)\n",
                     arg, v, g_opt.f95f.load(), g_opt.sss_0d7a.load(), g_opt.ter_2658.load(), g_opt.bffa.load(),
                     g_opt.a962.load(), g_opt.ae71.load(), g_opt.sky_rate.load(), g_opt.fft_rate.load(),
                     g_opt.vol_rate.load(), g_opt.state.load());
            } else if (_stricmp(cmd, "screenshot") == 0) {
                g_screenshotTag = (n >= 2) ? arg : "capture";
                Logf("[CMD] Queued screenshot '%s'\n", g_screenshotTag.c_str());
            } else if (_stricmp(cmd, "pad") == 0 && n >= 2) {
                uint16_t mask = 0;
                if (_stricmp(arg, "A") == 0) mask = XINPUT_GAMEPAD_A;
                else if (_stricmp(arg, "B") == 0) mask = XINPUT_GAMEPAD_B;
                else if (_stricmp(arg, "X") == 0) mask = XINPUT_GAMEPAD_X;
                else if (_stricmp(arg, "Y") == 0) mask = XINPUT_GAMEPAD_Y;
                else if (_stricmp(arg, "START") == 0) mask = XINPUT_GAMEPAD_START;
                else if (_stricmp(arg, "UP") == 0) mask = XINPUT_GAMEPAD_DPAD_UP;
                else if (_stricmp(arg, "DOWN") == 0) mask = XINPUT_GAMEPAD_DPAD_DOWN;
                else mask = (uint16_t)strtoul(arg, nullptr, 0);
                g_padButtons.store(mask, std::memory_order_relaxed);
                g_padHoldFrames.store(12, std::memory_order_release);
                Logf("[CMD] Queued pad '%s' (0x%x)\n", arg, mask);
            } else if (_stricmp(cmd, "key") == 0 && n >= 2) {
                UINT vk = (UINT)strtoul(arg, nullptr, 0);
                UINT scan = MapVirtualKeyA(vk, MAPVK_VK_TO_VSC);
                keybd_event((BYTE)vk, (BYTE)scan, 0, 0);
                Sleep(60);
                keybd_event((BYTE)vk, (BYTE)scan, KEYEVENTF_KEYUP, 0);
                Logf("[CMD] Sent key vk=0x%x scan=0x%x\n", vk, scan);
            } else if (_stricmp(cmd, "status") == 0) {
                Logf("[STATUS] frame=%llu shaders=%zu defCtxs=%zu cmdLists=%zu\n",
                     (unsigned long long)g_totalFrames, g_shaders.size(), g_defState.size(), g_cmdLists.size());
            }
        }
    } else {
        fclose(f);
    }
}

// ============================================================================
// Device Hooks
// ============================================================================
static void HookDeferredContext(ID3D11DeviceContext* ctx);

static HRESULT STDMETHODCALLTYPE hk_CreateTexture2D(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC* desc, const D3D11_SUBRESOURCE_DATA* init, ID3D11Texture2D** out) {
    g_frameCreates.fetch_add(1, std::memory_order_relaxed);
    D3D11_TEXTURE2D_DESC modDesc{};
    const D3D11_TEXTURE2D_DESC* useDesc = desc;
    bool downscaledUiMask = false;
    if (g_opt.ui_res.load(std::memory_order_relaxed) != 0 && desc && !init &&
        desc->Width == 1920 && desc->Height == 1080 &&
        desc->Format == DXGI_FORMAT_R8_UNORM &&
        desc->ArraySize == 1 && desc->MipLevels == 1 &&
        (desc->BindFlags & D3D11_BIND_RENDER_TARGET)) {
        modDesc = *desc;
        modDesc.Width = 1280;
        modDesc.Height = 720;
        useDesc = &modDesc;
        downscaledUiMask = true;
    }
    HRESULT hr = o_CreateTexture2D(dev, useDesc, init, out);
    if (SUCCEEDED(hr) && useDesc && out && *out) {
        {
            std::lock_guard<std::mutex> lk(g_resMutex);
            g_tex2d[*out] = { useDesc->Width, useDesc->Height, 1, useDesc->MipLevels, useDesc->ArraySize, useDesc->Format, useDesc->BindFlags };
            if (downscaledUiMask) {
                g_uiMaskTexs.insert(*out);
                g_hasUiMaskScaled.store(true, std::memory_order_release);
            }
        }
        if (downscaledUiMask) {
            Logf("[OPT] Downscaled 1920x1080 R8_UNORM UI mask RT %p -> 1280x720\n", (void*)*out);
        }
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE hk_CreateTexture3D(ID3D11Device* dev, const D3D11_TEXTURE3D_DESC* desc, const D3D11_SUBRESOURCE_DATA* init, ID3D11Texture3D** out) {
    g_frameCreates.fetch_add(1, std::memory_order_relaxed);
    HRESULT hr = o_CreateTexture3D(dev, desc, init, out);
    if (SUCCEEDED(hr) && desc && out && *out) {
        std::lock_guard<std::mutex> lk(g_resMutex);
        g_tex2d[*out] = { desc->Width, desc->Height, desc->Depth, desc->MipLevels, 1, desc->Format, desc->BindFlags };
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE hk_CreateSRV(ID3D11Device* dev, ID3D11Resource* res, const D3D11_SHADER_RESOURCE_VIEW_DESC* desc, ID3D11ShaderResourceView** out) {
    HRESULT hr = o_CreateSRV(dev, res, desc, out);
    if (SUCCEEDED(hr) && res && out && *out) {
        std::lock_guard<std::mutex> lk(g_resMutex);
        g_viewRes[*out] = res;
        auto it = g_tex2d.find(res);
        if (it != g_tex2d.end()) g_viewTex[*out] = it->second;
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE hk_CreateUAV(ID3D11Device* dev, ID3D11Resource* res, const D3D11_UNORDERED_ACCESS_VIEW_DESC* desc, ID3D11UnorderedAccessView** out) {
    HRESULT hr = o_CreateUAV(dev, res, desc, out);
    if (SUCCEEDED(hr) && res && out && *out) {
        std::lock_guard<std::mutex> lk(g_resMutex);
        g_viewRes[*out] = res;
        auto it = g_tex2d.find(res);
        if (it != g_tex2d.end()) g_viewTex[*out] = it->second;
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE hk_CreateRTV(ID3D11Device* dev, ID3D11Resource* res, const D3D11_RENDER_TARGET_VIEW_DESC* desc, ID3D11RenderTargetView** out) {
    HRESULT hr = o_CreateRTV(dev, res, desc, out);
    if (SUCCEEDED(hr) && res && out && *out) {
        bool isUiMask = false;
        {
            std::lock_guard<std::mutex> lk(g_resMutex);
            g_viewRes[*out] = res;
            auto it = g_tex2d.find(res);
            if (it != g_tex2d.end()) g_viewTex[*out] = it->second;
            if (g_uiMaskTexs.count(res)) {
                g_uiMaskRtvs.insert(*out);
                isUiMask = true;
            }
        }
        if (isUiMask) Logf("[OPT] Tracked downscaled UI mask RTV %p (res=%p)\n", (void*)*out, (void*)res);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE hk_CreateDSV(ID3D11Device* dev, ID3D11Resource* res, const D3D11_DEPTH_STENCIL_VIEW_DESC* desc, ID3D11DepthStencilView** out) {
    HRESULT hr = o_CreateDSV(dev, res, desc, out);
    if (SUCCEEDED(hr) && res && out && *out) {
        int csmSlice = -1;
        {
            std::lock_guard<std::mutex> lk(g_resMutex);
            g_viewRes[*out] = res;
            auto it = g_tex2d.find(res);
            if (it != g_tex2d.end()) {
                g_viewTex[*out] = it->second;
                if (desc && desc->ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2DARRAY &&
                    desc->Texture2DArray.ArraySize == 1 &&
                    it->second.arraySize == 4 && it->second.w == it->second.h &&
                    (it->second.w == 1024 || it->second.w == 768 || it->second.w == 512)) {
                    csmSlice = (int)desc->Texture2DArray.FirstArraySlice;
                    g_csmDsvSlice[*out] = csmSlice;
                }
            }
        }
        if (csmSlice >= 0) {
            Logf("[OPT] Tracked CSM Cascade %d DSV %p (res=%p)\n", csmSlice, (void*)*out, (void*)res);
        }
    }
    return hr;
}

static uint64_t RegisterShader(char kind, const void* bc, SIZE_T len, const void* obj) {
    if (!bc || !len || !obj) return 0;
    uint64_t h = HashFNV1a(bc, len);
    std::lock_guard<std::mutex> lk(g_resMutex);
    ShaderMeta m;
    m.kind = kind;
    m.hash = h;
    m.bytecode.assign((const uint8_t*)bc, (const uint8_t*)bc + len);
    g_shaders[obj] = m;
    if (!g_shadersByHash.count(h)) g_shadersByHash[h] = std::move(m);
    return h;
}

static void EnsureCompiler() {
    if (!g_d3dCompiler) g_d3dCompiler = LoadLibraryA("d3dcompiler_47.dll");
}

static void BuildOptPSVariants(ID3D11Device* dev, uint64_t h, const void* origBc, SIZE_T origLen, ID3D11PixelShader* orig) {
    if (h != 0xa9626ae53dc6bb52ULL && h != 0xae71bf5825ec397aULL &&
        h != 0x0d7aae2e1e45b3eeULL && h != 0x26588c81928310d2ULL &&
        h != 0xa63544fc32285a78ULL && h != 0x3fa45c24ee1171e5ULL &&
        h != 0x1b60ae04e009c09fULL && h != 0x70e2253a8c6b65e6ULL &&
        h != 0x9a9ac3e109d5fc3dULL && h != 0x63881dde4a5aa775ULL &&
        h != 0xa6d73581576e1034ULL && h != 0x0f778138d2cdb427ULL &&
        h != 0xcb97acfa8e7133e0ULL && h != 0xf42b54c35ba5fd5eULL &&
        h != 0xd92abbacc48d054bULL) return;
    EnsureCompiler();
    OptShaderVariants v;
    std::vector<uint8_t> bc;
    std::string err;
    if (h == 0xa9626ae53dc6bb52ULL) {
        if (opt_shaders::CompileHLSL(g_d3dCompiler, opt_shaders::HLSL_PS_A962, "main", "ps_5_0", bc, err)) {
            if (SUCCEEDED(o_CreatePS(dev, bc.data(), bc.size(), nullptr, &v.ps[1])) && v.ps[1]) {
                Logf("[OPT] Built HLSL PS_a9626ae53dc6bb52 variant 1 (%zu bytes)\n", bc.size());
            }
        } else {
            Logf("[OPT] FAILED HLSL PS_a962: %s\n", err.c_str());
        }
    } else if (h == 0xae71bf5825ec397aULL) {
        if (opt_shaders::CompileHLSL(g_d3dCompiler, opt_shaders::HLSL_PS_AE71_M1, "main", "ps_5_0", bc, err)) {
            if (SUCCEEDED(o_CreatePS(dev, bc.data(), bc.size(), nullptr, &v.ps[1])) && v.ps[1]) {
                Logf("[OPT] Built HLSL PS_ae71bf5825ec397a variant 1 (exact early-out 6-tap, %zu bytes)\n", bc.size());
            }
        } else {
            Logf("[OPT] FAILED HLSL PS_ae71 M1: %s\n", err.c_str());
        }
        bc.clear(); err.clear();
        if (opt_shaders::CompileHLSL(g_d3dCompiler, opt_shaders::HLSL_PS_AE71_M2, "main", "ps_5_0", bc, err)) {
            if (SUCCEEDED(o_CreatePS(dev, bc.data(), bc.size(), nullptr, &v.ps[2])) && v.ps[2]) {
                Logf("[OPT] Built HLSL PS_ae71bf5825ec397a variant 2 (early-out 4-tap, %zu bytes)\n", bc.size());
            }
        } else {
            Logf("[OPT] FAILED HLSL PS_ae71 M2: %s\n", err.c_str());
        }
    } else if (h == 0x0d7aae2e1e45b3eeULL) {
        if (opt_shaders::CompileHLSL(g_d3dCompiler, opt_shaders::HLSL_PS_0D7A, "main", "ps_5_0", bc, err)) {
            if (SUCCEEDED(o_CreatePS(dev, bc.data(), bc.size(), nullptr, &v.ps[1])) && v.ps[1]) {
                Logf("[OPT] Built HLSL PS_0d7aae2e1e45b3ee variant 1 (exact non-skin SSSS early-out, %zu bytes)\n", bc.size());
            }
        } else {
            Logf("[OPT] FAILED HLSL PS_0d7a: %s\n", err.c_str());
        }
    } else if (h == 0x26588c81928310d2ULL) {
        if (opt_shaders::CompileHLSL(g_d3dCompiler, opt_shaders::HLSL_PS_2658_COMMON, "main", "ps_5_0", bc, err)) {
            if (SUCCEEDED(o_CreatePS(dev, bc.data(), bc.size(), nullptr, &v.ps[1])) && v.ps[1]) {
                Logf("[OPT] Built HLSL PS_26588c81928310d2 variant 1 (exact baked terrain early-out, %zu bytes)\n", bc.size());
            }
        } else {
            Logf("[OPT] FAILED HLSL PS_2658 M1: %s\n", err.c_str());
        }
        bc.clear(); err.clear();
        D3D_SHADER_MACRO mac[2] = { { "FAST_BAKED", "1" }, { nullptr, nullptr } };
        if (opt_shaders::CompileHLSL(g_d3dCompiler, opt_shaders::HLSL_PS_2658_COMMON, "main", "ps_5_0", bc, err, mac)) {
            if (SUCCEEDED(o_CreatePS(dev, bc.data(), bc.size(), nullptr, &v.ps[2])) && v.ps[2]) {
                Logf("[OPT] Built HLSL PS_26588c81928310d2 variant 2 (1.45x fast-baked terrain, %zu bytes)\n", bc.size());
            }
        } else {
            Logf("[OPT] FAILED HLSL PS_2658 M2: %s\n", err.c_str());
        }
    } else if (h == 0xa63544fc32285a78ULL) {
        if (dxbc_utils::PatchSaoHalfSamplesDXBC(origBc, origLen, bc)) {
            if (SUCCEEDED(o_CreatePS(dev, bc.data(), bc.size(), nullptr, &v.ps[1])) && v.ps[1]) {
                Logf("[OPT] Built DXBC-patched PS_a63544fc32285a78 variant 1 (half-sample normalized SAO, %zu bytes)\n", bc.size());
            }
        } else {
            Logf("[OPT] FAILED DXBC patch PS_a635\n");
        }
    } else if (h == 0x3fa45c24ee1171e5ULL) {
        if (opt_shaders::CompileHLSL(g_d3dCompiler, opt_shaders::HLSL_PS_3FA4_COMMON, "main", "ps_5_0", bc, err)) {
            if (SUCCEEDED(o_CreatePS(dev, bc.data(), bc.size(), nullptr, &v.ps[1])) && v.ps[1]) {
                Logf("[OPT] Built HLSL PS_3fa45c24ee1171e5 variant 1 (exact 9-tap TAA, %zu bytes)\n", bc.size());
            }
        } else {
            Logf("[OPT] FAILED HLSL PS_3fa4 M1: %s\n", err.c_str());
        }
        bc.clear(); err.clear();
        D3D_SHADER_MACRO mac[2] = { { "TAA_5TAP", "1" }, { nullptr, nullptr } };
        if (opt_shaders::CompileHLSL(g_d3dCompiler, opt_shaders::HLSL_PS_3FA4_COMMON, "main", "ps_5_0", bc, err, mac)) {
            if (SUCCEEDED(o_CreatePS(dev, bc.data(), bc.size(), nullptr, &v.ps[2])) && v.ps[2]) {
                Logf("[OPT] Built HLSL PS_3fa45c24ee1171e5 variant 2 (5-tap cross TAA, %zu bytes)\n", bc.size());
            }
        } else {
            Logf("[OPT] FAILED HLSL PS_3fa4 M2: %s\n", err.c_str());
        }
    } else if (h == 0x1b60ae04e009c09fULL) {
        if (dxbc_utils::PatchTemporalSsrReorderDXBC(origBc, origLen, bc)) {
            if (SUCCEEDED(o_CreatePS(dev, bc.data(), bc.size(), nullptr, &v.ps[1])) && v.ps[1]) {
                Logf("[OPT] Built DXBC-patched PS_1b60ae04e009c09f variant 1 (exact alpha-first reorder, %zu bytes)\n", bc.size());
            }
        } else {
            Logf("[OPT] FAILED DXBC patch PS_1b60\n");
        }
    } else if (h == 0x70e2253a8c6b65e6ULL) {
        if (dxbc_utils::PatchSsrStrideDXBC(origBc, origLen, 1, bc)) {
            if (SUCCEEDED(o_CreatePS(dev, bc.data(), bc.size(), nullptr, &v.ps[1])) && v.ps[1]) {
                Logf("[OPT] Built DXBC-patched PS_70e2253a8c6b65e6 variant 1 (1.5x loop stride, %zu bytes)\n", bc.size());
            }
        } else {
            Logf("[OPT] FAILED DXBC patch PS_70e2 M1\n");
        }
        bc.clear();
        if (dxbc_utils::PatchSsrStrideDXBC(origBc, origLen, 2, bc)) {
            if (SUCCEEDED(o_CreatePS(dev, bc.data(), bc.size(), nullptr, &v.ps[2])) && v.ps[2]) {
                Logf("[OPT] Built DXBC-patched PS_70e2253a8c6b65e6 variant 2 (2.0x loop stride, %zu bytes)\n", bc.size());
            }
        }
    } else if (h == 0x9a9ac3e109d5fc3dULL) {
        const unsigned oceanFlags[6] = { 1u, 1u|2u, 1u|2u|8u, 1u|2u|4u, 1u|2u|8u|16u, 1u|2u|8u|16u|32u };
        const char* oceanNames[6] = {
            "v5 PCF", "PCF+M1(foam)", "PCF+M1+M3(SSR)", "PCF+M1+M2(prb)",
            "PCF+M1+M3+M4(wave)", "PCF+M1+M3+M4+M6(fog)"
        };
        for (int i = 0; i < 6; ++i) {
            bc.clear();
            if (dxbc_utils::BuildV6Ocean(origBc, origLen, oceanFlags[i], bc)) {
                if (SUCCEEDED(o_CreatePS(dev, bc.data(), bc.size(), nullptr, &v.ps[i + 1])) && v.ps[i + 1]) {
                    Logf("[OPT] Built DXBC PS_9a9ac3e109d5fc3d v%d (%s, %zu bytes)\n", i + 1, oceanNames[i], bc.size());
                }
            } else {
                Logf("[OPT] FAILED DXBC PS_9a9a v%d (%s)\n", i + 1, oceanNames[i]);
            }
        }
    } else if (h == 0xa6d73581576e1034ULL || h == 0x0f778138d2cdb427ULL || h == 0xcb97acfa8e7133e0ULL) {
        for (unsigned m = 1; m <= 2; ++m) {
            bc.clear();
            if (dxbc_utils::BuildV6Char(h, origBc, origLen, m, bc)) {
                if (SUCCEEDED(o_CreatePS(dev, bc.data(), bc.size(), nullptr, &v.ps[m])) && v.ps[m]) {
                    Logf("[OPT] Built DXBC PS_%016llx char v%u (%zu bytes)\n", (unsigned long long)h, m, bc.size());
                }
            } else {
                Logf("[OPT] FAILED DXBC PS_%016llx char v%u\n", (unsigned long long)h, m);
            }
        }
    } else if (h == 0xf42b54c35ba5fd5eULL) {
        for (unsigned m = 1; m <= 2; ++m) {
            bc.clear();
            if (dxbc_utils::BuildV6OceanNormal(origBc, origLen, m, bc)) {
                if (SUCCEEDED(o_CreatePS(dev, bc.data(), bc.size(), nullptr, &v.ps[m])) && v.ps[m]) {
                    Logf("[OPT] Built DXBC PS_f42b54c35ba5fd5e v%u (%zu bytes)\n", m, bc.size());
                }
            } else {
                Logf("[OPT] FAILED DXBC PS_f42b v%u\n", m);
            }
        }
    } else if (h == 0xd92abbacc48d054bULL) {
        if (dxbc_utils::BuildV6FogComp(origBc, origLen, bc)) {
            if (SUCCEEDED(o_CreatePS(dev, bc.data(), bc.size(), nullptr, &v.ps[1])) && v.ps[1]) {
                Logf("[OPT] Built DXBC PS_d92abbacc48d054b v1 (1-tap fog, %zu bytes)\n", bc.size());
            }
        } else {
            Logf("[OPT] FAILED DXBC PS_d92a\n");
        }
    } else if (h == 0x63881dde4a5aa775ULL) {
        if (opt_shaders::CompileHLSL(g_d3dCompiler, opt_shaders::HLSL_PS_6388, "main", "ps_5_0", bc, err)) {
            if (SUCCEEDED(o_CreatePS(dev, bc.data(), bc.size(), nullptr, &v.ps[1])) && v.ps[1]) {
                Logf("[OPT] Built HLSL PS_63881dde4a5aa775 variant 1 (alpha==0 discard + HDR identity, %zu bytes)\n", bc.size());
            }
        } else {
            Logf("[OPT] FAILED HLSL PS_6388: %s\n", err.c_str());
        }
    }
    bool anyPS = false;
    for (int i = 1; i < 8; ++i) if (v.ps[i]) anyPS = true;
    if (anyPS) {
        std::lock_guard<std::mutex> lk(g_resMutex);
        g_optVariants[orig] = v;
    }
}

static void BuildOptCSVariants(ID3D11Device* dev, uint64_t h, const void* origBc, SIZE_T origLen, ID3D11ComputeShader* orig) {
    if (h != 0xf95fcb5f42008421ULL && h != 0xe7f85c3aa46653a5ULL &&
        h != 0xbffa24871e119bd0ULL && h != 0xae4a5d38d88e3370ULL) return;
    EnsureCompiler();
    OptShaderVariants v;
    std::vector<uint8_t> bc;
    std::string err;
    if (h == 0xf95fcb5f42008421ULL) {
        if (opt_shaders::CompileHLSL(g_d3dCompiler, opt_shaders::HLSL_CS_F95F, "main", "cs_5_0", bc, err)) {
            if (SUCCEEDED(o_CreateCS(dev, bc.data(), bc.size(), nullptr, &v.cs[1])) && v.cs[1]) {
                Logf("[OPT] Built HLSL CS_f95fcb5f42008421 variant 1 (carry-z0, %zu bytes)\n", bc.size());
            }
        } else {
            Logf("[OPT] FAILED HLSL CS_f95f: %s\n", err.c_str());
        }
    } else if (h == 0xe7f85c3aa46653a5ULL) {
        if (opt_shaders::CompileHLSL(g_d3dCompiler, opt_shaders::HLSL_CS_E7F8, "main", "cs_5_0", bc, err)) {
            if (SUCCEEDED(o_CreateCS(dev, bc.data(), bc.size(), nullptr, &v.cs[1])) && v.cs[1]) {
                Logf("[OPT] Built HLSL CS_e7f85c3aa46653a5 variant 1 (LDS [8][9] transpose, %zu bytes)\n", bc.size());
            }
        } else {
            Logf("[OPT] FAILED HLSL CS_e7f8: %s\n", err.c_str());
        }
    } else if (h == 0xbffa24871e119bd0ULL) {
        // Mode 1: 92->69 steps, -60->-45 (24..72 steps)
        dxbc_utils::DwordPatch p1[2] = {
            { 461, 0xc2700000u, dxbc_utils::FloatToU32(-45.0f) },
            { 463, 0x42b80000u, dxbc_utils::FloatToU32(69.0f)  }
        };
        if (dxbc_utils::PatchShexDwords(origBc, origLen, p1, 2, bc)) {
            if (SUCCEEDED(o_CreateCS(dev, bc.data(), bc.size(), nullptr, &v.cs[1])) && v.cs[1]) {
                Logf("[OPT] Built DXBC-patched CS_bffa24871e119bd0 variant 1 (24-72 steps)\n");
            }
        } else {
            Logf("[OPT] FAILED DXBC patch CS_bffa M1\n");
        }
        // Mode 2: 92->52 steps, -60->-32 (20..52 steps)
        bc.clear();
        dxbc_utils::DwordPatch p2[2] = {
            { 461, 0xc2700000u, dxbc_utils::FloatToU32(-32.0f) },
            { 463, 0x42b80000u, dxbc_utils::FloatToU32(52.0f)  }
        };
        if (dxbc_utils::PatchShexDwords(origBc, origLen, p2, 2, bc)) {
            if (SUCCEEDED(o_CreateCS(dev, bc.data(), bc.size(), nullptr, &v.cs[2])) && v.cs[2]) {
                Logf("[OPT] Built DXBC-patched CS_bffa24871e119bd0 variant 2 (20-52 steps)\n");
            }
        }
        // Mode 3: 20-52 steps + v6 M1 exact zero-density 178-inst skip
        bc.clear();
        if (dxbc_utils::BuildV6Cloud(origBc, origLen, 2, bc)) {
            if (SUCCEEDED(o_CreateCS(dev, bc.data(), bc.size(), nullptr, &v.cs[3])) && v.cs[3]) {
                Logf("[OPT] Built DXBC CS_bffa24871e119bd0 variant 3 (20-52 + M1 zero-density skip, %zu bytes)\n", bc.size());
            }
        } else {
            Logf("[OPT] FAILED DXBC CS_bffa v3\n");
        }
    } else if (h == 0xae4a5d38d88e3370ULL) {
        // Mode 3: v6 in-place DXBC fy>0 reject (same length & temp count, bit-exact)
        bc.clear();
        if (dxbc_utils::BuildV6Probes(origBc, origLen, bc)) {
            if (SUCCEEDED(o_CreateCS(dev, bc.data(), bc.size(), nullptr, &v.cs[3])) && v.cs[3]) {
                Logf("[OPT] Built DXBC CS_ae4a5d38d88e3370 variant 3 (in-place fy>0 bit-exact, %zu bytes)\n", bc.size());
            }
        } else {
            Logf("[OPT] FAILED DXBC CS_ae4a v3\n");
        }
    }
    bool anyCS = false;
    for (int i = 1; i < 5; ++i) if (v.cs[i]) anyCS = true;
    if (anyCS) {
        std::lock_guard<std::mutex> lk(g_resMutex);
        g_optVariants[orig] = v;
    }
}

static HRESULT STDMETHODCALLTYPE hk_CreateVS(ID3D11Device* dev, const void* bc, SIZE_T len, ID3D11ClassLinkage* cl, ID3D11VertexShader** out) {
    g_frameCreates.fetch_add(1, std::memory_order_relaxed);
    HRESULT hr = o_CreateVS(dev, bc, len, cl, out);
    if (SUCCEEDED(hr) && out && *out) RegisterShader('V', bc, len, *out);
    return hr;
}

static HRESULT STDMETHODCALLTYPE hk_CreatePS(ID3D11Device* dev, const void* bc, SIZE_T len, ID3D11ClassLinkage* cl, ID3D11PixelShader** out) {
    g_frameCreates.fetch_add(1, std::memory_order_relaxed);
    HRESULT hr = o_CreatePS(dev, bc, len, cl, out);
    if (SUCCEEDED(hr) && out && *out) {
        uint64_t h = RegisterShader('P', bc, len, *out);
        BuildOptPSVariants(dev, h, bc, len, *out);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE hk_CreateCS(ID3D11Device* dev, const void* bc, SIZE_T len, ID3D11ClassLinkage* cl, ID3D11ComputeShader** out) {
    g_frameCreates.fetch_add(1, std::memory_order_relaxed);
    HRESULT hr = o_CreateCS(dev, bc, len, cl, out);
    if (SUCCEEDED(hr) && out && *out) {
        uint64_t h = RegisterShader('C', bc, len, *out);
        BuildOptCSVariants(dev, h, bc, len, *out);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE hk_CreateDeferredContext(ID3D11Device* dev, UINT flags, ID3D11DeviceContext** out) {
    HRESULT hr = o_CreateDeferredContext(dev, flags, out);
    if (SUCCEEDED(hr) && out && *out) {
        HookDeferredContext(*out);
    }
    return hr;
}

// ============================================================================
// Immediate Context Hooks
// ============================================================================
static inline void NoteFirstDraw() {
    if (!g_seenFirstDraw && g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle) {
        g_seenFirstDraw = true;
        g_firstDrawMs = NowMs();
    }
}

static void STDMETHODCALLTYPE hk_PSSetShader(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps, ID3D11ClassInstance* const* ci, UINT n) {
    if (ctx == g_immCtx) {
        uint64_t h = 0;
        ID3D11PixelShader* actual = (n == 0) ? ResolveOptPS(ps, h) : (h = LookupShaderHash(ps), ps);
        g_immState.psHash = h;
        if (h == 0x9fff2cf27a377a6aULL && g_opt.nullps.load(std::memory_order_relaxed) && !g_immState.rtv0 && g_immState.dsv && n == 0) {
            actual = nullptr;
        }
        if (n == 0 && g_opt.state.load(std::memory_order_relaxed) && g_immState.hasPS && actual == g_immState.lastBoundPS) {
            if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle) g_api.stateSkipped++;
            return;
        }
        g_immState.lastBoundPS = actual;
        g_immState.hasPS = true;
        o_PSSetShader(ctx, actual, ci, n);
        return;
    }
    o_PSSetShader(ctx, ps, ci, n);
}

static void STDMETHODCALLTYPE hk_VSSetShader(ID3D11DeviceContext* ctx, ID3D11VertexShader* vs, ID3D11ClassInstance* const* ci, UINT n) {
    if (ctx == g_immCtx) {
        if (n == 0 && g_opt.state.load(std::memory_order_relaxed) && g_immState.hasVS && vs == g_immState.lastBoundVS) {
            if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle) g_api.stateSkipped++;
            return;
        }
        g_immState.vsHash = LookupShaderHash(vs);
        g_immState.lastBoundVS = vs;
        g_immState.hasVS = true;
    }
    o_VSSetShader(ctx, vs, ci, n);
}

static void STDMETHODCALLTYPE hk_CSSetShader(ID3D11DeviceContext* ctx, ID3D11ComputeShader* cs, ID3D11ClassInstance* const* ci, UINT n) {
    if (ctx == g_immCtx) {
        uint64_t h = 0;
        ID3D11ComputeShader* actual = (n == 0) ? ResolveOptCS(cs, h) : (h = LookupShaderHash(cs), cs);
        g_immState.csHash = h;
        if (n == 0 && g_opt.state.load(std::memory_order_relaxed) && g_immState.hasCS && actual == g_immState.lastBoundCS) {
            if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle) g_api.stateSkipped++;
            return;
        }
        g_immState.lastBoundCS = actual;
        g_immState.hasCS = true;
        o_CSSetShader(ctx, actual, ci, n);
        return;
    }
    o_CSSetShader(ctx, cs, ci, n);
}

static void STDMETHODCALLTYPE hk_IASetInputLayout(ID3D11DeviceContext* ctx, ID3D11InputLayout* il) {
    if (ctx == g_immCtx && g_opt.state.load(std::memory_order_relaxed) >= 2) {
        if (g_immState.hasIL && il == g_immState.lastIL) {
            if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle) g_api.stateSkipped++;
            return;
        }
        g_immState.lastIL = il;
        g_immState.hasIL = true;
    }
    o_IASetInputLayout(ctx, il);
}

static void STDMETHODCALLTYPE hk_IASetPrimitiveTopology(ID3D11DeviceContext* ctx, D3D11_PRIMITIVE_TOPOLOGY topo) {
    if (ctx == g_immCtx && g_opt.state.load(std::memory_order_relaxed) >= 2) {
        if (g_immState.hasTopo && topo == g_immState.lastTopo) {
            if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle) g_api.stateSkipped++;
            return;
        }
        g_immState.lastTopo = topo;
        g_immState.hasTopo = true;
    }
    o_IASetPrimitiveTopology(ctx, topo);
}

static void STDMETHODCALLTYPE hk_OMSetBlendState(ID3D11DeviceContext* ctx, ID3D11BlendState* bs, const FLOAT bf[4], UINT mask) {
    if (ctx == g_immCtx && g_opt.state.load(std::memory_order_relaxed) >= 2) {
        FLOAT f0 = bf ? bf[0] : 1.0f, f1 = bf ? bf[1] : 1.0f, f2 = bf ? bf[2] : 1.0f, f3 = bf ? bf[3] : 1.0f;
        if (g_immState.hasBlend && bs == g_immState.lastBlend && mask == g_immState.lastSampleMask &&
            f0 == g_immState.lastBlendFactor[0] && f1 == g_immState.lastBlendFactor[1] &&
            f2 == g_immState.lastBlendFactor[2] && f3 == g_immState.lastBlendFactor[3]) {
            if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle) g_api.stateSkipped++;
            return;
        }
        g_immState.lastBlend = bs;
        g_immState.lastBlendFactor[0] = f0; g_immState.lastBlendFactor[1] = f1;
        g_immState.lastBlendFactor[2] = f2; g_immState.lastBlendFactor[3] = f3;
        g_immState.lastSampleMask = mask;
        g_immState.hasBlend = true;
    }
    o_OMSetBlendState(ctx, bs, bf, mask);
}

static void STDMETHODCALLTYPE hk_OMSetDepthStencilState(ID3D11DeviceContext* ctx, ID3D11DepthStencilState* ds, UINT ref) {
    if (ctx == g_immCtx && g_opt.state.load(std::memory_order_relaxed) >= 2) {
        if (g_immState.hasDS && ds == g_immState.lastDS && ref == g_immState.lastStencilRef) {
            if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle) g_api.stateSkipped++;
            return;
        }
        g_immState.lastDS = ds;
        g_immState.lastStencilRef = ref;
        g_immState.hasDS = true;
    }
    o_OMSetDepthStencilState(ctx, ds, ref);
}

static void STDMETHODCALLTYPE hk_RSSetState(ID3D11DeviceContext* ctx, ID3D11RasterizerState* rs) {
    if (ctx == g_immCtx && g_opt.state.load(std::memory_order_relaxed) >= 2) {
        if (g_immState.hasRS && rs == g_immState.lastRS) {
            if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle) g_api.stateSkipped++;
            return;
        }
        g_immState.lastRS = rs;
        g_immState.hasRS = true;
    }
    o_RSSetState(ctx, rs);
}

static void STDMETHODCALLTYPE hk_ClearState(ID3D11DeviceContext* ctx) {
    if (ctx == g_immCtx) {
        InvalidateImmStateCache();
        g_immState.rtv0 = nullptr;
        g_immState.dsv = nullptr;
        g_immState.dsvCsmSlice = -1;
        g_immState.isUiMaskRT = false;
        g_immState.rawVpCount = 0;
        g_immState.rawScCount = 0;
    }
    o_ClearState(ctx);
}

static void STDMETHODCALLTYPE hk_CSSetSRV(ID3D11DeviceContext* ctx, UINT start, UINT num, ID3D11ShaderResourceView* const* srvs) {
    if (ctx == g_immCtx && g_tracingFrame) {
        for (UINT i = 0; i < num; ++i) {
            UINT slot = start + i;
            if (slot < 8) g_immState.csSRVs[slot] = srvs ? srvs[i] : nullptr;
        }
    }
    o_CSSetSRV(ctx, start, num, srvs);
}

static void STDMETHODCALLTYPE hk_CSSetUAV(ID3D11DeviceContext* ctx, UINT start, UINT num, ID3D11UnorderedAccessView* const* uavs, const UINT* init) {
    if (ctx == g_immCtx && g_tracingFrame) {
        for (UINT i = 0; i < num; ++i) {
            UINT slot = start + i;
            if (slot < 4) g_immState.csUAVs[slot] = uavs ? uavs[i] : nullptr;
        }
    }
    o_CSSetUAV(ctx, start, num, uavs, init);
}

static void STDMETHODCALLTYPE hk_ClearUAVUint(ID3D11DeviceContext* ctx, ID3D11UnorderedAccessView* uav, const UINT vals[4]) {
    if (ctx == g_immCtx && g_tracingFrame) TraceAddOp("CLEAR_UAV_U", DescribeViewPtr(uav));
    o_ClearUAVUint(ctx, uav, vals);
}

static void STDMETHODCALLTYPE hk_ClearUAVFloat(ID3D11DeviceContext* ctx, ID3D11UnorderedAccessView* uav, const FLOAT vals[4]) {
    if (ctx == g_immCtx && g_tracingFrame) TraceAddOp("CLEAR_UAV_F", DescribeViewPtr(uav));
    o_ClearUAVFloat(ctx, uav, vals);
}

static void ApplyUiMaskViewportScissor(ID3D11DeviceContext* ctx, bool scale) {
    if (g_immState.rawVpCount > 0 && o_RSSetVP) {
        D3D11_VIEWPORT vps[16];
        UINT n = g_immState.rawVpCount;
        for (UINT i = 0; i < n; ++i) {
            vps[i] = g_immState.rawVps[i];
            if (scale) {
                vps[i].TopLeftX *= (2.0f / 3.0f);
                vps[i].TopLeftY *= (2.0f / 3.0f);
                vps[i].Width    *= (2.0f / 3.0f);
                vps[i].Height   *= (2.0f / 3.0f);
            }
        }
        o_RSSetVP(ctx, n, vps);
    }
    if (g_immState.rawScCount > 0 && o_RSSetScissorRects) {
        D3D11_RECT sc[16];
        UINT n = g_immState.rawScCount;
        for (UINT i = 0; i < n; ++i) {
            sc[i] = g_immState.rawSc[i];
            if (scale) {
                sc[i].left   = (LONG)std::lround((double)sc[i].left   * (2.0 / 3.0));
                sc[i].top    = (LONG)std::lround((double)sc[i].top    * (2.0 / 3.0));
                sc[i].right  = (LONG)std::lround((double)sc[i].right  * (2.0 / 3.0));
                sc[i].bottom = (LONG)std::lround((double)sc[i].bottom * (2.0 / 3.0));
            }
        }
        o_RSSetScissorRects(ctx, n, sc);
    }
}

static void STDMETHODCALLTYPE hk_OMSetRT(ID3D11DeviceContext* ctx, UINT n, ID3D11RenderTargetView* const* rtvs, ID3D11DepthStencilView* dsv) {
    bool prevUi = false, nowUi = false;
    if (ctx == g_immCtx) {
        prevUi = g_immState.isUiMaskRT;
        g_immState.rtv0 = (n > 0 && rtvs) ? rtvs[0] : nullptr;
        g_immState.dsv = dsv;
        g_immState.dsvCsmSlice = LookupCsmSlice(dsv);
        nowUi = LookupIsUiMaskRtv(g_immState.rtv0);
        g_immState.isUiMaskRT = nowUi;
    }
    o_OMSetRT(ctx, n, rtvs, dsv);
    if (ctx == g_immCtx && prevUi != nowUi) {
        ApplyUiMaskViewportScissor(ctx, nowUi);
    }
}

static void STDMETHODCALLTYPE hk_OMSetRTUAV(ID3D11DeviceContext* ctx, UINT n, ID3D11RenderTargetView* const* rtvs, ID3D11DepthStencilView* dsv, UINT uStart, UINT uNum, ID3D11UnorderedAccessView* const* uavs, const UINT* init) {
    bool prevUi = false, nowUi = false;
    if (ctx == g_immCtx) {
        prevUi = g_immState.isUiMaskRT;
        g_immState.rtv0 = (n > 0 && rtvs) ? rtvs[0] : nullptr;
        g_immState.dsv = dsv;
        g_immState.dsvCsmSlice = LookupCsmSlice(dsv);
        nowUi = LookupIsUiMaskRtv(g_immState.rtv0);
        g_immState.isUiMaskRT = nowUi;
    }
    o_OMSetRTUAV(ctx, n, rtvs, dsv, uStart, uNum, uavs, init);
    if (ctx == g_immCtx && prevUi != nowUi) {
        ApplyUiMaskViewportScissor(ctx, nowUi);
    }
}

static void STDMETHODCALLTYPE hk_RSSetVP(ID3D11DeviceContext* ctx, UINT n, const D3D11_VIEWPORT* vps) {
    if (ctx == g_immCtx) {
        if (n == 0 || !vps) {
            g_immState.rawVpCount = 0;
        } else {
            UINT cnt = std::min<UINT>(n, 16u);
            g_immState.rawVpCount = cnt;
            memcpy(g_immState.rawVps, vps, cnt * sizeof(D3D11_VIEWPORT));
            g_immState.vpW = (UINT)vps[0].Width;
            g_immState.vpH = (UINT)vps[0].Height;
            if (g_immState.isUiMaskRT) {
                D3D11_VIEWPORT scaled[16];
                for (UINT i = 0; i < cnt; ++i) {
                    scaled[i] = vps[i];
                    scaled[i].TopLeftX *= (2.0f / 3.0f);
                    scaled[i].TopLeftY *= (2.0f / 3.0f);
                    scaled[i].Width    *= (2.0f / 3.0f);
                    scaled[i].Height   *= (2.0f / 3.0f);
                }
                o_RSSetVP(ctx, cnt, scaled);
                return;
            }
        }
    }
    o_RSSetVP(ctx, n, vps);
}

static void STDMETHODCALLTYPE hk_RSSetScissorRects(ID3D11DeviceContext* ctx, UINT n, const D3D11_RECT* rects) {
    if (ctx == g_immCtx) {
        if (n == 0 || !rects) {
            g_immState.rawScCount = 0;
        } else {
            UINT cnt = std::min<UINT>(n, 16u);
            g_immState.rawScCount = cnt;
            memcpy(g_immState.rawSc, rects, cnt * sizeof(D3D11_RECT));
            if (g_immState.isUiMaskRT) {
                D3D11_RECT scaled[16];
                for (UINT i = 0; i < cnt; ++i) {
                    scaled[i].left   = (LONG)std::lround((double)rects[i].left   * (2.0 / 3.0));
                    scaled[i].top    = (LONG)std::lround((double)rects[i].top    * (2.0 / 3.0));
                    scaled[i].right  = (LONG)std::lround((double)rects[i].right  * (2.0 / 3.0));
                    scaled[i].bottom = (LONG)std::lround((double)rects[i].bottom * (2.0 / 3.0));
                }
                o_RSSetScissorRects(ctx, cnt, scaled);
                return;
            }
        }
    }
    o_RSSetScissorRects(ctx, n, rects);
}

static int BeginDrawEvent(ID3D11DeviceContext* ctx) {
    if (ctx == g_immCtx) {
        g_liveFrameDraws++;
        if (g_tracingFrame) TraceAddDraw();
    }
    NoteFirstDraw();
    if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle && ctx == g_immCtx) {
        g_api.draws++;
        g_curFrameDetail.draws++;
    }
    if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::GpuProfile || ctx != g_immCtx) return -1;
    uint64_t h = g_immState.psHash ? g_immState.psHash : g_immState.vsHash;
    char kind = g_immState.psHash ? 'P' : 'V';
    char key[96], lbl[64];
    std::string rt = LookupRTDesc(g_immState.rtv0, g_immState.dsv);
    snprintf(lbl, sizeof(lbl), "%cS_%016llx", kind, (unsigned long long)h);
    snprintf(key, sizeof(key), "%s|%s", lbl, rt.c_str());
    return BeginGpuEvent(ctx, key, lbl, rt, h, kind, 1);
}

static inline bool ShouldSkipCsmSlice(int slice) {
    if (slice < 2 || g_opt.csm.load(std::memory_order_relaxed) == 0 || g_cadenceWarmup.load(std::memory_order_relaxed) > 0)
        return false;
    if (slice == 2) return (g_totalFrames & 1ULL) != 0; // Far cascade 2: 1/2 rate
    if (slice == 3) return (g_totalFrames & 3ULL) != 0; // Ultra-far cascade 3: 1/4 rate
    return false;
}

static inline bool ShouldSkipDraw(ID3D11DeviceContext* ctx) {
    if (ctx != g_immCtx || g_cadenceWarmup.load(std::memory_order_relaxed) > 0) return false;
    if (g_immState.dsvCsmSlice >= 2 && ShouldSkipCsmSlice(g_immState.dsvCsmSlice)) return true;
    if (g_immState.psHash == 0x9a512fc0f40b9edaULL) {
        int r = g_opt.fft_rate.load(std::memory_order_relaxed);
        if (r > 1 && (g_totalFrames % (uint64_t)r) != 0) return true;
    }
    return false;
}

static void STDMETHODCALLTYPE hk_DrawIndexed(ID3D11DeviceContext* ctx, UINT c, UINT s, INT b) {
    if (ShouldSkipDraw(ctx)) return;
    int ev = BeginDrawEvent(ctx);
    o_DrawIndexed(ctx, c, s, b);
    EndGpuEvent(ctx, ev);
}
static void STDMETHODCALLTYPE hk_Draw(ID3D11DeviceContext* ctx, UINT c, UINT s) {
    if (ShouldSkipDraw(ctx)) return;
    int ev = BeginDrawEvent(ctx);
    o_Draw(ctx, c, s);
    EndGpuEvent(ctx, ev);
}
static void STDMETHODCALLTYPE hk_DrawIndexedInstanced(ID3D11DeviceContext* ctx, UINT ic, UINT inc, UINT sil, INT bvl, UINT sil2) {
    if (ShouldSkipDraw(ctx)) return;
    int ev = BeginDrawEvent(ctx);
    o_DrawIndexedInstanced(ctx, ic, inc, sil, bvl, sil2);
    EndGpuEvent(ctx, ev);
}
static void STDMETHODCALLTYPE hk_DrawInstanced(ID3D11DeviceContext* ctx, UINT vc, UINT ic, UINT sv, UINT si) {
    if (ShouldSkipDraw(ctx)) return;
    int ev = BeginDrawEvent(ctx);
    o_DrawInstanced(ctx, vc, ic, sv, si);
    EndGpuEvent(ctx, ev);
}
static void STDMETHODCALLTYPE hk_DrawIndexedInstancedIndirect(ID3D11DeviceContext* ctx, ID3D11Buffer* b, UINT o) {
    if (ShouldSkipDraw(ctx)) return;
    int ev = BeginDrawEvent(ctx);
    o_DrawIndexedInstancedIndirect(ctx, b, o);
    EndGpuEvent(ctx, ev);
}
static void STDMETHODCALLTYPE hk_DrawInstancedIndirect(ID3D11DeviceContext* ctx, ID3D11Buffer* b, UINT o) {
    if (ShouldSkipDraw(ctx)) return;
    int ev = BeginDrawEvent(ctx);
    o_DrawInstancedIndirect(ctx, b, o);
    EndGpuEvent(ctx, ev);
}

static int BeginDispatchEvent(ID3D11DeviceContext* ctx) {
    NoteFirstDraw();
    if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle && ctx == g_immCtx) g_api.dispatches++;
    if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::GpuProfile || ctx != g_immCtx) return -1;
    char lbl[64];
    snprintf(lbl, sizeof(lbl), "CS_%016llx", (unsigned long long)g_immState.csHash);
    return BeginGpuEvent(ctx, lbl, lbl, "compute", g_immState.csHash, 'C', 1);
}

static void STDMETHODCALLTYPE hk_Dispatch(ID3D11DeviceContext* ctx, UINT x, UINT y, UINT z) {
    if (ctx == g_immCtx) {
        if (g_tracingFrame) TraceAddDispatch(x, y, z, false);
        if (g_cadenceWarmup.load(std::memory_order_relaxed) <= 0) {
            uint64_t h = g_immState.csHash;
            int vr = g_opt.vol_rate.load(std::memory_order_relaxed);
            if (vr > 1 && (g_totalFrames % (uint64_t)vr) != 0 && IsVolFogCS(h)) return;
            int sr = g_opt.sky_rate.load(std::memory_order_relaxed);
            if (sr > 1 && (g_totalFrames % (uint64_t)sr) != 0 && IsSkyCubeCS(h)) return;
            int fr = g_opt.fft_rate.load(std::memory_order_relaxed);
            if (fr > 1 && (g_totalFrames % (uint64_t)fr) != 0 && IsOceanFftCS(h)) return;
        }
    }
    int ev = BeginDispatchEvent(ctx);
    o_Dispatch(ctx, x, y, z);
    EndGpuEvent(ctx, ev);
}
static void STDMETHODCALLTYPE hk_DispatchIndirect(ID3D11DeviceContext* ctx, ID3D11Buffer* b, UINT o) {
    if (ctx == g_immCtx && g_tracingFrame) TraceAddDispatch(0, 0, 0, true);
    int ev = BeginDispatchEvent(ctx);
    o_DispatchIndirect(ctx, b, o);
    EndGpuEvent(ctx, ev);
}

static void STDMETHODCALLTYPE hk_ExecuteCommandList(ID3D11DeviceContext* ctx, ID3D11CommandList* cl, BOOL restore) {
    if (ctx == g_immCtx) g_liveFrameCL++;
    NoteFirstDraw();
    int mode = g_profMode.load(std::memory_order_relaxed);
    int ev = -1;
    double t0 = 0.0;
    if (mode != (int)ProfMode::Idle && ctx == g_immCtx) {
        g_api.execCL++;
        t0 = NowMs();
        if (mode == (int)ProfMode::GpuProfile) {
            CmdListMeta meta;
            {
                std::lock_guard<std::mutex> lk(g_ctxMutex);
                auto it = g_cmdLists.find(cl);
                if (it != g_cmdLists.end()) meta = it->second;
            }
            char lbl[64], key[112];
            if (meta.dominantHash) {
                snprintf(lbl, sizeof(lbl), "CL_%cS_%016llx", meta.dominantKind, (unsigned long long)meta.dominantHash);
            } else {
                snprintf(lbl, sizeof(lbl), "CL_empty_or_state");
            }
            snprintf(key, sizeof(key), "%s|%s", lbl, meta.rtDesc.c_str());
            ev = BeginGpuEvent(ctx, key, lbl, meta.rtDesc.empty() ? "-" : meta.rtDesc,
                               meta.dominantHash, meta.dominantKind, meta.draws + meta.dispatches);
        }
    }
    o_ExecuteCommandList(ctx, cl, restore);
    if (ctx == g_immCtx && !restore) InvalidateImmStateCache();
    EndGpuEvent(ctx, ev);
    if (t0 > 0.0) g_api.execCLCpuMs += (NowMs() - t0);
}

static HRESULT STDMETHODCALLTYPE hk_Map(ID3D11DeviceContext* ctx, ID3D11Resource* res, UINT sub, D3D11_MAP mt, UINT fl, D3D11_MAPPED_SUBRESOURCE* mr) {
    if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle && ctx == g_immCtx) {
        g_api.maps++;
        g_curFrameDetail.maps++;
        double t0 = NowMs();
        HRESULT hr = o_Map(ctx, res, sub, mt, fl, mr);
        double dt = NowMs() - t0;
        g_api.mapMs += dt;
        g_curFrameDetail.mapMs += dt;
        return hr;
    }
    return o_Map(ctx, res, sub, mt, fl, mr);
}

static void STDMETHODCALLTYPE hk_UpdateSubres(ID3D11DeviceContext* ctx, ID3D11Resource* res, UINT sub, const D3D11_BOX* box, const void* data, UINT rp, UINT dp) {
    if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle && ctx == g_immCtx) {
        g_api.updateSubres++;
        g_curFrameDetail.updSubs++;
        double t0 = NowMs();
        o_UpdateSubres(ctx, res, sub, box, data, rp, dp);
        double dt = NowMs() - t0;
        g_api.updateSubresMs += dt;
        g_curFrameDetail.updSubMs += dt;
        return;
    }
    o_UpdateSubres(ctx, res, sub, box, data, rp, dp);
}

static void STDMETHODCALLTYPE hk_CopySubres(ID3D11DeviceContext* ctx, ID3D11Resource* d, UINT ds, UINT dx, UINT dy, UINT dz, ID3D11Resource* s, UINT ss, const D3D11_BOX* b) {
    if (ctx == g_immCtx && g_tracingFrame) {
        char buf[256];
        snprintf(buf, sizeof(buf), "dst=%s[%u] <- src=%s[%u]", DescribeResPtr(d).c_str(), ds, DescribeResPtr(s).c_str(), ss);
        TraceAddOp("COPY_SUB", buf);
    }
    int ev = -1;
    if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle && ctx == g_immCtx) {
        g_api.copies++;
        ev = BeginGpuEvent(ctx, "CopySubresourceRegion", "CopySubresourceRegion", "-", 0, 'X', 1);
    }
    o_CopySubres(ctx, d, ds, dx, dy, dz, s, ss, b);
    EndGpuEvent(ctx, ev);
}

static void STDMETHODCALLTYPE hk_CopyRes(ID3D11DeviceContext* ctx, ID3D11Resource* d, ID3D11Resource* s) {
    if (ctx == g_immCtx && g_tracingFrame) {
        TraceAddOp("COPY_RES", "dst=" + DescribeResPtr(d) + " <- src=" + DescribeResPtr(s));
    }
    int ev = -1;
    if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle && ctx == g_immCtx) {
        g_api.copies++;
        ev = BeginGpuEvent(ctx, "CopyResource", "CopyResource", "-", 0, 'X', 1);
    }
    o_CopyRes(ctx, d, s);
    EndGpuEvent(ctx, ev);
}

static void STDMETHODCALLTYPE hk_ClearRTV(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv, const FLOAT col[4]) {
    if (ctx == g_immCtx && g_tracingFrame) TraceAddOp("CLEAR_RTV", DescribeViewPtr(rtv));
    int ev = -1;
    if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle && ctx == g_immCtx) {
        g_api.clears++;
        ev = BeginGpuEvent(ctx, "ClearRTV", "ClearRTV", LookupRTDesc(rtv, nullptr), 0, 'X', 1);
    }
    o_ClearRTV(ctx, rtv, col);
    EndGpuEvent(ctx, ev);
}

static void STDMETHODCALLTYPE hk_ClearDSV(ID3D11DeviceContext* ctx, ID3D11DepthStencilView* dsv, UINT fl, FLOAT d, UINT8 s) {
    if (ctx == g_immCtx && ShouldSkipCsmSlice(LookupCsmSlice(dsv))) return;
    if (ctx == g_immCtx && g_tracingFrame) TraceAddOp("CLEAR_DSV", DescribeViewPtr(dsv));
    int ev = -1;
    if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle && ctx == g_immCtx) {
        g_api.clears++;
        ev = BeginGpuEvent(ctx, "ClearDSV", "ClearDSV", LookupRTDesc(nullptr, dsv), 0, 'X', 1);
    }
    o_ClearDSV(ctx, dsv, fl, d, s);
    EndGpuEvent(ctx, ev);
}

static HRESULT STDMETHODCALLTYPE hk_GetData(ID3D11DeviceContext* ctx, ID3D11Asynchronous* a, void* d, UINT sz, UINT fl) {
    if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle && ctx == g_immCtx) {
        g_api.getData++;
        double t0 = NowMs();
        HRESULT hr = o_GetData(ctx, a, d, sz, fl);
        g_api.getDataMs += (NowMs() - t0);
        return hr;
    }
    return o_GetData(ctx, a, d, sz, fl);
}

static void STDMETHODCALLTYPE hk_Flush(ID3D11DeviceContext* ctx) {
    if (g_profMode.load(std::memory_order_relaxed) != (int)ProfMode::Idle && ctx == g_immCtx) {
        g_api.flushes++;
        double t0 = NowMs();
        o_Flush(ctx);
        g_api.flushMs += (NowMs() - t0);
        return;
    }
    o_Flush(ctx);
}

// ============================================================================
// Deferred Context Hooks (Multi-Threaded Command List Attribution for FFXV)
// ============================================================================
static void STDMETHODCALLTYPE hk_Def_PSSetShader(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps, ID3D11ClassInstance* const* ci, UINT n) {
    if (g_profMode.load(std::memory_order_relaxed) == (int)ProfMode::GpuProfile) {
        uint64_t h = LookupShaderHash(ps);
        std::lock_guard<std::mutex> lk(g_ctxMutex);
        GetDefStateLocked(ctx).psHash = h;
    }
    o_Def_PSSetShader(ctx, ps, ci, n);
}

static void STDMETHODCALLTYPE hk_Def_VSSetShader(ID3D11DeviceContext* ctx, ID3D11VertexShader* vs, ID3D11ClassInstance* const* ci, UINT n) {
    if (g_profMode.load(std::memory_order_relaxed) == (int)ProfMode::GpuProfile) {
        uint64_t h = LookupShaderHash(vs);
        std::lock_guard<std::mutex> lk(g_ctxMutex);
        GetDefStateLocked(ctx).vsHash = h;
    }
    o_Def_VSSetShader(ctx, vs, ci, n);
}

static void STDMETHODCALLTYPE hk_Def_CSSetShader(ID3D11DeviceContext* ctx, ID3D11ComputeShader* cs, ID3D11ClassInstance* const* ci, UINT n) {
    if (g_profMode.load(std::memory_order_relaxed) == (int)ProfMode::GpuProfile) {
        uint64_t h = LookupShaderHash(cs);
        std::lock_guard<std::mutex> lk(g_ctxMutex);
        GetDefStateLocked(ctx).csHash = h;
    }
    o_Def_CSSetShader(ctx, cs, ci, n);
}

static void STDMETHODCALLTYPE hk_Def_OMSetRT(ID3D11DeviceContext* ctx, UINT n, ID3D11RenderTargetView* const* rtvs, ID3D11DepthStencilView* dsv) {
    if (g_profMode.load(std::memory_order_relaxed) == (int)ProfMode::GpuProfile) {
        std::string rt = LookupRTDesc((n > 0 && rtvs) ? rtvs[0] : nullptr, dsv);
        std::lock_guard<std::mutex> lk(g_ctxMutex);
        auto& st = GetDefStateLocked(ctx);
        if (rt != "-") st.lastRT = rt;
    }
    o_Def_OMSetRT(ctx, n, rtvs, dsv);
}

static void STDMETHODCALLTYPE hk_Def_OMSetRTUAV(ID3D11DeviceContext* ctx, UINT n, ID3D11RenderTargetView* const* rtvs, ID3D11DepthStencilView* dsv, UINT uStart, UINT uNum, ID3D11UnorderedAccessView* const* uavs, const UINT* init) {
    if (g_profMode.load(std::memory_order_relaxed) == (int)ProfMode::GpuProfile) {
        std::string rt = LookupRTDesc((n > 0 && rtvs) ? rtvs[0] : nullptr, dsv);
        std::lock_guard<std::mutex> lk(g_ctxMutex);
        auto& st = GetDefStateLocked(ctx);
        if (rt != "-") st.lastRT = rt;
    }
    o_Def_OMSetRTUAV(ctx, n, rtvs, dsv, uStart, uNum, uavs, init);
}

static inline void RecordDefDraw(ID3D11DeviceContext* ctx) {
    if (g_profMode.load(std::memory_order_relaxed) == (int)ProfMode::GpuProfile) {
        std::lock_guard<std::mutex> lk(g_ctxMutex);
        auto& st = GetDefStateLocked(ctx);
        st.draws++;
        if (st.psHash) st.psCounts[st.psHash]++;
    }
}

static inline void RecordDefDispatch(ID3D11DeviceContext* ctx) {
    if (g_profMode.load(std::memory_order_relaxed) == (int)ProfMode::GpuProfile) {
        std::lock_guard<std::mutex> lk(g_ctxMutex);
        auto& st = GetDefStateLocked(ctx);
        st.dispatches++;
        if (st.csHash) st.csCounts[st.csHash]++;
    }
}

static void STDMETHODCALLTYPE hk_Def_DrawIndexed(ID3D11DeviceContext* c, UINT a, UINT b, INT d) { RecordDefDraw(c); o_Def_DrawIndexed(c, a, b, d); }
static void STDMETHODCALLTYPE hk_Def_Draw(ID3D11DeviceContext* c, UINT a, UINT b) { RecordDefDraw(c); o_Def_Draw(c, a, b); }
static void STDMETHODCALLTYPE hk_Def_DrawIndexedInstanced(ID3D11DeviceContext* c, UINT a, UINT b, UINT d, INT e, UINT f) { RecordDefDraw(c); o_Def_DrawIndexedInstanced(c, a, b, d, e, f); }
static void STDMETHODCALLTYPE hk_Def_DrawInstanced(ID3D11DeviceContext* c, UINT a, UINT b, UINT d, UINT e) { RecordDefDraw(c); o_Def_DrawInstanced(c, a, b, d, e); }
static void STDMETHODCALLTYPE hk_Def_DrawIndexedInstancedIndirect(ID3D11DeviceContext* c, ID3D11Buffer* b, UINT o) { RecordDefDraw(c); o_Def_DrawIndexedInstancedIndirect(c, b, o); }
static void STDMETHODCALLTYPE hk_Def_DrawInstancedIndirect(ID3D11DeviceContext* c, ID3D11Buffer* b, UINT o) { RecordDefDraw(c); o_Def_DrawInstancedIndirect(c, b, o); }
static void STDMETHODCALLTYPE hk_Def_Dispatch(ID3D11DeviceContext* c, UINT x, UINT y, UINT z) { RecordDefDispatch(c); o_Def_Dispatch(c, x, y, z); }
static void STDMETHODCALLTYPE hk_Def_DispatchIndirect(ID3D11DeviceContext* c, ID3D11Buffer* b, UINT o) { RecordDefDispatch(c); o_Def_DispatchIndirect(c, b, o); }

static HRESULT STDMETHODCALLTYPE hk_Def_FinishCommandList(ID3D11DeviceContext* ctx, BOOL restore, ID3D11CommandList** out) {
    HRESULT hr = o_Def_FinishCommandList(ctx, restore, out);
    if (SUCCEEDED(hr) && out && *out && g_profMode.load(std::memory_order_relaxed) == (int)ProfMode::GpuProfile) {
        std::lock_guard<std::mutex> lk(g_ctxMutex);
        auto& st = GetDefStateLocked(ctx);
        CmdListMeta meta;
        meta.draws = st.draws;
        meta.dispatches = st.dispatches;
        meta.rtDesc = st.lastRT;
        for (auto& kv : st.psCounts) {
            if (kv.second > meta.dominantCount) {
                meta.dominantCount = kv.second; meta.dominantHash = kv.first; meta.dominantKind = 'P';
            }
        }
        for (auto& kv : st.csCounts) {
            if (kv.second > meta.dominantCount) {
                meta.dominantCount = kv.second; meta.dominantHash = kv.first; meta.dominantKind = 'C';
            }
        }
        if (g_cmdLists.size() > 8192) g_cmdLists.clear();
        g_cmdLists[*out] = std::move(meta);
        st.draws = 0; st.dispatches = 0; st.psCounts.clear(); st.csCounts.clear(); st.lastRT.clear();
    }
    return hr;
}

static void HookDeferredContext(ID3D11DeviceContext* ctx) {
    if (!ctx || ctx == g_immCtx) return;
    if (*(void***)ctx == *(void***)g_immCtx) return; // Same vtable (already hooked)
    static std::atomic<bool> s_hookedDef{false};
    if (s_hookedDef.exchange(true)) return;
    PatchVtable(ctx, 9,   (void*)hk_Def_PSSetShader,                  (void**)&o_Def_PSSetShader);
    PatchVtable(ctx, 11,  (void*)hk_Def_VSSetShader,                  (void**)&o_Def_VSSetShader);
    PatchVtable(ctx, 12,  (void*)hk_Def_DrawIndexed,                  (void**)&o_Def_DrawIndexed);
    PatchVtable(ctx, 13,  (void*)hk_Def_Draw,                         (void**)&o_Def_Draw);
    PatchVtable(ctx, 20,  (void*)hk_Def_DrawIndexedInstanced,         (void**)&o_Def_DrawIndexedInstanced);
    PatchVtable(ctx, 21,  (void*)hk_Def_DrawInstanced,                (void**)&o_Def_DrawInstanced);
    PatchVtable(ctx, 33,  (void*)hk_Def_OMSetRT,                      (void**)&o_Def_OMSetRT);
    PatchVtable(ctx, 34,  (void*)hk_Def_OMSetRTUAV,                   (void**)&o_Def_OMSetRTUAV);
    PatchVtable(ctx, 39,  (void*)hk_Def_DrawIndexedInstancedIndirect, (void**)&o_Def_DrawIndexedInstancedIndirect);
    PatchVtable(ctx, 40,  (void*)hk_Def_DrawInstancedIndirect,        (void**)&o_Def_DrawInstancedIndirect);
    PatchVtable(ctx, 41,  (void*)hk_Def_Dispatch,                     (void**)&o_Def_Dispatch);
    PatchVtable(ctx, 42,  (void*)hk_Def_DispatchIndirect,             (void**)&o_Def_DispatchIndirect);
    PatchVtable(ctx, 69,  (void*)hk_Def_CSSetShader,                  (void**)&o_Def_CSSetShader);
    PatchVtable(ctx, 114, (void*)hk_Def_FinishCommandList,            (void**)&o_Def_FinishCommandList);
    Logf("[HOOK] Deferred ID3D11DeviceContext vtable hooked (separate vtable confirmed)\n");
}

// ============================================================================
// SwapChain Present Hook
// ============================================================================
static void WriteLiveHeartbeat() {
    double now = NowMs();
    if (g_liveLastTime == 0.0) { g_liveLastTime = now; g_liveLastFrames = g_totalFrames; return; }
    double dt = now - g_liveLastTime;
    if (dt >= 1000.0) {
        double fps = (double)(g_totalFrames - g_liveLastFrames) * 1000.0 / dt;
        EnsureOutDir();
        if (FILE* f = fopen("Z:\\home\\deck\\ffxv_opt\\live.txt", "w")) {
            fprintf(f, "frame=%llu fps=%.2f immDraws=%llu execCL=%llu shaders=%zu\n",
                    (unsigned long long)g_totalFrames, fps,
                    (unsigned long long)g_liveFrameDraws, (unsigned long long)g_liveFrameCL, g_shaders.size());
            fclose(f);
        }
        g_liveLastTime = now;
        g_liveLastFrames = g_totalFrames;
    }
    g_liveFrameDraws = 0;
    g_liveFrameCL = 0;
}

static HRESULT STDMETHODCALLTYPE hk_Present(IDXGISwapChain* sc, UINT syncInterval, UINT flags) {
    PFN_Present realPresent = o_Present;
    {
        void** vt = sc ? *(void***)sc : nullptr;
        std::lock_guard<std::mutex> lk(g_resMutex);
        auto it = g_origPresentByVt.find(vt);
        if (it != g_origPresentByVt.end() && it->second) realPresent = it->second;
    }

    // Re-entrancy guard: when Lumenveil (dxgi.dll) or Special K wraps Present and
    // calls through to the underlying DXVK swapchain, only run frame accounting once!
    struct DepthGuard {
        int d;
        DepthGuard() : d(++t_presentDepth) {}
        ~DepthGuard() { --t_presentDepth; }
    } dg;
    if (dg.d > 1) {
        return realPresent(sc, syncInterval, flags);
    }

    double nowEnter = NowMs();
    int mode = g_profMode.load(std::memory_order_relaxed);
    if (g_padHoldFrames.load(std::memory_order_relaxed) > 0) g_padHoldFrames.fetch_sub(1, std::memory_order_relaxed);

    if (!g_screenshotTag.empty()) {
        SaveScreenshotBMP(sc, g_screenshotTag);
        g_screenshotTag.clear();
    }

    if (g_tracingFrame) {
        FlushTraceDraw();
        EnsureOutDir();
        if (FILE* tf = fopen("Z:\\home\\deck\\ffxv_opt\\frame_trace.txt", "w")) {
            fprintf(tf, "=== FFXVDeckOpt v2 Ordered Single-Frame Trace (frame=%llu, %zu entries) ===\n",
                    (unsigned long long)g_totalFrames, g_traceLines.size());
            for (size_t i = 0; i < g_traceLines.size(); ++i) {
                fprintf(tf, "%4zu: %s\n", i, g_traceLines[i].c_str());
            }
            fclose(tf);
            Logf("[TRACE] Wrote frame_trace.txt (%zu entries)\n", g_traceLines.size());
        }
        g_traceLines.clear();
        g_tracingFrame = false;
    }

    if (mode != (int)ProfMode::Idle && g_lastPresentExit > 0.0) {
        g_cpuMs.push_back(nowEnter - g_lastPresentExit);
        if (g_seenFirstDraw) {
            double pre = g_firstDrawMs - g_lastPresentExit;
            double rend = nowEnter - g_firstDrawMs;
            g_api.preDrawMs += pre;
            g_api.renderMs += rend;
            g_curFrameDetail.preDrawMs = pre;
            g_curFrameDetail.renderMs = rend;
        }
    }

    if (mode == (int)ProfMode::GpuProfile && g_immCtx) {
        QueryFrame& qf = g_qframes[g_qWriteIdx];
        if (qf.active) {
            g_immCtx->End(qf.frameEnd);
            g_immCtx->End(qf.disjoint);
            qf.active = false;
            qf.pending = true;
            g_qWriteIdx = (g_qWriteIdx + 1) % QUERY_RING;
        }
    }

    HRESULT hr = realPresent(sc, syncInterval, flags);

    double nowExit = NowMs();
    uint32_t createsThisFrame = g_frameCreates.exchange(0, std::memory_order_relaxed);
    if (createsThisFrame > 25) {
        g_cadenceWarmup.store(30, std::memory_order_relaxed);
    } else if (g_cadenceWarmup.load(std::memory_order_relaxed) > 0) {
        g_cadenceWarmup.fetch_sub(1, std::memory_order_relaxed);
    }
    if (mode != (int)ProfMode::Idle && g_lastPresentEnter > 0.0) {
        double tot = nowEnter - g_lastPresentEnter;
        double pw = nowExit - nowEnter;
        g_frameMs.push_back(tot);
        g_presentWaitMs.push_back(pw);
        if (mode == (int)ProfMode::Bench) {
            g_curFrameDetail.idx = g_framesDone;
            g_curFrameDetail.totalMs = tot;
            g_curFrameDetail.presentMs = pw;
            g_curFrameDetail.creates = createsThisFrame;
            g_frameDetails.push_back(g_curFrameDetail);
        }
        g_framesDone++;
    }
    g_curFrameDetail = {};
    InvalidateImmStateCache();
    g_lastPresentEnter = nowEnter;
    g_lastPresentExit = nowExit;
    g_seenFirstDraw = false;
    g_totalFrames++;
    WriteLiveHeartbeat();

    if (mode == (int)ProfMode::GpuProfile && g_immCtx) {
        int rIdx = (g_qWriteIdx + 1) % QUERY_RING;
        if (g_qframes[rIdx].pending) ConsumeQueryFrame(g_immCtx, g_qframes[rIdx]);
    }

    if (mode != (int)ProfMode::Idle && g_framesDone >= g_targetFrames) {
        if (mode == (int)ProfMode::GpuProfile && g_immCtx) {
            for (int i = 0; i < QUERY_RING; ++i) {
                if (g_qframes[i].pending) ConsumeQueryFrame(g_immCtx, g_qframes[i]);
            }
        }
        WriteReport((ProfMode)mode);
        g_profMode.store((int)ProfMode::Idle, std::memory_order_release);
    }

    PollCommandFile();

    if (g_traceRequested.exchange(false, std::memory_order_acquire)) {
        g_traceLines.clear();
        g_traceDraw = {};
        memset(g_immState.csSRVs, 0, sizeof(g_immState.csSRVs));
        memset(g_immState.csUAVs, 0, sizeof(g_immState.csUAVs));
        g_tracingFrame = true;
    }

    if (g_profMode.load(std::memory_order_relaxed) == (int)ProfMode::GpuProfile && g_immCtx && g_queriesInited) {
        QueryFrame& nqf = g_qframes[g_qWriteIdx];
        if (nqf.pending) ConsumeQueryFrame(g_immCtx, nqf);
        if (nqf.disjoint && !nqf.active) {
            nqf.events.clear();
            g_immCtx->Begin(nqf.disjoint);
            g_immCtx->End(nqf.frameStart);
            nqf.active = true;
        }
    }

    return hr;
}

static void HookSwapChain(IDXGISwapChain* sc) {
    if (!sc) return;
    g_swapChain = sc;
    void** vt = *(void***)sc;
    if (!vt || vt[8] == (void*)hk_Present) return;
    void* orig = nullptr;
    if (PatchVtable(sc, 8, (void*)hk_Present, &orig)) {
        {
            std::lock_guard<std::mutex> lk(g_resMutex);
            g_origPresentByVt[vt] = (PFN_Present)orig;
        }
        if (!o_Present) o_Present = (PFN_Present)orig;
        Logf("[HOOK] IDXGISwapChain::Present hooked (%p, vt=%p, orig=%p)\n", (void*)sc, (void*)vt, orig);
    }
}

static HRESULT STDMETHODCALLTYPE hk_CreateSwapChain(IDXGIFactory* fac, IUnknown* dev, DXGI_SWAP_CHAIN_DESC* desc, IDXGISwapChain** out) {
    HRESULT hr = o_CreateSwapChain(fac, dev, desc, out);
    if (SUCCEEDED(hr) && out && *out) HookSwapChain(*out);
    return hr;
}

static HRESULT STDMETHODCALLTYPE hk_CreateSwapChainForHwnd(IDXGIFactory2* fac, IUnknown* dev, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1* desc, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fsd, IDXGIOutput* outp, IDXGISwapChain1** out) {
    HRESULT hr = o_CreateSwapChainForHwnd(fac, dev, hwnd, desc, fsd, outp, out);
    if (SUCCEEDED(hr) && out && *out) HookSwapChain(*out);
    return hr;
}

static void HookDeviceAndContext(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    if (dev) {
        g_device = dev;
        PatchVtable(dev, 5,  (void*)hk_CreateTexture2D,       (void**)&o_CreateTexture2D);
        PatchVtable(dev, 6,  (void*)hk_CreateTexture3D,       (void**)&o_CreateTexture3D);
        PatchVtable(dev, 7,  (void*)hk_CreateSRV,             (void**)&o_CreateSRV);
        PatchVtable(dev, 8,  (void*)hk_CreateUAV,             (void**)&o_CreateUAV);
        PatchVtable(dev, 9,  (void*)hk_CreateRTV,             (void**)&o_CreateRTV);
        PatchVtable(dev, 10, (void*)hk_CreateDSV,             (void**)&o_CreateDSV);
        PatchVtable(dev, 12, (void*)hk_CreateVS,              (void**)&o_CreateVS);
        PatchVtable(dev, 15, (void*)hk_CreatePS,              (void**)&o_CreatePS);
        PatchVtable(dev, 18, (void*)hk_CreateCS,              (void**)&o_CreateCS);
        PatchVtable(dev, 27, (void*)hk_CreateDeferredContext, (void**)&o_CreateDeferredContext);

        IDXGIDevice* dd = nullptr;
        if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dd))) {
            IDXGIAdapter* ad = nullptr;
            if (SUCCEEDED(dd->GetAdapter(&ad))) {
                IDXGIFactory* fac = nullptr;
                if (SUCCEEDED(ad->GetParent(__uuidof(IDXGIFactory), (void**)&fac))) {
                    PatchVtable(fac, 10, (void*)hk_CreateSwapChain, (void**)&o_CreateSwapChain);
                    IDXGIFactory2* fac2 = nullptr;
                    if (SUCCEEDED(fac->QueryInterface(__uuidof(IDXGIFactory2), (void**)&fac2))) {
                        PatchVtable(fac2, 15, (void*)hk_CreateSwapChainForHwnd, (void**)&o_CreateSwapChainForHwnd);
                        fac2->Release();
                    }
                    fac->Release();
                }
                ad->Release();
            }
            dd->Release();
        }
        Logf("[HOOK] ID3D11Device hooked (%p)\n", (void*)dev);
    }
    if (ctx) {
        g_immCtx = ctx;
        PatchVtable(ctx, 9,   (void*)hk_PSSetShader,                  (void**)&o_PSSetShader);
        PatchVtable(ctx, 11,  (void*)hk_VSSetShader,                  (void**)&o_VSSetShader);
        PatchVtable(ctx, 12,  (void*)hk_DrawIndexed,                  (void**)&o_DrawIndexed);
        PatchVtable(ctx, 13,  (void*)hk_Draw,                         (void**)&o_Draw);
        PatchVtable(ctx, 14,  (void*)hk_Map,                          (void**)&o_Map);
        PatchVtable(ctx, 17,  (void*)hk_IASetInputLayout,             (void**)&o_IASetInputLayout);
        PatchVtable(ctx, 20,  (void*)hk_DrawIndexedInstanced,         (void**)&o_DrawIndexedInstanced);
        PatchVtable(ctx, 21,  (void*)hk_DrawInstanced,                (void**)&o_DrawInstanced);
        PatchVtable(ctx, 24,  (void*)hk_IASetPrimitiveTopology,       (void**)&o_IASetPrimitiveTopology);
        PatchVtable(ctx, 29,  (void*)hk_GetData,                      (void**)&o_GetData);
        PatchVtable(ctx, 33,  (void*)hk_OMSetRT,                      (void**)&o_OMSetRT);
        PatchVtable(ctx, 34,  (void*)hk_OMSetRTUAV,                   (void**)&o_OMSetRTUAV);
        PatchVtable(ctx, 35,  (void*)hk_OMSetBlendState,              (void**)&o_OMSetBlendState);
        PatchVtable(ctx, 36,  (void*)hk_OMSetDepthStencilState,       (void**)&o_OMSetDepthStencilState);
        PatchVtable(ctx, 39,  (void*)hk_DrawIndexedInstancedIndirect, (void**)&o_DrawIndexedInstancedIndirect);
        PatchVtable(ctx, 40,  (void*)hk_DrawInstancedIndirect,        (void**)&o_DrawInstancedIndirect);
        PatchVtable(ctx, 41,  (void*)hk_Dispatch,                     (void**)&o_Dispatch);
        PatchVtable(ctx, 42,  (void*)hk_DispatchIndirect,             (void**)&o_DispatchIndirect);
        PatchVtable(ctx, 43,  (void*)hk_RSSetState,                   (void**)&o_RSSetState);
        PatchVtable(ctx, 44,  (void*)hk_RSSetVP,                      (void**)&o_RSSetVP);
        PatchVtable(ctx, 45,  (void*)hk_RSSetScissorRects,            (void**)&o_RSSetScissorRects);
        PatchVtable(ctx, 46,  (void*)hk_CopySubres,                   (void**)&o_CopySubres);
        PatchVtable(ctx, 47,  (void*)hk_CopyRes,                      (void**)&o_CopyRes);
        PatchVtable(ctx, 48,  (void*)hk_UpdateSubres,                 (void**)&o_UpdateSubres);
        PatchVtable(ctx, 50,  (void*)hk_ClearRTV,                     (void**)&o_ClearRTV);
        PatchVtable(ctx, 51,  (void*)hk_ClearUAVUint,                 (void**)&o_ClearUAVUint);
        PatchVtable(ctx, 52,  (void*)hk_ClearUAVFloat,                (void**)&o_ClearUAVFloat);
        PatchVtable(ctx, 53,  (void*)hk_ClearDSV,                     (void**)&o_ClearDSV);
        PatchVtable(ctx, 58,  (void*)hk_ExecuteCommandList,           (void**)&o_ExecuteCommandList);
        PatchVtable(ctx, 67,  (void*)hk_CSSetSRV,                     (void**)&o_CSSetSRV);
        PatchVtable(ctx, 68,  (void*)hk_CSSetUAV,                     (void**)&o_CSSetUAV);
        PatchVtable(ctx, 69,  (void*)hk_CSSetShader,                  (void**)&o_CSSetShader);
        PatchVtable(ctx, 110, (void*)hk_ClearState,                   (void**)&o_ClearState);
        PatchVtable(ctx, 111, (void*)hk_Flush,                        (void**)&o_Flush);
        Logf("[HOOK] Immediate ID3D11DeviceContext hooked (%p)\n", (void*)ctx);
    }
}

// ============================================================================
// Exported D3D11 Entrypoints
// ============================================================================
static void EnsureRealD3D11() {
    if (!g_realD3D11) {
        LoadIniConfig();
        g_realD3D11 = LoadLibraryA("C:\\windows\\system32\\d3d11.dll");
        Logf("[INIT] FFXVDeckOpt v6 loaded real DXVK d3d11.dll -> %p\n", (void*)g_realD3D11);
    }
}

extern "C" HRESULT WINAPI D3D11CreateDevice(
    IDXGIAdapter* a, D3D_DRIVER_TYPE dt, HMODULE sw, UINT fl,
    const D3D_FEATURE_LEVEL* fls, UINT nfl, UINT sdk,
    ID3D11Device** ppD, D3D_FEATURE_LEVEL* pFL, ID3D11DeviceContext** ppC)
{
    EnsureRealD3D11();
    auto fn = (PFN_D3D11_CREATE_DEVICE)GetProcAddress(g_realD3D11, "D3D11CreateDevice");
    HRESULT hr = fn(a, dt, sw, fl, fls, nfl, sdk, ppD, pFL, ppC);
    if (SUCCEEDED(hr)) {
        ID3D11Device* dev = ppD ? *ppD : nullptr;
        ID3D11DeviceContext* ctx = ppC ? *ppC : nullptr;
        if (dev && !ctx) {
            dev->GetImmediateContext(&ctx);
            if (ctx) { HookDeviceAndContext(dev, ctx); ctx->Release(); }
        } else {
            HookDeviceAndContext(dev, ctx);
        }
    }
    return hr;
}

extern "C" HRESULT WINAPI D3D11CreateDeviceAndSwapChain(
    IDXGIAdapter* a, D3D_DRIVER_TYPE dt, HMODULE sw, UINT fl,
    const D3D_FEATURE_LEVEL* fls, UINT nfl, UINT sdk,
    const DXGI_SWAP_CHAIN_DESC* scd, IDXGISwapChain** ppSC,
    ID3D11Device** ppD, D3D_FEATURE_LEVEL* pFL, ID3D11DeviceContext** ppC)
{
    EnsureRealD3D11();
    auto fn = (PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN)GetProcAddress(g_realD3D11, "D3D11CreateDeviceAndSwapChain");
    HRESULT hr = fn(a, dt, sw, fl, fls, nfl, sdk, scd, ppSC, ppD, pFL, ppC);
    if (SUCCEEDED(hr)) {
        HookDeviceAndContext(ppD ? *ppD : nullptr, ppC ? *ppC : nullptr);
        if (ppSC && *ppSC) HookSwapChain(*ppSC);
    }
    return hr;
}

extern "C" HRESULT WINAPI D3D11CoreCreateDevice(
    IDXGIFactory* fac, IDXGIAdapter* a, UINT fl,
    const D3D_FEATURE_LEVEL* fls, UINT nfl, ID3D11Device** ppD)
{
    EnsureRealD3D11();
    typedef HRESULT (WINAPI *PFN_Core)(IDXGIFactory*, IDXGIAdapter*, UINT, const D3D_FEATURE_LEVEL*, UINT, ID3D11Device**);
    auto fn = (PFN_Core)GetProcAddress(g_realD3D11, "D3D11CoreCreateDevice");
    HRESULT hr = fn(fac, a, fl, fls, nfl, ppD);
    if (SUCCEEDED(hr) && ppD && *ppD) {
        ID3D11DeviceContext* ctx = nullptr;
        (*ppD)->GetImmediateContext(&ctx);
        HookDeviceAndContext(*ppD, ctx);
        if (ctx) ctx->Release();
    }
    return hr;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinst);
    }
    return TRUE;
}
