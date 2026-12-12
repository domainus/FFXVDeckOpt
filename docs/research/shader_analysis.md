# FFXVDeckOpt · Galdin Quay shader review

**Start with the cloud empty-block branch, fog integration and tiled FFT transpose.** The largest draw is forward water. Probe weighting is independent of the FFT. No separable bloom blur or standalone SSR trace appears in this set.

[GPU profile](report_galdin_gpu.txt) measures 28.215 ms GPU over 60 frames, 27.354 ms attributed, 34.40 FPS instrumented. [Clean run](report_galdin_bench.txt) measures 37.69 FPS over 180 frames, 26.531 ms average, 34.242 ms p95. These are separate runs. The 29 available hashes total **15.310 ms/f (54.3% of GPU time)**. Several expensive passes including 70e2, 0d7a and 546e are missing. Draw timings include geometry, depth, bandwidth and query overhead.

## Inventory

Names describe inferred functions from reflection and instructions. Links open the complete assembly including sampler and cbuffer fields. Inputs are consecutive t0 upward, followed by b slots. Output numbers are actual shader registers, independent of the profiler’s first target. CS groups are XYZ. Common suffixes shortened.

|Shader|ms/f / calls/f|Pass|SRVs and constants|Outputs|Control|
|---|---:|---|---|---|---|
|[PS_9a9ac3e109d5fc3d](dumps/PS_9a9ac3e109d5fc3d.asm)|1.899 / 1.0|Forward ocean water, foam, refraction, shadows, IBL, fog + motion|t0–46 detailed below<br>b0 cbPerFrame, b1 cbLightMain, b2 cbIBLSpecularMapData, b3 cbAtmosphericScattering, b4 cbBrdf_PB_Water, b5 Ocean, b6 View, b7 Shadow_Directional1, b8 Shadow_Cloud, b9 cbShadowAtlas, b10 cbOceanParam|o0.xyzw, o1.xyzw|4 clustered light lists|
|[CS_bffa24871e119bd0](dumps/CS_bffa24871e119bd0.asm)|1.044 / 1.6|Procedural cloud dome region, scattering and transmittance|cloud_worleyNoise3D, cloud_et, cloud_etRange<br>b0 $Globals|u0 cloudDome · 8×8×1|32–92 steps in groups of 4|
|[PS_3fa45c24ee1171e5](dumps/PS_3fa45c24ee1171e5.asm)|0.957 / 1.0|Temporal AA resolve and history flags|jitterTex, historyTex, historyBitTex, depthTex, prevDepthTex, stencilTex, velocityTex, prevVelocityTex<br>b0 cbTemporalAA|o0.xyz, o1.x|unrolled 3×3, history branches|
|[CS_f95fcb5f42008421](dumps/CS_f95fcb5f42008421.asm)|0.848 / 1.0|Fog front-to-back column integration|volumetricLightTexIn, noiseIn<br>b1 cbVolLightCommon|u0 volumetricLightTex, u1 noiseTarget · 8×8×1|128 slices|
|[PS_26588c81928310d2](dumps/PS_26588c81928310d2.asm)|0.831 / 1.0|Height-map terrain G-buffer, palette and baked distance blend|BakedBaseTexture, BakedNormalTexture, HROTextures, baseColorTextures, normalTextures, slopeTexture, terrainMask00, terrainNormalMap<br>b0 ENV_HeightMap_world, b1 _param_ENV_HeightMap_world, b2 cbMeshFlags, b3 terrainPalettes_cb|o1.xyzw, o2.xyzw, o3.xyzw|3 detail layers, straight line|
|[PS_ce36d1e98e0ae3eb](dumps/PS_ce36d1e98e0ae3eb.asm)|0.806 / 712.0|ENV_BMNRO opaque G-buffer, oct normal and material flags|BaseColor0Texture, MRO_Mix0Texture, Normal0Texture<br>b0 ENV_BMNRO, b1 cbMeshFlags, b2 View|o1.xyzw, o2.xyzw, o3.xyzw|straight line|
|[CS_f1f6d013c27462f8](dumps/CS_f1f6d013c27462f8.asm)|0.797 / 1.0|Fog density, sky/probe injection and visibility mask|ExposureBuffer, volumetricLightFogMaskIn, lightProbe0, lightProbe1, depthTexture_mip5, noiseTexture<br>b0 inSkySHCB, b1 cbVolLightCommon|u0 volumetricLightTex, u1 noiseTarget, u2 volumetricLightBehind · 4×4×4|conditional 4 noise taps|
|[CS_ae4a5d38d88e3370](dumps/CS_ae4a5d38d88e3370.asm)|0.731 / 2.0|Per-pixel packed light-probe indices and weights|depthTexture, materialTexture, lightProbeGridDatas<br>b0 cb0, b1 cb1, b2 cb2, b3 cb3|u0 lightProbeWeightData · 8×8×1|4 inline then overflow, stop at 3 accepted|
|[PS_f42b54c35ba5fd5e](dumps/PS_f42b54c35ba5fd5e.asm)|0.701 / 2.0|Ocean G-buffer, flow and ripple normals, zero target 2|_SystemLinearDepthTexture, _SystemWaterRippleTexture, Wave0NormalTexture0, WaveBlendTexture0, OceanFarNormalTexture, OceanFlowTexture, OceanNearNormalTexture<br>b0 cbPerFrame, b1 Ocean, b2 cbMeshFlags, b3 View, b4 cbOceanParam|o1.xyzw, o2.xyzw, o3.xyzw|unrolled|
|[PS_9fff2cf27a377a6a](dumps/PS_9fff2cf27a377a6a.asm)|0.643 / 180.0|Empty depth-only PS, likely shadow caster|—<br>—|none|ret only|
|[CS_f5569863858f532a](dumps/CS_f5569863858f532a.asm)|0.547 / 1.0|Fog spotlight injection, profile and atlas visibility|ExposureBuffer, volumetricLightTexIn, spotShadowParams, profilesTex, spotLightShapeData, spotLightData, spotLightGridData, shadowTexture<br>b1 cbVolLightCommon|u0 volumetricLightTex · 4×4×4|cluster list|
|[PS_1b60ae04e009c09f](dumps/PS_1b60ae04e009c09f.asm)|0.490 / 1.0|Velocity/matrix temporal color resolve with luminance compression|depthTexture, velocityTexture, prevVel, prevRT, currRT<br>b0 $Globals|o0.xyzw|3×3 current + reprojected history, early returns|
|[PS_a63544fc32285a78](dumps/PS_a63544fc32285a78.asm)|0.474 / 1.0|Half-resolution temporal scalable AO with directional term|DepthTex, NormalTex, SpecularTex, VelocityTex, PrevDepthTex, PrevAOTex<br>b0 SAOParams|o0.xyzw|g_NumSamples spiral|
|[PS_e05da8308225f857](dumps/PS_e05da8308225f857.asm)|0.423 / 1.0|Deferred directional lighting plus bounded point light|ExposureBuffer, albedo, specular, normal, depth, shadow<br>b0 $Globals, b1 cb1|o0.xyzw, o1.xyzw|sphere branch|
|[PS_9d472041828e9d36](dumps/PS_9d472041828e9d36.asm)|0.406 / 2.0|Deferred ambient specular, local cubes, sky, LUT and SSR composite|ExposureBuffer, albedo, specular, normal, depth, ao, shadow, ambientIBLSpecTexture, envLUT, screenSpaceReflectionTexture, lightProbeWeightData, iblCubes, iblCubeMasks<br>b0 $Globals, b1 LightAmbientSpecularParam, b2 LightProbeCB, b3 skySHCB|o0.xyzw|up to 3 unrolled probes|
|[PS_0f778138d2cdb427](dumps/PS_0f778138d2cdb427.asm)|0.402 / 3.0|CHR_NhBasic layered character G-buffer and motion|BaseColor0_Texture, BloodTexture, BloodTexture_Mask, DirtTexture, DirtTexture_Mask, LayeredMask0_AlphaTextures, LayeredMask0_BaseColorTextures, LayeredMask0_SpeculerTextures, MRS0_Texture, Normal0_Texture, Occlusion0_Texture, StoneColor_Texture, StoneNormal_Texture, SweatTexture_Mask, ExposureBuffer<br>b0 cbPerFrame, b1 CHR_NhBasic, b2 cbMeshFlags, b3 View|o0.xyzw, o1.xyzw, o2.xyzw, o3.xyzw, o4.xy|dither discard, material branches|
|[PS_a9626ae53dc6bb52](dumps/PS_a9626ae53dc6bb52.asm)|0.368 / 1.0|White balance, tone curve, chroma grading and sRGB transfer|tTex<br>b0 COLOR_FILTER_PARMS|o0.xyzw|feature selects and gamut branch|
|[PS_4dd20e3de8753a1f](dumps/PS_4dd20e3de8753a1f.asm)|0.341 / 2.0|Deferred diffuse ambient spherical harmonics|ExposureBuffer, albedo, specular, normal, depth, ao, shadow, lightProbeWeightData, gridLightingParams, lightProbeSHDataRGB0, lightProbeSHDataR14, lightProbeSHDataR58, lightProbeSHDataG14, lightProbeSHDataG58, lightProbeSHDataB14, lightProbeSHDataB58<br>b0 LightAmbientDiffuseParam, b1 LightProbeCB, b2 skySHCB|o0.xyzw|up to 3 unrolled probes + sky|
|[PS_ae71bf5825ec397a](dumps/PS_ae71bf5825ec397a.asm)|0.307 / 3.0|Screen-space directional shadow resolve|depth, shadowMapArrayTexture<br>b0 $Globals|o0.x|6 rotated comparisons + optional 6 next cascade|
|[CS_e7f85c3aa46653a5](dumps/CS_e7f85c3aa46653a5.asm)|0.293 / 2.0|In-place complex 256² transpose|—<br>—|u0 RWFFTTranspose · 8×8×1|triangular tile decode|
|[PS_a852ff22e3ec1fd9](dumps/PS_a852ff22e3ec1fd9.asm)|0.269 / 247.0|Dual-layer masked ENV_BMNRO G-buffer|BaseColor0Texture, BaseColor1Texture, BlendMask1Texture, MRO_Mix0Texture, MRO_Mix1Texture, Normal0Texture, Normal1Texture<br>b0 ENV_BMNRO2_VCMask, b1 cbMeshFlags|o1.xyzw, o2.xyzw, o3.xyzw|straight line|
|[PS_1adb49961397d0f8](dumps/PS_1adb49961397d0f8.asm)|0.268 / 1.0|FX_Polar procedural radial noise with atmospheric fog|FogATex0, ExposureBuffer<br>b0 cbAtmosphericScattering, b1 FX_Polar, b2 View|o0.xyzw|unrolled angular noise, fog branch|
|[PS_d92abbacc48d054b](dumps/PS_d92abbacc48d054b.asm)|0.224 / 1.0|Fog volume reconstruction and sky composite|volumetricLightTexIn, noiseIn, DepthTex<br>b0 $Globals, b1 cbVolLightCommon, b2 inSkySHCB|o0.xyzw|4 filtered light taps + transmittance|
|[PS_8eb92e1ddc5b67a0](dumps/PS_8eb92e1ddc5b67a0.asm)|0.221 / 3.6|CHR_NhHairBlendTips hair G-buffer and motion|BaseColor0_Texture, DirtTexture, DirtTexture_Mask, LayeredMask0_AlphaTextures, LayeredMask0_BaseColorTextures, LayeredMask0_SpeculerTextures, MRS0_Texture, Normal0_Texture, Occlusion0_Texture, OpacityMask0_Texture, StoneColor_Texture, StoneNormal_Texture, hairNoiseTexture, DitherTex, ExposureBuffer<br>b0 cbPerFrame, b1 CHR_NhHairBlendTips, b2 cbMeshFlags, b3 View|o0.xyzw, o1.xyzw, o2.xyzw, o3.xyzw, o4.xy|opacity/dither discard|
|[CS_8a4d09f9e3a30d0f](dumps/CS_8a4d09f9e3a30d0f.asm)|0.212 / 1.0|Froxel probe influence mask|gridLightingParams, cullResBufferProbes<br>b1 cbVolLightCommon|u0 volumetricLightFogMask · 4×4×4|cell probe count|
|[PS_0e8a23fcc5dbe22a](dumps/PS_0e8a23fcc5dbe22a.asm)|0.208 / 2.0|Clustered deferred spot lighting with profiles|ExposureBuffer, albedo, specular, normal, depth, lightShapeData, lightData, gridDatas, ao, profilesTex<br>b0 $Globals|o0.xyzw, o1.xyzw|find first hit then shade remainder|
|[PS_4ccaee58ca589317](dumps/PS_4ccaee58ca589317.asm)|0.206 / 8.0|CHR_NhBasic depth-only coverage|—<br>b0 cbPerFrame, b1 CHR_NhBasic|none|16-level dither discard|
|[CS_0b48ad8e980dfa69](dumps/CS_0b48ad8e980dfa69.asm)|0.202 / 2.0|In-place 256-point complex row FFT|—<br>—|u0 RWFFT · 128×1×1|8 unrolled stages, 9 group syncs|
|[PS_a28ab45fc2c3ae27](dumps/PS_a28ab45fc2c3ae27.asm)|0.192 / 1.0|Bounded sharpen in compressed color space|gauss_src, sharpen_src<br>b0 cbSharpen|o0.xyz|3 Gaussian input taps + source|

