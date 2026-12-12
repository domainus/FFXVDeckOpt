# FFXVDeckOpt v6 · native 1280×720 High

**Start with the character uniforms, ocean foam and the two probe dispatches. Keep the cloud tile schedule intact.** I found no evidence for 2–4 ms of additional clean savings. At 21.8 ms, 60 Hz still needs 5.13 ms. The 8.3 ms CPU/GPU gap is the headroom before the CPU becomes limiting, assuming stable CPU work. Keep v5 SSR stride, TAA cross, state filtering and the chosen PCF setting constant during comparisons.

## Ranked experiments

The ms column gives **conditional screening estimates**, with the corresponding fraction of the supplied pass time. These are hypotheses for an A/B test when the gate is common. No Deck speedup is established. Any candidate can regress. With no matching uniforms or coherent regions, expect zero benefit or a loss. Do not sum overlapping alternatives.

| Priority | Hash and local builder mode | Plausible ms/f if the indicated work is common | Check first |
|---|---|---|---|
| 1 | a6d7, 0f77, cb97 M1 → M2 | 0.10–0.19 at 16–30% of 0.643 | Blood and dirt off across most shaded pixels. M2 also skips inactive stone and sweat independently. |
| 2 | 9a9a M1 | 0.10–0.17 at 6–10% of 1.676 | Several foam powers exactly zero. Up to 18 of 19 foam reads go away. |
| 3 | ae4a M1 | 0.08–0.15 at 11–20% of 0.754 | Many candidates rejected vertically across neighboring lanes. Same length and temp declaration as stock. |
| 4 | 9a9a M3 or M2 | 0.07–0.15 at 4–9% of 1.676 | M3 needs coherent full SSR coverage at full strength. M2 needs all probe enable fields zero. |
| 5 | bffa M1 | 0.04–0.15 at 15–25% of 0.28–0.60 | Empty groups of four ray steps. More promising on expensive cloud frames. |
| 6 | 9a9a + f42b M4 | 0.05–0.12 at 2–5% of 2.326 | Distant ocean dominates. Test each separately. Explicit gradients can cost more nearby. |
| Special case | f42b M5 | 0.16–0.29 at 25–45% of 0.65 **only if already lightweight** | Inspect b1 byte 268. Expect zero opportunity when false. Never force this flag. |
| Quality experiment only | 9a9a + d92a M6 | 0.05–0.12 combined | Simplifies filtered fog. Check thin shafts, silhouettes and motion. Leave off by default. |

The ranges are work-fraction scenarios, not a performance model. For scale, the character M1 gate covers 90 of about 305 instructions and four of 14–15 samples. At half draw coverage even a proportional 30% reduction gives only 0.096 ms before overhead. The proposed 0.35 ms would require 54% of the trio. The cleanest way to triage is to capture the uniform values once per draw, then time only applicable variants.

**Verification.** I walked SHEX instruction lengths and checked the original full-file FNV-1a identifiers against the 22 named dumps including the sky consumer. I compiled the C++ below with MinGW, checked rebuilt checksums, disassembled and created the shaders in an isolated GE-Proton10-34 prefix with DXVK 2.7.1-509-g1676dcaf on an RTX 5080. All 23 patched combinations succeeded, including both PCF settings and three cloud step presets. Only ae4a received an output comparison. No game launch, Deck timing, RDNA2 ISA/register measurement, or in-game image comparison was performed. The other variants still need output checks. Finite game inputs are assumed. Branches, refactoring and derivatives can change native code even with the same DXBC temp count.

## Ocean

D offsets are decimal, zero-based SHEX payload DWORDs, version at D0 and length at D1. Ranges exclude the upper bound. Trace IDs refer to the v2 capture, not file line numbers. Counts are static stock instructions before v5 PCF. They include untaken paths and one copy of each loop body. They are not per-block GPU times.

