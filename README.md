# FFXVDeckOpt

Low-level D3D11 proxy, shader bytecode optimizer, and GPU/CPU frame profiler for **Final Fantasy XV Windows Edition** (`ffxv_s.exe`, Steam AppID `637650`), engineered specifically for **Steam Deck OLED** (Proton + DXVK / RADV).

- **Pure-native `1280×720` High quality** — no FSR, no resolution scaling, no frame generation required.
- **Denuvo-safe** — never touches or patches `ffxv_s.exe` on disk or in memory; all optimizations run cleanly in the D3D11 API / DXBC shader layer.
- **In-place COM vtable hooks** — zero COM wrapper indirection, so **Special K (`dinput8.dll`)** and DXVK coexist cleanly without breaking swapchain chains.
- **Live A/B toggler & hardware timestamp profiler** — every individual optimization can be toggled live at runtime via INI or command file.

---

## Verified Steam Deck OLED Benchmarks

Tested on **Steam Deck OLED** (Zen 2 4c/8t, 8-CU RDNA2, SteamOS 3.9.8, Proton Experimental / 11.0, DXVK 2.7.1) at **native `1280×720` (100% scale), High quality, TAA, NVIDIA GameWorks off, uncapped (`MaxFramerate=120`)** in **Galdin Quay** (water + resort + party + reflections — one of the heaviest scenes in FFXV):

| Configuration | Avg FPS | Avg Frame | p50 | p95 | p99 (1% Low) | Gain vs Original Stock |
|---|---:|---:|---:|---:|---:|---|
| **Original Stock** (no SK, no flags, ShadowRes=100) | **38.67** | 25.86 ms | 24.21 ms | 31.71 ms | 36.45 ms (27.4 FPS) | — |
| **Same-Session Stock (`all=0`)** (+ Special K + CLI flags + ShadowRes=75) | **42.76** | 23.39 ms | 22.66 ms | 31.03 ms | 33.88 ms (29.5 FPS) | +4.09 FPS (+10.6%) |
| **FFXVDeckOpt v4.1** (+ Special K + CLI flags + ShadowRes=75) | **49.69** | 20.13 ms | 19.76 ms | 23.27 ms | 25.05 ms (39.9 FPS) | +11.02 FPS (+28.5%) |
| **FFXVDeckOpt v6 Final** (paired ABAB 240-frame avg) | **50.94** | **19.63 ms** | **19.35 ms** | **23.11 ms** | **24.05 ms (41.6 FPS)** | **+12.27 FPS (+31.7%), +51.8% 1% lows** |

- **Paired ABAB repeatability** (`240 frames` alternating in the exact same scene): Stock `42.80 / 42.71 FPS` vs `FFXVDeckOpt v6` `51.04 / 50.84 FPS` (**+8.18 FPS / +19.1%** pure `FFXVDeckOpt` gain on top of Special K + CLI flags).
- **Leide combat scene (`v3` check)**: `46.95 → 51.94 FPS` (`p50: 21.88 → 18.44 ms`, **42.53 dB PSNR**, `MAE = 0.257 / 255`).

---

## Visual Verification (Stock vs `FFXVDeckOpt v6` vs Motion)

| Stock (`1280×720` Native High) | FFXVDeckOpt v6 (`1280×720` Native High) |
|---|---|
| ![Stock Galdin Quay](docs/images/stock_galdin.png) | ![FFXVDeckOpt v6 Galdin Quay](docs/images/v6_galdin.png) |

**Live sprint & camera pan check (zero TAA ghosting, zero shadow swimming):**

![FFXVDeckOpt v6 Motion](docs/images/v6_motion.png)

---

## Optimization Breakdown (`v6` Verified Preset)

Every optimization was A/B timed with hardware `D3D11_QUERY_TIMESTAMP` pass profiling on the Steam Deck OLED and visually checked in both still and motion frames.