Times already include all calls. Static sample/gather counts from the ASM are 68 for 9a9a, 36 for bffa, 24 for 3fa4 and 14 for 2658. Counts exclude loads. Loop execution, branching and filtering determine actual work.

## Ranked experiments

Ranges are engineering targets in ms/frame for this view, based on the fraction of work affected. They assume the triggering conditions occur and the affected instructions limit throughput. Every change can save zero or regress. No replacement has been timed. L numbers refer to the linked files. D numbers count DWORDs from the SHEX/SHDR version token, starting at zero. bN[k] starts at byte 16k.

|Rank|Candidate|Target|Risk and implementation|
|---|---|---:|---|
|1|bffa empty cloud blocks|0.04–0.18|Low for finite inputs. After L303 guard D1922–3528 with any nonzero r13 component. Keep L488–489 unconditional.|
|2|f95f carry slice boundary|0.03–0.12|Low. HLSL replacement below. Also test two successive loads in flight, retaining serial accumulation.|
|3|e7f8 coalesced transpose|0.04–0.12|Low with matching dispatch. Two padded shared tiles, exact permutation below.|
|4|f556 reject empty depth cells and defer light fetch|0.02–0.10|Low. Insert unsigned start ≥ end after L240 before D488 and copy t1 to u0 then return. Move t5 loads D625–679 inside the cone test before D709.|
|5|2658 fully baked terrain|0.03–0.16|Medium. If many distant patches qualify, specialize as below. Check palette flags and texture gradients.|
|6|f1f6 skip unused cube filtering|0.01–0.08|Low. When b1[31].w = 0 the L269 select returns SH alone. Branch around L247–257 and 261–269, retaining L258–260 and copying r6.xyz to r5.xyz on the zero path. For nonzero scale test sharing the constant direction, LOD 20 samples per group.|
|7|ae4a short probe lists|0.02–0.09|Low. Specialize one-entry tiles, avoiding the sorting loop. Keep the packing and priority rules below.|
|8|a962 uniform color modes|0.01–0.06|Low. Branch around L105–120 if b0[11].z is false, L140–148 if b0[12].z is false, and L150–177 if b0[12].w is false after checking live registers. Preserve final transfer and alpha.|
|9|9a9a water specialization|0.01–0.10|Low only for proven disabled terms. Move six t35 loads L1550–55 into L1557 before L1558. Specialize uniform zero foam weights as below.|
|10|8a4d saturated mask|0.005–0.04|Low. After L171 break if r1.z ≥ 1. Each smoothstep contribution is nonnegative, L174 saturates. Also test moving L113–120 ahead of world reconstruction and storing zero for empty cells.|
|11|3fa4 reuse center depth and simplify finite check|0.005–0.04|Low after validating sampling alignment. Preserve history flags exactly.|
|12|a635 lower AO count, opt-in|0.02–0.08|Medium. Try 75% of observed N only for N ≥ 8. Preserve sample spacing and normalization. Watch contact noise and temporal trails.|