| 9a9a D range | Instructions | Work and resource evidence |
|---|---:|---|
| 304–515 | 24 | View vector, exposure t30, t22 depth and shoreline fade |
| 515–904 | 44 | Flowing material foam, t17 ×2 and mask t16 ×2, albedo and opacity |
| 904–1206 | 35 | Projected distance field t26, t28 ×2, mask t18 |
| 1206–1420 | 24 | Vertex v1.w breaker foam, t28 ×2 and t18 |
| 1420–1724 | 35 | Distance-faded white foam, t28 ×2, t27, t18, D1706 adds the preceding breaker term |
| 1724–1965 | 27 | Ripple foam t29, t19 ×2 and t18, final saturation |
| 1965–2090 | 15 | Foam-dependent color, reflectance, roughness and distance fade |
| 2090–2446 / 2446–2795 | 42 / 39 | Two animated wave pairs, each t24 ×2 and t25 ×2. D2723 scales the first pair. D2731 scales the second. |
| 2795–2932 / 2932–3363 | 16 / 48 | t23 ripple and wave mixing, seven t31 sky SH loads and diffuse lighting |
| 3363–3730 / 3730–4144 | 42 / 48 | Original and refracted t20 color, t22 depth test, finite-value handling, underwater tint, ramp t21 and opacity |
| 4144–4339 | 25 | t7 packed G-buffer normal, oct decode, view dot and reflection direction |
| 4339–5030 / 5030–5387 | 91 / 40 | Directional shadow projection and t14 ×4 PCF, t13/t12 procedural cloud shadow |
| 5387–5679 / 5679–5768 | 37 / 12 | Sun microfacet specular, roughness, visibility and Fresnel terms, water cube mask t8, 32-pixel lighting grid and depth slice |
| 5768–7150 / 7150–8414 | 176 / 170 | Shadowed points t34–37, t32, then spots t38–40, t33. Each has t11 ×4 PCF, spots can sample t15. |
| 8414–8940 / 8940–9601 | 72 / 93 | Unshadowed points t41–43 and spots t44–46, optional t15 profile |
| 9601–9733 / 9733–10614 | 16 / 120 | BRDF LUT t6, SSR t10, three probe volume weights and normalization |
| 10614–11483 / 11483–11566 | 109 / 10 | t31 SH coefficients, three gated parallax-corrected cube/mask pairs t1/t0, residual sky t9 |
| 11566–11743 | 22 | SSR blend, Fresnel, direct lighting and premultiplied opacity |
| 11743–12389 / 12389–13104 | 79 / 88 | Distance-gated Rayleigh and Mie t5/t4 ×2 each, then enabled volume t3 ×4, transmittance t2 and height fog |
| 13104–13156 | 7 | o0 color and o1 motion data |

No separate planar reflection texture is identifiable. The four local lists already exit when start ≥ end at D5839/7221/8457/8983. The high 16 bits are the start and the low 16 bits the end. Daylight alone cannot justify removing those loops. The probe fetches already check positive weights at D10657/10939/11211. M2 skips the earlier weight calculation when all three flags are zero. M3 uses the actual background coefficient `1 - (1 - t10.a) * cb4[0].x`. An alpha of one means full background at strength one. Both bypasses preserve t31 loads D10614–10647 because D13070 uses r5.xyz again for fog.

**M1** tests b5 bytes 324, 400, 592, 448 and 496 respectively. The first gate retains r10.xy flow at D613–632 and restores r4.xzw from r5.xyz. The next three preserve accumulation order. The last keeps the t29 read even with ripple foam disabled because D3995 uses it for water color. No per-pixel condition surrounds an implicit sample.

**M4** tests the original saturated first weight, mathematically `saturate(2*(0.5-0.01*d))` with `d=-v5.z*cb5[18].y` or `-v3.z*cb1[18].y`. It goes to zero near 50 scaled units. The second wave remains. D2528/2555/2582/2594 and f42b D952/964/991/1003 become explicit-gradient reads using the original UV expressions before divergent flow. Check mip selection on the surviving path. M5 retains f42b D99–758, including t5, t6 ×2 and t4 ×5. Its r1.xyz is still consumed at D2050 even in LightweightMode. M5 bypasses wave/ripple work and retains the view fade for r0.w.

**Trace caveat.** Events 441 and 468 each show two f42b draws. Event 467 copies scene color, then 469–471 are 70e2, 1b60, 9a9a. The trace shows two draws at 471. f42b writes o1–o3 only. The tracer logs RTV0, DSV and viewport, coalesces adjacent draws and omits PS SRVs, MRT1+, blend masks, stencil state and draw arguments. It cannot establish duplicate work. Capture those states and split 441 vs 468 timestamps first. If an invocation only needs depth/stencil and all PS color writes are disabled, test a null PS with the same draw and unchanged depth/stencil state. Preserve coverage and confirm no alpha-to-coverage, UAV or query side effects. Do not remove either draw group on this evidence.