### 1. Exact Shader Optimizations (Zero Visual Change)
| Toggle | Target Shader | Pass | Measured GPU Delta | What It Does |
|---|---|---|---:|---|
| `f95f=1` | `CS_f95fcb5f42008421` | Volumetric fog 128-slice raymarch | `0.868 → 0.620 ms` (-28.6%) | Carries `z1 → z0` across loop iterations, eliminating 127/256 `log2/exp2` slice evaluations. |
| `0d7a=1` | `PS_0d7aae2e1e45b3ee` | Screen-space subsurface scattering | `0.513 → 0.220 ms` (-57.1%) | Early-outs non-skin pixels (`spec.y != 0 \|\| spec.z == 0`) before 16 Poisson taps + oct normal decode + HSV math. |
| `2658=1` | `PS_26588c81928310d2` | HeightMap terrain G-buffer | `0.742 → 0.292 ms` (-60.6%) | Exact zero-weight guards: skips baked `t0`/`t1` + `pow(2.4)` on close ground, 3 slope fetches on flat plains, 3 fetches on single-layer patches, and 11 detail fetches on distant hills. |
| `a962=1` | `PS_a9626ae53dc6bb52` | Color grading & transfer | `0.327 → 0.311 ms` (-4.9%) | Uniform `[branch]` guards on cbuffer booleans + HDR sRGB skip. |
| `char=2` | `PS_a6d7`, `PS_0f77`, `PS_cb97` | Character G-buffer trio | `0.541 → 0.369 ms` (-31.8%) | Runtime DXBC uniform branches skipping Blood, Dirt, Stone, and Sweat texture fetches & math when amounts are `0`. |
| `bffa=3` | `CS_bffa24871e119bd0` | Volumetric cloud dome | `0.907 → 0.270 ms` (w/ step cap) | Adds exact zero-density (`r13.xyzw == 0`) branch skipping 178 lighting instructions + 8 lookups on empty 4-step cloud groups. |
| `state=2` | `ID3D11DeviceContext` | Immediate-context API | **~4,771 calls/f skipped** | Filters redundant `PSSetShader`, `VSSetShader`, `CSSetShader`, `IASetInputLayout`, `IASetPrimitiveTopology`, `OMSetBlendState`, `OMSetDepthStencilState`, and `RSSetState` (invalidated cleanly on `ClearState`, `ExecuteCommandList`, and `Present`). |

### 2. High-Fidelity Efficiency Optimizations (Visually Checked)
| Toggle | Target Shader / Chain | Pass | Measured GPU Delta | What It Does |
|---|---|---|---:|---|
| `9a9a=6` | `PS_9a9ac3e109d5fc3d` | Forward Ocean Water | `1.774 → 1.361 ms` (-23.3%) | Composed DXBC splice: exact uniform foam-power skip (up to 18/19 foam reads), exact SSR full-coverage probe/sky bypass, 1-tap centered hardware shadow PCF, distant wave-pair skip, and 1-tap trilinear 3D fog. (Use `9a9a=3` for exact-only foam + SSR bypass.) |
| `3fa4=2` | `PS_3fa45c24ee1171e5` | Temporal Anti-Aliasing | `0.914 → 0.707 ms` (-22.6%) | 5-tap cross color neighborhood preserving full history bitfield, stencil responsiveness, depth dilation, and velocity logic. |
| `70e2=2` | `PS_70e2253a8c6b65e6` | Water SSR Raymarch | `0.601 → 0.385 ms` (-35.9%) | 2.0× coarse raymarch stride keeping initial sample phase and both refinement backsteps intact (`70e2=1` for 1.5×). |
| `a635=1` | `PS_a63544fc32285a78` | Temporal SAO | `0.440 → 0.350 ms` (-20.5%) | DXBC half-sample loop (`iadd +2`) with normalized sample count. |
| `ae71=2` | `PS_ae71bf5825ec397a` | Directional Shadow PCF | `0.283 → 0.251 ms` (-11.3%) | Sky/beyond-fade early-out + 4-tap rotated Poisson PCF. |
| `d92a=1` | `PS_d92abbacc48d054b` | Volumetric Fog Composite | `0.217 → 0.150 ms` (-30.9%) | 1-tap hardware trilinear 3D froxel lookup instead of 4-tap jittered filter. |
| `csm=1` | Shadow Cascades 2 & 3 | Directional CSM | `0.629 → 0.461 ms` (-26.7%) | C0/C1 full rate; far cascade C2 1/2 rate; ultra-far C3 1/4 rate. |
| `vol_rate=4` | `CS_8a4d`/`f1f6`/`f556`/`c873`/`f95f` | Persistent 3D Fog Froxels | `2.30 → ~0.55 ms` | 1/4-rate persistent froxel updates (use `vol_rate=2` for 1/2 rate). |
| `sky_rate=4` | `CS_546e`/`4991`/`9000`/`ef93`/`01cd` | Persistent Sky Cubemap + SH | `0.493 → ~0.12 ms` | 1/4-rate persistent sky dome & SH prefilter chain. |
| `fft_rate=2` | `CS_3029`/`0b48`/`e7f8` + `PS_9a51` | Self-contained Ocean 2D FFT | `~0.65 → ~0.32 ms` | 1/2-rate ocean spectrum & FFT synthesis. |