### Clouds and fog

**bffa** computes an upper dome when cos(elevation parameter) > 0, otherwise black with unit transmittance. L151–156 compute N = (int(92 − 60·cos) + 3) & 124. L172–490 advances by four. Each iteration uses 4 × 7 Worley samples weighted by b0[17].xyzw and b0[18].xyz, then four ET and four ET-range samples and angular evaluation. At L303 r13 is the four optical increments. If all zero, transmittance r8.w and radiance r7.xyz are unchanged for finite scattering. Use a spare temp, compare to zero and OR all four predicates. Preserve r11.xyz for position advance. Measure coherent empty blocks, especially in clear skies. Reject on NaN differences. A separate exact experiment is to interleave coordinate generation L187–193,194–200,201–207,208–214 with their respective sample blocks L215–235,236–256,257–277,278–298 to shorten live ranges. Compare compiled register pressure, since the driver may already schedule this.

For an optional quality mode when empty blocks are rare, at D455 change the two float literals −60 and 92 to −45 and 69 before rounding. Keep D469 onward intact so distance and optical increments use the new N (24–72). Rough ceiling ~0.26 ms if entirely march-bound. Check horizon banding and motion. Avoid a transmittance threshold without a radiance bound.

**Fog** costs 2.404 ms for four CS passes, 2.628 including d92a. Expected resource flow by signature:

- 8a4d reads 256-byte probe cells at x/40 + 4·(y/30) + 12·(z/32) with integer quotients, count at +0 and IDs from +16. Its mask u0 feeds f1f6 t1.
- f1f6 emits u0 light/density, u1 UNORM density and u2 behind mask. b1[20].z already gates four noise samples. Depth mip 5 affects u2, so an early return based on depth would lose valid u0/u1. f556 reads light at t1, already copies negative-header tiles at L197–202, and adds spot lighting into a separate u0 using t6 cell ranges, t4 shape, t5 parameters, t3 profile, t2 transform, t7 shadow. Retain the copy even for empty lists.
- f95f expects final injected light t0 and density t1. Its u0/u1 should feed d92a t0/t1 alongside depth t2. Check for other injections and u2 readers before combining anything. Injection uses XY parity jitter in Z. Integration uses fixed centers.

For **f95f**, retain 8×8×1, return outside 160×90, Texture3D<float4> t0, Texture3D<float> t1, RWTexture3D<float4> u0, RWTexture3D<unorm float> u1. Use float4 C[27] at b1. L81–113 can use the following recurrence with the same log2/exp2 and multiply-add order. Use exact 1/128, including the last upper boundary beyond 1.

```hlsl
// Z(i) = exp2(log2((i+0.5f)/128.0f)*C[24].z) * rcp(C[22].z) + C[22].y
float z0 = Z(0), tau = 0, scale = C[22].x*C[23].x;
float3 L = 0;
[loop] for (int i=0; i<128; ++i) {
    uint3 p = uint3(id.xy,i);
    float z1 = Z(i+1);
    L += exp2(-tau*1.44269504f)*light.Load(int4(p,0)).rgb;
    tau += density.Load(int4(p,0))*((z1-z0)*scale);
    float T = exp2((-tau*C[25].w)*1.44269504f);
    outLight[p] = i ? float4(L*C[26].xyz,T) : float4(0,0,0,0);
    outNoise[p] = i ? T : 1;
    z0 = z1;
}
```