## Character G-buffer

Trace 352/354/356/357 has 1 cb97, 3 of 0f77 and 2 a6d7. All three use b1 byte 172 DirtAmount_B, 204/208/212 BloodAmount_R/G/B, 216 SweatAmount and 52 Stone_Power. All sample these layers unconditionally after discard. The only late if tree selects the occlusion vertex channel. The shaders also perform dithered fade, tangent-space normals, tile-dependent mask channel selection, UV flips, magic damage, MRS, oct packing and velocity. a6d7 adds an opacity mask. There is no independent wetness texture in these three listings.

| Hash | Blood/dirt block | Later roughness reads | Stone normal / sweat / stone color blocks |
|---|---|---|---|
| a6d7 | [1132,1890) | [2229,2263) | [663,727) / [1890,1937) / [1973,1993) |
| 0f77 | [1074,1832) | [2171,2205) | [597,661) / [1832,1879) / [1915,1935) |
| cb97 | [1096,1854) | [2191,2225) | [601,683) / [1854,1901) / [1937,1957) |

M1 branches on the bitwise OR of the four blood/dirt amounts, so negative zero takes the stock path. The skipped path retains base RGB and initializes the live roughness inputs, including each mask. M2 adds independent uniform tests for sweat and stone. cb97 requires clearing the stone mask and r2.zw. The t5–7 array weights depend on sampled mask channels, b1[17].y and b1[18].x. A zero MagicDamageAmount alone does not force both weights to zero. Keep this layer. Compare all five MRTs under clean, damaged, wet, stone and fading states.

## Deferred lighting

All five trace groups bind DSV 45fe0af0 and RTV0 45fe19f0. Clear 184 does not include its depth value. No dump contains a sky discard or a forced early-depth declaration here. A bound DSV does not prove stencil rejection or sky coverage. Capture DepthEnable, DepthFunc, stencil masks/functions/reference, viewport, MRT masks and PSInvocations. Compare a sky-only region with and without geometry in a diagnostic capture. No deferred replacement has a guaranteed RDNA2 win.

| Event / PS | What runs | Existing rejection and decision |
|---|---|---|
| 413 / 4dd2 | Diffuse SH probe lighting, t7 packed weights, t9–15 seven Texture2DArray reads per probe | D617/1782/2828 test decoded index <255 before the nested blocks. D3907/3914 gates residual ambient SH. A null probe set still needs ambient and alpha. |
| 415 / e05d | Directional light, b0 lightColor/lightDir, one t5 shadow lookup, plus a second radius-limited term | D1118/1125 guards the latter. No zero-shadow exit. D1809/1823 split outputs, so a blanket early return on shadow loses contributions. |
| 423 / 53c5 | Clustered points | t7 range D218, D269 exits empty list, D330 shape hit, D363–382 skips material reads on miss. Second loop D1640. |
| 426 / 0e8a | Clustered spots with t9 light profiles | D225 range, D284 exits, D356/392 shape and cone, D435–454 miss path. Second loop D1789. |
| 439 / 9d47 | Specular IBL and SSR, t10 weights, t11/12 cube pairs, t7 sky | D630/1099/1456 index <255 checks already skip absent probes. D1904 and D1947 blend SSR. Moving SSR forward requires avoiding r2 clobber and may increase live registers. |

Probe tests use high-byte indices, not explicit nonzero low-byte weights. ae4a invalidates tiny second and third weights at D1770–1804. A valid index can still have a quantized zero weight. Skipping a whole nested subtree on a single zero also requires proving all later terms vanish. Repeated oct decoding spans separate draws. Sharing it would require another stored representation or a larger renderer change.

## Temporal safety and remaining passes

**ae4a.** Trace 380→381→383 and 380→386→388 create different probe grids (0df23a00 and 0df23220). Both passes read depth 45fe0af0 and material 45fe0eb0. Each binds one UAV, respectively 9b3456d0 and 9b346990, format 12 R16G16B16A16_UINT. Neither receives a recorded clear. The 160×90 groups of 8×8 cover 1280×720, and every in-bounds path writes D1879, including empty tiles (four 0xff00 words). A single frame cannot establish cross-frame persistence. The shader reconstructs position from current depth and inverse VP, uses the material alpha test at D218 and selects a 64×64 screen tile. Reuse or raw checkerboarding would leave stale indices. The two deferred consumer bindings are plausible from reflection. The trace lacks PS SRV addresses to assign them definitively.