### 3. Tested & Rejected Experiments (Disabled by Default)
Documented so nobody wastes time re-testing them on RDNA2:
- `CS_e7f85c3a` LDS `[8][9]` transpose (`0.268 → 0.267 ms`, flat; RDNA2 L2 already hides 256×256 transpose).
- `CS_ae4a5d38` light probe weights — both HLSL rewrite (`0.754 → 0.817/0.844 ms`) and in-place DXBC `fy>0` patch (`0.753 → 0.765 ms`) regressed slightly on RDNA2.
- `PS_1b60ae04` temporal SSR alpha-first reorder (`0.471 → 0.495 ms` in water-heavy scenes).
- `PS_f42b54c3` ocean G-buffer distant wave skip (`0.672 → 0.688 ms`, explicit gradients cost more nearby).
- `PS_9fff2cf2` null-PS bind on shadow draws (`0.580 → 0.583 ms`, flat).
- `ui_res=1` downscaling the `1920×1080 R8_UNORM` UI mask RT to `1280×720` cut `PS_e204` (`0.49 → 0.16 ms`), but FFXV's UI engine scales minimap coordinates against the mask RT dimensions, shifting the minimap to 2/3 screen coordinates.

---

## Installation (Steam Deck / Linux Proton)

1. Download `d3d11.dll` and `FFXVDeckOpt.ini` from [Releases](../../releases) (or build from source with `./build.sh`).
2. Copy both files into your FFXV install folder:
   ```
   ~/.local/share/Steam/steamapps/common/FINAL FANTASY XV/
   ```
   *(Optional: choose `presets/FFXVDeckOpt_exact.ini` instead if you want strictly exact-only shader patches.)*
3. *(Recommended)* Install **Special K (`dinput8.dll`)** alongside `FFXVDeckOpt` to eliminate FFXV's `UpdateSubresource` streaming stutters (disable `FileActivity=false` and `EnableETWTracing=false` in `dinput8.ini`).
4. Set **Steam → FINAL FANTASY XV → Properties → Launch Options**:
   ```
   WINEDLLOVERRIDES="d3d11=n,b;dinput8=n,b;Tobii.GameIntegration=d" %command% --numThreads 5 --numAsyncThreads 2 --proceduralSkySpec -1 --particleSpec -1 --noNvidiaAfterMath
   ```
   *(If you are not using Special K, omit `dinput8=n,b;`.)*
5. Recommended `GraphicsConfig.ini` settings for Steam Deck OLED:
   - `DisplayResolutionWH=1280x720`, `RenderingResolutionRatio=100`, `MaxFramerate=120`
   - `Antialias=2` (TAA), `LightingQuality=2` (High), `ModelLODScaling=100`, `ShadowResolution=75` (keeps High shadow cascade branch at 768×768)
   - All NVIDIA GameWorks options (`HairWorks`, `ShadowLibs`, `Turf`, `VXAO`) = `0`.

---

## Building from Source

Requires `x86_64-w64-mingw32-g++` (`mingw-w64`):

```bash
./build.sh
```

Outputs `d3d11.dll` in the repository root.

---

## Live Profiler & Runtime Commands

While FFXV is running on Steam Deck, write commands to `/home/deck/ffxv_opt/cmd.txt` (read and deleted on `Present`):

| Command | Effect |
|---|---|
| `bench 240` | Clean 240-frame CPU/frametime/API benchmark → `ffxv_opt_report.txt` |
| `profile 60` | 60-frame hardware `D3D11_QUERY_TIMESTAMP` GPU pass breakdown → `ffxv_opt_report.txt` |
| `trace` | Captures an ordered 1-frame pass/RT/SRV/UAV trace → `frame_trace.txt` |
| `opt <name> <val>` | Live-toggles any optimization (e.g., `opt 9a9a 6`, `opt all 0`, `opt all 4`) |
| `screenshot <tag>` | Captures backbuffer BMP → `shots/<tag>.bmp` |

---

## Reverse Engineering & Architecture Notes

Detailed static analysis and DXBC bytecode research are included in `docs/research/`:
- [`docs/research/exe_cli_flags.md`](docs/research/exe_cli_flags.md) — Static analysis of `ffxv_s.exe` command-line arguments and threading flags.
- [`docs/research/shader_analysis.md`](docs/research/shader_analysis.md) — Initial GPU hotspot & shader inventory.
- [`docs/research/v5_blueprint.md`](docs/research/v5_blueprint.md) — `v5` HLSL/DXBC analysis (TAA, SSR, water PCF, probes).
- [`docs/research/v6_blueprint.md`](docs/research/v6_blueprint.md) — `v6` DXBC splice analysis (ocean foam/SSR/wave/fog, character G-buffer, clouds, deferred lighting).

---

## License

MIT License — see [LICENSE](LICENSE). Final Fantasy XV is a trademark of Square Enix Co., Ltd.; this repository contains only original C++/HLSL proxy code and research notes, with no game assets or copyrighted shader binaries.