This removes 127 of 256 boundary evaluations per column. Slice zero contributes internally. Only reuse T as the next attenuation when C[25].w is exactly one. Preserve both writes for every slice. No cross-thread scan is needed.

### Water 9a9a and f42b

9a9a uses **oi_WaterRiver_flow_Oceantest2j_watercolor_HitFaomD_Material**. L880–1179 use exposure t30, linear depth t22, masks and animated foam t16–19, distance field and foam t26–29, waves t24–25 and ripple t23. L1180–1320 use sky SH t31, scene color t20, depth-tested distortion t22, ramp t21 and G-buffer t7. L1354/1367/1390 choose directional cascade 0, 1, 2 or fallback 3 using b7 projection bounds. L1421–32 perform four weighted t14 comparisons. L1468–69 sample cloud shadows t13/t12. L1503 applies t8 water specular mask.

L1511–25 index a 32×32 pixel tile using b1[2].x row stride. Let d = max(4, −v2.y − b0[1].w). Slice = int(min(31,6.116255·log2(0.1d+0.7))). Each grid record is 512 bytes. Read uint at byte 384 + 4·slice. Iterate **[word >> 16, word & 65535)**, increment by one, reading light ID at byte 4·index in that record. These are list offsets. A literal 64 tests atlas eligibility.