D89–98 rejects an empty tile before depth. There is no proof that depth 1 is unused. M1 keeps the existing cache and overflow loops and wraps their volume tests in `fy > 0` at D421 and D1137 using r7.w and r8.z. With finite inputs, a nonpositive vertical factor makes the circular minimum or box complement zero. It cannot exceed D622/D1338's threshold. The first loop merges the duplicate commits before the count==3 break. The overflow loop commits only after the original threshold check. Both spans are padded back to their original sizes. The synthetic GPU test used 32 × 320×192 pixels, 0–14 entries per tile, mixed priorities and material flags, boxes and cylinders, random depth including 1. **0 of 1,966,080 packed 64-bit results differed** with 379,882 distinct stock results. This tests arithmetic and control flow on the host, not Deck timing.

**bffa.** Events 1–2 write 0df28540, a 1536² RGBA8 dome. With 8×8 groups, 76×4 and 44×4 groups cover at most 30,720 texels, just 1.30% of the dome. D44 adds cb0[45].xy to the write coordinates. D3581 stores without reading old pixels. No clear of this dome appears. Event 3 (546e) instead samples **0df27dc0 and 0df28cc0**, two different domes. D965/978 fetch them, D991–1026 linearizes RGB, and D1031/1039 blends with cb0[1].w. This supports a rotating partial update design. It does not prove when 0df28540 becomes visible. Skipping every other frame can permanently miss alternating regions if the engine advances its offsets.

The observed chain is 3 (546e → 512²×6 sky) → 4 (4991 → two 256²×6 arrays) → 5 (9000 → 4²) → 6 (copy to subresource 46 of the first array) → 7 (ef93 → SH buffer) → 8 (01cd → b0893320) → 9 (copy) and 10–14 (buffer consumers). Existing `IsSkyCubeCS` covers the five compute hashes and excludes bffa. The trace is logged before cadence rejection in hk_Dispatch. Do not count existing sky savings again. For a cadence experiment first log frame, destination, tile origin, extent, two consumer IDs and blend weight through a complete rotation.

**bffa M1** retains the v5 step preset, the 28 Worley reads per four-step iteration and all four transmittance multiplies. If r13.xyzw is all positive zero at D1965, D3414/3449/3474/3504 multiply each lighting contribution by zero. Skip 178 instructions including eight ET/range reads, leaving r7.xyz unchanged and keeping D3529 and D3538. This assumes finite lighting. No approximate opacity cutoff is used. Measure how often a whole wave takes this bypass.

| Event | Pass | Decision |
|---|---|---|
| Absent | 1adb | FX_Polar_Material, procedural angular math, exposure, optional t0 FogA at D799. Its 0.256 ms comes from another profile. No cadence evidence here. |
| 445 | 1cd5 | Depth, Rayleigh ×2, Mie ×2, exposure and transmittance alpha. Keep full rate. |
| 446 | d92a | Depth and noise plus four filtered volume taps. M6 keeps noise and alpha, substitutes one center sample and removes the 1/16 normalization. Same idea for ocean t3. Verify linear sampler and compare light shafts at 160×90×128 volume boundaries. |
| 429 → 434/435 | 08ae | Reprojects previous color with velocity and current/previous depth into 1134e5790 consumed by both indirect passes. 16×16 groups advance by 14 with border rejection at D159. Keep full rate. |
| 437 | d120 | Half-resolution reflection filter. Already returns center if normal.w ≥ 0.25 or mip-1 depth > 0.99, then up to 19 rotated depth-gated taps. Reducing the count risks speckle. |
| 506 | a28a | Three Gaussian reads and a source read, nonlinear sharpen and ±10% clamp. No known zero coefficient. |
| 548 | 9667 | 17 instructions, one glare sample, radial correction and two outputs. No large block to remove. |
| 188–289 / 236 | ce36 / a852 | This capture totals 211 and 123 draws, different from the supplied 712 and 247. Three vs seven texture samples, 62 vs 65 instructions, o1–o3, no discard. a852 blends two layers. An endpoint branch depends on mask distribution and derivatives. Measure PSInvocations, IAPrimitives, overdraw and actual MRT masks before attributing cost to bandwidth or small triangles. |