|ASM and D bounds inclusive|Grid / iterator|Work|
|---|---|---|
|1533–1698, 5831–7149|t34 r15.w|Shadowed point. t37 sphere and facing test, t36 parameters. ID <64 selects t32 projection and t35 face atlas data, four t11 compares, else visibility 1.|
|1709–1868, 7213–8413|t38 r16.w|Shadowed spot. t40 sphere, cone and facing, t39 parameters. ID <64 and b9[0].x nonzero enable t33 projection and four t11 compares. t15 profile when r20.y ≥ 0.|
|1874–1940, 8449–8939|t41 r11.w|Unshadowed point. t43 sphere and facing then t42 attenuation and BRDF.|
|1946–2033, 8975–9600|t44 r12.w|Unshadowed spot. t46 sphere, cone and facing then t45 attenuation, t15 profile if r16.w ≥ 0.|

L2047–49 sample BRDF LUT t6 and existing SSR t10. b2[7,13,19].x < 0 selects cylindrical XZ falloff versus projected box bounds. Positive weights gate three t1/t0 cube and mask pairs at L2174/2211/2245. t9 supplies sky. L2312 enters Rayleigh/Mie t5/t4 past b3[0].x. L2391 enables t3/t2 fog via b3[9].x, with extra distance term past b3[12].x. L2478–83 emit color and previous projected UV minus current UV, zw = (0,1).

Do not cap light counts without occupancy evidence. If b5[25,37,28,31].x are zero individually, replace the corresponding t18 sample and multiply at L979/1004/1036/1065 with zero for finite inputs. Backward-slice only dead producers, retaining other channels. Use uniform branches or draw-selected variants. For f42b, L372–373 blends toward three far normals L354/355/366 by saturate(v1.y / b1[19].x). At factor zero those three can be omitted, retaining L365 UV scaling. Use explicit gradients computed before divergent flow or a proven whole-draw variant. Compare motion and shoreline speculars. Two calls alone cannot establish duplication.

### Other implementation details

- **e7f8** retains RWStructuredBuffer<float2> u0 stride 8, group 8×8 and base = group.z << 16. Verify Dispatch(528,1,layers). Decode group.x by subtracting row lengths 32,31,… until remainder < length, then tile Y = row and X = row + remainder. For lane (i,j), read A at (8X+i,8Y+j) and B at (8Y+i,8X+j), address base + y·256 + x. Stage both in shared [8][9] arrays at [j][i]. Synchronize all lanes, then write B[i][j] to A’s address and A[i][j] to B’s address. Diagonal tiles read and write A only, with the same barrier. Original lane-level return would deadlock a barrier. Exhaustive CPU enumeration confirmed 32,896 unique triangular pairs including diagonal. **0b48** uses layer group.y, row group.x, two adjacent elements per lane and bit reversal. It already uses LDS. Try folding the final butterfly into direct stores with remapped output indices only after bitwise transpose tests. Combined FFT budget 0.495 ms. Ocean use is plausible, its consumer is unverified.
- **ae4a** uses b0[0].xy bounds, tile = (y>>6)·b1[4].x + (x>>6), b2[tile] four IDs, −1 sentinel. A valid x and sentinel y = −1 permit one evaluation. Retain material alpha > 0.5 or clear high bit, b3 base 6·(ID & 65535), shape falloff, >0.036155 acceptance, priority bits 16–22 and L346–381 normalization/packing. If all four examined and still short, t2 stride 256 supplies count +0 and IDs +4+4i starting at i=4. Preserve empty tile sentinel. Compare all packed uint channels exactly. Likely consumers 4dd2 t7 and 9d47 t10. Never merge two invocations solely on matching dimensions.
- **2658** L144–154 computes smoothstep(b0[0].y,z,distance(v1,b1[0].yzw))·b1[1].z. At exactly one, use t1 baked normal and t0 baked color/alpha plus b0[0].x for o1.w. Preserve mask t6 decode, b3 palette lookup and b2 flag for o3.w L287–290. Omit t2–5 and t7 only on this path. Preserve L220–252 oct packing and L275–281 conversion. Check rounding near quantization edges. Keep implicit derivatives valid as for f42b.
- **3fa4** L74–121 chooses nearest depth and velocity, L123–146 handles matrix fallback. Reuse original L75 r1.y in a spare scalar for L163 D730 only with matching pixel centers, mip and point clamp. L156 handles invalid UV. L175–221 gathers current RGB, stencil (224 and 8), history and flags. L413–424 checks prior velocity/depth. L484 adds history-neighborhood checks when bit 4 is clear. Replace L542–554 with any((asuint(rgb) & 0x7fffffff) >= 0x7f800000) using unsigned integer comparisons. Keep L555 clearing both outputs. No general sky bypass. 1b60 already returns for invalid reprojection and has a separate history contract.
- **a635** already returns white at depth 1. Compute a local integer N from b0[18].y (byte 292), feed both D1174 itof and D1204 ige. L235–246 controls radius and angle, L273 normalizes. Keep jitter b0[12].w and history. **ae71** can move L220–226 next-cascade bounds test after L190 and guard L191–229, leaving r1.w unchanged outside. Keep both six-tap means. **a28a** compresses each sample before weighting, so linear pairing changes the filter.