## Patch appendix

`BuildV6` takes an original dump and one experiment number. These are **local test IDs**, not existing INI values or array indices. Do not index the proxy's variant arrays with these numbers. Use one free slot per A/B pair. Example call for forward foam with v5 PCF retained is `BuildV6(origBc,origLen,1,bc,true)`. For cloud M1 at the existing 20–52 preset use `BuildV6(origBc,origLen,1,bc,true,2)`. The cloud preset defaults to stock. Compare each variant against the same preset. Start each build from stock. Use the original shader on failure.

The hash checks cover every original byte. The explicit DWORD guards check splice boundaries. `copy(a,b)` always reads original offsets, including after earlier insertions. The existing PCF helper pads in place. RebuildShex updates D1, chunk sizes, later offsets and the checksum. STAT and reflection metadata remain original. Compare disassembly for instruction counts.

```cpp
// Place after HashFNV1a and #include "dxbc_utils.h". Each call takes stock bytes.
static bool BuildV6(const void* bc, size_t len, unsigned mode, std::vector<uint8_t>& out,
                    bool v5PCF=true, unsigned cloudPreset=0) {
    using U = uint32_t;
    using V = std::vector<U>;
    U off, bytes, count;
    V offsets, d, w;
    if (!dxbc_utils::ExtractShex(bc,len,off,bytes,count,offsets,d) ||
        d.size()<2 || d[1]!=d.size()) return false;
    const auto h = HashFNV1a(bc,len);
    auto copy = [&](U a, U b){ w.insert(w.end(),d.begin()+a,d.begin()+b); };
    auto put = [&](std::initializer_list<U> x){ w.insert(w.end(),x); };
    auto zero = [&](U r,U mask){ put({0x05000036,0x00100002|(mask<<4),r,0x4001,0}); };
    auto nz = [&](U r,U c){ put({0x0304001f,0x0010000a|(c<<4),r}); };
    auto mat = [&](U i,U c){ put({0x0404001f,0x0020800a|(c<<4),5,i}); };
    constexpr U E=0x01000012, F=0x01000015;
    constexpr auto ocean=0x9a9ac3e109d5fc3dULL, normal=0xf42b54c35ba5fd5eULL;
    if (h==ocean && d.size()!=13156) return false;
    if (h==normal && d.size()!=2312) return false;
    if (h==ocean && v5PCF) {
        std::vector<uint8_t> tmp;
        if (!dxbc_utils::PatchWaterShadowPcfDXBC(bc,len,tmp) || tmp.size()!=len ||
            !dxbc_utils::ExtractShex(tmp.data(),tmp.size(),off,bytes,count,offsets,d) ||
            d.size()!=13156) return false;
    }
    if (h==0xa6d73581576e1034ULL || h==0x0f778138d2cdb427ULL || h==0xcb97acfa8e7133e0ULL) {
        bool a=h==0xa6d73581576e1034ULL, c=h==0xcb97acfa8e7133e0ULL;
        U p=a?1132:c?1096:1074, q=p+758;
        if ((mode!=1 && mode!=2) || d.size()!=(a?2679:c?2642:2621) ||
            d[p]!=0x06000036 || d[q]!=0x08000038 || d[q-9]!=0x09000032) return false;
        // Mode 2 also tests independent Stone_Power and SweatAmount.
        auto stone = [&](){ put({0x0404001f,0x0020801a,1,3}); };
        if (mode==2) {
            U s=a?663:c?601:597, t=a?727:c?683:661;
            if (d[s]!=0x08000038 || d[t]!=0x0a000032) return false;
            copy(0,s); stone(); copy(s,t); put({E});
            if (a) put({0x05000036,0x00100042,1,0x0010001a,1});
            else put({0x05000036,0x00100032,2,0x00100ae6,1});
            if (c) { zero(3,7); zero(2,12); }
            put({F}); copy(t,p);
        } else copy(0,p);
        // r9.x = asuint(dirt) | asuint(blood.r) | asuint(blood.g) | asuint(blood.b)
        put({0x0900003c,0x00100012,9,0x0020803a,1,10,0x0020803a,1,12,
             0x0800003c,0x00100012,9,0x0010000a,9,0x0020800a,1,13,
             0x0800003c,0x00100012,9,0x0010000a,9,0x0020801a,1,13});
        nz(9,0); copy(p,q); put({E});
        zero(0,8);
        if (c) { zero(7,1); zero(5,8); zero(4,8); }
        else { zero(4,8); zero(3,8); zero(a?2:3,a?8:4); }
        put({F});
        if (mode==2) {
            U s=a?1973:c?1937:1915;
            if (d[q+47]!=0x09000034 || d[s]!=0x08000038 || d[s+20]!=0x09000000) return false;
            put({0x0404001f,0x0020802a,1,13});
            copy(q,q+47); put({F}); copy(q+47,s);
            stone(); copy(s,s+20); put({E}); zero(c?6:5,14); put({F});
            copy(s+20,d.size());
        } else copy(q,d.size());
    } else if (h==0xbffa24871e119bd0ULL && mode==1) {
        if (d.size()!=3589 || d[1965]!=0x05000036 || d[3529]!=0x09000032) return false;
        if (cloudPreset>2 || d[461]!=0xc2700000 || d[463]!=0x42b80000) return false;
        if (cloudPreset) {
            d[461]=dxbc_utils::FloatToU32(cloudPreset==1?-45.f:-32.f);
            d[463]=dxbc_utils::FloatToU32(cloudPreset==1?69.f:52.f);
        }
        copy(0,1965);
        // OR all bits of r13.xyzw. Negative zero conservatively takes the slow path.
        put({0x0700003c,0x00100032,14,0x00100046,13,0x00100ae6,13,
             0x0700003c,0x00100012,14,0x0010000a,14,0x0010001a,14});
        nz(14,0); copy(1965,3529); put({F}); copy(3529,d.size());
    } else if (h==0xae4a5d38d88e3370ULL && mode==1) {
        if (d.size()!=1887 || d[421]!=0x0a000031 || d[1137]!=0x0a000031 ||
            d[861]!=0x07000020 || d[903]!=0x05000036 || d[933]!=F ||
            d[1513]!=0x09000037 || d[1545]!=0x09000037 || d[1554]!=F) return false;
        copy(0,421);
        put({0x07000031,0x00100012,8,0x4001,0,0x0010003a,7});
        nz(8,0); copy(421,861); copy(903,933); copy(861,868);
        put({0x03040003,0x0010000a,5,F}); // breakc_nz r5.x, endif
        if (w.size()>933) return false;
        w.resize(933,0x0100003a); copy(933,1137);
        put({0x07000031,0x00100082,8,0x4001,0,0x0010002a,8});
        nz(8,3); copy(1137,1345);
        nz(8,1); copy(1345,1513); // original acceptance predicate
        for (U k : {1513,1522,1531,1545}) {
            put({0x05000036}); copy(k+1,k+3); copy(k+5,k+7);
        }
        put({F,F});
        if (w.size()>1554) return false;
        w.resize(1554,0x0100003a); copy(1554,d.size());
    } else if (h==ocean && mode==1) {
        if (d[557]!=0x08000038 || d[960]!=0x0900000e || d[1206]!=0x0900000e ||
            d[1420]!=0x0a000000 || d[1724]!=0x0900000e || d[1796]!=0x8c000045 ||
            d[1956]!=0x09002032 || d[1965]!=0x07000000) return false;
        copy(0,557); mat(20,1); copy(557,904); put({E});
        copy(613,632); put({0x05000036,0x001000d2,4,0x00100906,5}); zero(1,14); put({0x05000036,0x00100012,1,0x4001,0x3f800000,F});
        copy(904,960); mat(25,0); copy(960,1206); put({E}); zero(2,1); put({F});
        mat(37,0); copy(1206,1420); copy(1706,1715); put({F});
        mat(28,0); copy(1420,1706); copy(1715,1724); put({F});
        mat(31,0); copy(1724,1965); put({E}); copy(1796,1808);
        put({0x05002036,0x00100012,2,0x0010000a,2,F});
        copy(1965,d.size());
    } else if (h==ocean && mode==2) {
        if (d[9733]!=0x08000039 || d[10614]!=0x8b0000a7 || d[11483]!=0x08000000) return false;
        copy(0,9733);
        put({0x0900003c,0x00100012,10,0x0020803a,2,23,0x0020803a,2,27,
             0x0800003c,0x00100012,10,0x0010000a,10,0x0020803a,2,31});
        nz(10,0); copy(9733,11483); put({E});
        zero(4,13); copy(10614,10647); copy(10925,10938); put({F}); copy(11483,d.size());
    } else if (h==ocean && mode==3) {
        if (d[9733]!=0x08000039 || d[11566]!=0x08000000 || d[11574]!=0x0b000032 ||
            d[11585]!=0x08000038 || d[10614]!=0x8b0000a7) return false;
        copy(0,9733);
        // Evaluate the original residual in r14.x without clobbering reflection direction.
        U i=w.size(); copy(11566,11585); w[i+2]=14; w[i+10]=14; w[i+13]=14;
        nz(14,0); copy(9733,11566); put({E}); copy(10614,10647); zero(2,14);
        put({F,0x05000036,0x00100012,3,0x0010000a,14}); copy(11585,d.size());
    } else if ((h==ocean || h==normal) && mode==4) {
        bool f=h==normal;
        U start=f?952:2513, end=f?1174:2723;
        U x=f?952:2528, y=f?991:2555;
        if (d[x]!=0x8c000045 || d[y]!=0x8c000045 ||
            d[end]!=(f?0x09000038:0x08000038)) return false;
        copy(0,start);
        auto grad = [&](U src,U dst){
            put({0x0500000b,0x00100032,dst,d[src+6],d[src+7],
                 0x0500000c,0x001000c2,dst,
                 f || src==x ? 0x00100406u : 0x00100906u,d[src+7]});
        };
        grad(x,f?5:13); grad(y,f?6:14);
        if (f) { copy(1436,1467); nz(3,0); }
        else {
            U i=w.size(); copy(2739,2770);
            for (U j : {2,11,13,26,28,30}) w[i+j]=15;
            nz(15,0);
        }
        for (U k=start;k<end;) {
            U n=(d[k]>>24)&127;
            if (!n || k+n>end) return false;
            if (d[k]==0x8c000045) {
                U g=f?(k<991?5:6):(k==2528 || k==2594?13:14);
                put({0x90000049}); copy(k+1,k+n);
                put({0x00100046,g,0x00100ae6,g});
            } else copy(k,k+n);
            k+=n;
        }
        put({E});
        if (f) { copy(1047,1066); zero(2,3); } else zero(6,6);
        put({F}); copy(end,d.size());
    } else if (h==normal && mode==5) {
        if (d[758]!=0x09000000 || d[1884]!=0x0d000037 || d[1897]!=0x07000038) return false;
        copy(0,758); put({0x0404001f,0x0020803a,1,16});
        copy(1701,1754); copy(1830,1838);
        put({0x08000036,0x00100072,0,0x4002,0,0,0x3f800000,0,E});
        copy(758,1884); put({F}); copy(1897,d.size());
    } else if (h==ocean && mode==6) { // approximate single fog sample
        if (d[12465]!=0x09000000 || d[12647]!=0x8d000048 ||
            d[12762]!=0x08000031 || d[12803]!=0x3d800000) return false;
        copy(0,12465); copy(12647,12650);
        put({0x001000b2,2,0x00100246,2,0x00107846,3});
        copy(12656,12660); copy(12762,12797); copy(12804,d.size());
    } else if (h==0xd92abbacc48d054bULL && mode==6) { // approximate single fog sample
        if (d.size()!=806 || d[129]!=0x05000036 || d[149]!=0x8d000048 ||
            d[305]!=0x8d000048 || d[441]!=0x0f000032 || d[795]!=0x3d800000) return false;
        copy(0,129); copy(149,162); copy(305,318); copy(441,789); copy(796,d.size());
    } else return false;
    dxbc_utils::RebuildShex(bc,len,off,bytes,count,offsets,w,out);
    return true;
}
```

For promotion, warm the pipeline cache, alternate baseline and candidate in the same view, and report paired GPU-frame and pass medians over repeat runs. Check an untimestamped frame benchmark too. Capture clean/dirty characters, near and distant breakers, bright SSR hits, cloudy horizon, moving camera, night lights and fog. Reject visual changes and gains within run-to-run noise. No scaling, reconstruction or generated frames are required.