- **0f77** keeps its coverage test before material reads. For b1[1].w = 0 the t10 occlusion factor L507–510 becomes one. For b1[3].y = 0 trace dead stone contributions at L506/528/544, preserving other uses and motion. Leave 8eb9 opacity and dither intact. Do not force early depth writes across discard.
- **4dd2 and 9d47** both extract probe IDs with >>8 and test <255 before expensive reads. A zero weight alone cannot justify deleting an ID. Preserve the sky fallback and SSR contribution. For **e05d** test a uniform no-point-light variant only when b1[0].w is zero, bypassing L263’s body while retaining directional and both MRTs. **0e8a** already defers material loads until the first valid spotlight.

## Hook and scheduling safeguards

All 29 FNV-1a hashes matched the binaries. Instruction-length walks matched each ASM through the end of its code chunk. Use original hash, stage, chunk bounds and expected operand patterns. For bffa the optional float literals are D461 and D463. Rebuild token count, chunk size, subsequent offsets, total size and checksum with the sibling patcher’s ComputeDxbcMd5. Adjust dcl_temps for added registers. Compile HLSL once per variant via d3dcompiler_47 D3DCompile cs_5_0 or ps_5_0, retain signatures and original shader fallback. Disassemble and validate before enabling.

**No half-rate chain is proven safe by this aggregate capture.** Record ordered dispatch XYZ, view resource identity and generation, subresource ranges, clears, copies, writes, b-slot values and history swaps across frames. Track deferred execution if enabled. Avoid synchronous readbacks.

- Cloud u0 writes trunc(thread.xy + b0[45].xy), b0[44].zw scales coordinates. At 1.6 calls/f a skipped region can go stale. Reuse only for identical region, inputs and unchanged destination contents. For approximate cadence retain a complete previous dome, update a separate full cycle and swap only after coverage and all readers are verified. Invalidate on weather, lighting, view or resource changes.
- Keep fog, AO, temporal color and both TAA outputs current. FFT is in-place. Never omit one transpose or row pass. Caching requires a separate completed output and proof that no consumer or next-frame simulation needs the overwritten intermediate. Far shadows require unchanged transforms, atlas ownership, casters and no clear. Keep full rate until traced.
- **9fff** may bind null only on verified DSV-only draws without color/UAV or coverage dependencies. Preserve logical PS state and restore before other draws. Expect near zero, as the shader already returns immediately. Keep 4cca discard. ce36 has only three samples. Test redundant state-call filtering on its 712 draws and a852’s 247, with full slot/range, offsets, class instances and hazard invalidation. Measure CPU separately. CopySubresourceRegion’s 0.393 ms includes unknown regions. Elide only repeated identical copies with unchanged source and destination generations and no observable side effects.

Validate one toggle at a time with alternating warmed runs at matched clocks and camera. Compare GPU timestamps and clean frame percentiles separately. Check intermediate UAV/MRT differences, exact integer flags and FFT bytes, then motion, disocclusion, rain, sunset, night lights and camera cuts. Reject gains within run variance or visible temporal instability.
