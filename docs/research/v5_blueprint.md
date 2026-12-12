# FFXVDeckOpt v5 and v6 · native 1280×720

Research only. I walked the SHEX token lengths against the eight disassemblies, checked the captured bindings and read the original patch words. The supplied timings are baseline costs. All savings below are experiment budgets assuming the indicated fraction of GPU time disappears. Zero gain or a regression is possible. No replacement has been compiled, installed, timed or validated in motion here.

|Priority|Experiment|Conditional saving in ms/frame|Assumption|
|---|---|---:|---|
|1 v5|1b60 temporal SSR empty footprint|0.15–0.29|38–65% off 0.40–0.443 in mostly empty scenes|
|2 v5|ae4a probes, specialize empty/single tiles and prune rejected probes|0.07–0.17|10–25% off both dispatches together|
|3 v5|3fa4 TAA, preserve all nine colors and history|0.07–0.16|8–18% off 0.88|
|4 v5|fa6d + 389d exact dither simplification|0.04–0.15|4–7% off combined vegetation costs|
|5 v6|70e2 SSR stride ×1.5|0.08–0.14|40–70% of 0.585 spent stepping, one third fewer steps|
|6 v6|9a9a + f42b zero-weight wave path|0.04–0.12|2–5% off combined 2.42 with distant water|
|7 v6|9a9a centered directional and local shadow taps|0.02–0.09|1–5% off 1.795 if shadowed|

Priority includes visual risk and scene coverage. Do not sum these as guaranteed gains. No scaling, interpolation, resolution change or frame generation. Start with v5. Keep approximate v6 switches off until motion tests pass.

## Temporal SSR · PS_1b60ae04e009c09f

Trace 469–471 shows 70e2 → 1b60 → 9a9a. Both SSR draws have 1280×720 viewports, format 10 outputs and no DSV. There is no stencil or water test in 1b60. It uses sample-frequency linear TEXCOORD0.xy at v1, unused SV_Position v0 and float4 SV_Target0. b0 is column-major float4x4 motion @0, float4 dims @64, **float** paused @80. Texture2D t0 float depth, t1/t2 float2 current/previous velocity, t3/t4 float4 previous/current RT. s0 linear clamp, s1 point clamp, s2 point border. All sample levels are zero.

Lines 65–188 explain the desert cost. Velocity.y==1 or paused==0 selects matrix reprojection using center depth, otherwise add decoded velocity as in TAA below. Out-of-bounds returns current RGB divided by 1+max(luma,1e-5)/16 and original alpha. In bounds, nine current taps are compressed, then weighted by 1-alpha. Only **after** the sum is ≤0.01 does it return (0,0,0,1). History has not been sampled yet. A zero RGBA tap has full weight. Neither black center RGB nor two matching centers prove an empty footprint. Sky can border water. The trace cannot establish the actual desert alpha histogram.

**Exact-order alpha test with no new texture reads.** Here is a direct alternative to recompiling 1b60. Replace SHEX [311,1023) using the original slices in this order. The old span SHA-256 is b18b41c8c0d5cbf98561db55fbadc91e95216b9360de1c32600602a3bd441e5b. D311=07000036 and D1022=01000012. Each slice is half-open.

1. Emit the eight neighbor address and fetch blocks [311,343), [381,415), [453,480), [518,549), [587,613), [651,672), [710,723), [761,774). The center is already in r2. These fetches do not depend on the deferred RGB calculations.
2. Emit [812,820). For j=0..7 emit [827+22j,835+22j) then [842+22j,849+22j), changing the latter instruction’s destination token at source D843+22j from 001000f2 to 00100082 in this copy only. This accumulates r20.w alone in original order.
3. Emit [1003,1023), including the original compare, if, miss return and else. In the else emit the deferred RGB blocks [343,381), [415,453), [480,518), [549,587), [613,651), [672,710), [723,761), [774,812). Then emit the **original** [812,1003) unmodified and resume at D1023. The original endif closes the branch. This adds 128 words and recomputes coverage in active water, but skips 40 neighbor compression instructions and nine RGB products on misses. Compare this against the gather path, especially if the compiler already sinks arithmetic.

**Lower read count experiment.** Insert this before velocity at the first executable instruction, with fallback into the untouched original. For aligned same-size mip 0, interior pixels and a verified point sampler, three GatherAlpha plus one point read cover all nine. A center miss also makes the out-of-bounds branch equivalent. Require finite motion inputs and exact miss center. Keep border pixels on the original path. For a cheaper in-bounds-only variant insert after the original out-of-bounds return and drop the center RGB check. In that version use the existing center sample and three additional gathers plus SE (or four gathers). Test both against simply moving the existing nine alpha tests before compression. Gather can lose on dense water.

```hlsl
float2 h = dims.zw;
float4 a = curr.GatherAlpha(border,uv-.5*h);               // W C N NW
float4 b = curr.GatherAlpha(border,uv+float2(.5,-.5)*h);   // C E NE N
float4 c = curr.GatherAlpha(border,uv+float2(-.5,.5)*h);   // SW S C W
float4 se = curr.SampleLevel(border,uv+h,0);
bool empty = all(a==1) && all(b.yz==1) && all(c.xy==1) && se.a==1;
[branch] if (empty && all(uv>h) && all(uv<1-h)) {
    float4 center = curr.SampleLevel(border,uv,0);
    if (all(center==float4(0,0,0,1))) return center;
}
```

For the fallback retain the original alpha-weighted RGB mean, fill center toward history by center alpha and neighbors toward mean by their alpha. Average diagonal+center and axial+center extrema separately for lower/upper RGBA. Convert RGB bounds to Y,Cg,Co, clip history componentwise, clamp alpha, multiply history RGB by 1-clippedAlpha. Weight 0.995 when any transformed span ≥2/255 and any history component lies within 0.002 of either bound, else 0.8. Invalidate when current velocity.y==1 and previous velocity.y!=1. Preserve inverse compression. A 0.10 ms result requires removing roughly 75% of total work. Only consider skipping the draw if the producer is proven empty, border behavior matches and the output gets the correct miss value every frame.

## TAA · PS_3fa45c24ee1171e5

Reference design for ps_5_0. v0 float4 SV_POSITION unused, v1 linear float2 TEXCOORD0. o0.xyz float3 SV_Target0, o1.x **uint** SV_Target1. b0 is 208 bytes. Matrix columns map to consecutive float4 registers. Use the game samplers. Do not assume Load clamps at boundaries. For compactness the following blocks form one shader. Compile with strict arithmetic for the reference. Check actual compiler output and divergent paths before benchmarking.

```hlsl
cbuffer cbTemporalAA : register(b0) {
    float4 sizeAA, frameBits, jitter;                // 0 16 32
    column_major float4x4 motion, recon;             // 48 112
    float4 unproject;                               // 176 unused
    float k; bool paused, hair, water;                // 192 196 200 204
};
SamplerState pt : register(s0), lin : register(s1);
Texture2D<float4> cur : register(t0), hist : register(t1);
Texture2D<uint> bits : register(t2);
Texture2D<float4> depth : register(t3), prevDepth : register(t4);
Texture2D<uint2> stencilAA : register(t5);
Texture2D<float4> vel : register(t6), prevVel : register(t7);
struct OutAA { float3 rgb:SV_Target0; uint flags:SV_Target1; };
OutAA emitAA(float3 rgb,uint flags) {
    OutAA o;
    bool bad=any((asuint(rgb)&0x7f800000u)==0x7f800000u);
    o.rgb=bad?0:rgb; o.flags=bad?0:flags; return o;
}
float2 decodeV(float2 v) {
    if(v.y!=1 && abs(v.x)>=4) v.x-=4*sign(v.x);
    return v;
}
float3 mapAA(float3 x) { return x/(1+k*dot(x,float3(.2126,.7152,.0722))); }
float3 yc(float3 x) { return float3(.25*x.r+.5*x.g+.25*x.b,
    .5*x.g-.25*x.r-.25*x.b,.5*(x.r-x.b)); }
float3 rgbAA(float3 x) { return float3(x.x-x.y+x.z,x.x+x.y,x.x-x.y-x.z); }
float3 fetchAA(float2 p) { return mapAA(max(cur.SampleLevel(pt,p,0).rgb,0)); }
void nearer(inout float z,inout float2 off,float d,float2 q) {
    if(!(z<d)) { z=d; off=q; }
}
OutAA main(float4 pos:SV_Position,float2 u:TEXCOORD0) {
    float2 h=sizeAA.zw, sz=sizeAA.xy;
    float4 a=depth.GatherRed(pt,u-.5*h);
    float4 b=depth.GatherRed(pt,u+float2(.5,-.5)*h);
    float4 c=depth.GatherRed(pt,u+float2(-.5,.5)*h);
    float z=a.y; float2 off=0;
    nearer(z,off,a.x,float2(-1,0)); nearer(z,off,a.z,float2(0,-1));
    nearer(z,off,a.w,float2(-1,-1)); nearer(z,off,b.y,float2(1,0));
    nearer(z,off,b.z,float2(1,-1)); nearer(z,off,c.x,float2(-1,1));
    nearer(z,off,c.y,float2(0,1));
    nearer(z,off,depth.SampleLevel(pt,u+h,0).x,float2(1,1));
    float2 dv=vel.SampleLevel(pt,u+off*h,0).xy;
    float2 v=vel.SampleLevel(pt,u,0).xy;
    bool valid=v.y!=1, useDV=paused && dv.y!=1, borrowed=useDV && !valid;
    float4 m=mul(motion,float4(u,a.y,1));
    float2 camera=m.xy/m.w, p=useDV?u+decodeV(dv):camera;
    float3 raw=max(cur.SampleLevel(pt,u,0).rgb,0);
    if(any(abs(p-.5)>.5)) return emitAA(raw,0);
    uint st=stencilAA.Load(int3(int2(u*sz),0)).y;
    bool tagged=(st&8)!=0;
    bool responsive=(tagged && abs(v.x)>=4) || (water && (st&224)==32);
    [branch] if(responsive) return emitAA(max(mapAA(raw),0),0);
    float3 C=mapAA(tagged?max(cur.SampleLevel(lin,u+jitter.xy,0).rgb,0):raw);
    float3 W=fetchAA(u-float2(h.x,0)), E=fetchAA(u+float2(h.x,0));
    float3 N=fetchAA(u-float2(0,h.y)), S=fetchAA(u+float2(0,h.y));
    float3 NW=fetchAA(u-h), NE=fetchAA(u+float2(h.x,-h.y));
    float3 SW=fetchAA(u+float2(-h.x,h.y)), SE=fetchAA(u+h);
    float3 H=yc(mapAA(hist.SampleLevel(lin,p,0).rgb));
    float3 cc=yc(C), w=yc(W), e=yc(E), n=yc(N), s=yc(SW);
    float3 nw=yc(NW), ne=yc(NE), sw=yc(S), se=yc(SE);
    float3 lo=min(cc,min(min(w,e),min(n,s))), hi=max(cc,max(max(w,e),max(n,s)));
    lo=.5*(lo+min(lo,min(min(nw,ne),min(sw,se))));
    hi=.5*(hi+max(hi,max(max(nw,ne),max(sw,se))));
    float2 outer=max(float2(max(2*w.x+nw.x+sw.x,2*e.x+ne.x+se.x),
                            max(2*n.x+nw.x+ne.x,2*s.x+sw.x+se.x))*.25,.2);
    float2 inner=max(float2(2*cc.x+n.x+s.x,2*cc.x+w.x+e.x)*.25,.2);
    bool edge=((1-outer.x/inner.x)-outer.y/inner.y)+1>.2;
    uint old=bits.Load(int3(uint2(p*sz),0)), low=old&255;
    bool changed=(st&224)!=(stencilAA.Load(int3(int2(p*sz),0)).y&224);
    uint mask=(uint)frameBits.z, keep=(uint)frameBits.w;
    uint next=changed?0:((low&keep)|(edge?mask:0));
    bool stable=next!=0 && next==low;
    uint timer=(edge!=((low&mask)!=0))?8192u:((uint)max(int(old>>10)-1,0)<<10);
    uint flags=next|timer|(stable?256u:0u);
    float3 mid=.5*(lo+hi), d=H-mid;
    float3 L=(lo-mid)*rcp(d), U=(hi-mid)*rcp(d);
    L=L<0?1000:L; U=U<0?1000:U;
    float3 clipped=rgbAA(mid+d*min(min(L,U),1));
    float speed=length((p-u)*sz), fast=min(2*speed,1);
    float weight=tagged?1-fast:1;
    [branch] if(!borrowed && a.y!=1 && (!valid || (changed && fast>=1))) {
        float2 q=valid?u+decodeV(v):camera;
        float2 pv=prevVel.SampleLevel(pt,q,0).xy;
        if(pv.y!=1 && prevDepth.SampleLevel(pt,q,0).x<a.y) {
            if(fast>=1) { clipped=rgbAA(mid); weight=0; }
            if(!valid && length(2*decodeV(pv)*sz)>=1) weight=0;
        }
    }
    uint4 A=bits.GatherRed(pt,p-.5*h);
    uint4 B=bits.GatherRed(pt,p+float2(.5,-.5)*h);
    uint4 D=bits.GatherRed(pt,p+float2(-.5,.5)*h);
    uint around=A.x|A.y|A.z|A.w|B.y|B.z|D.x|D.y|bits.Load(int3(uint2((p+h)*sz),0));
    float3 now=C;
    if(!(around&256)) now=N*recon[0][1]+NW*recon[0][0]+NE*recon[0][2]
        +W*recon[1][0]+E*recon[1][2]+S*recon[2][0]+SW*recon[2][1]
        +SE*recon[2][2]+C*recon[1][1];
    weight*=stable?.995:(.9-.5*min(speed/16,1));
    if(hair && tagged) weight=.8;
    float3 x=lerp(now,clipped,weight);
    return emitAA(max(x/max(1-k*dot(x,float3(.2126,.7152,.0722)),1e-5),0),flags);
}
```

**Review traps.** Lines 74–109 select the minimum depth, last wins ties, including SE on a flat plane. Matrix reprojection uses the original center. Reusing gather.y assumes matching pixel centers. Lines 178–187 and 281–286 put physical SW in r4.xzw and S in r9.xyz. Lines 340–376 and 517–518 consequently use SW as logical south and S as logical southwest. Preserve this oddity. Verify with an asymmetric neighborhood. The clip is per component, with no shared minimum across axes. The responsive return is compressed center with zero flags (539), whereas the outside return is raw. Internal scratch flags are 1 valid, 2 tagged, 4 responsive, 8 class mismatch, 16 stable, 32 bypass reconstruction, 64 edge, 128 depth==1, 512 borrowed, 2048 class 224. Only the packed history expression goes to the integer target. The class-224 marker has no separate final effect. Do not return early for zero motion. The original continues updating history.

The design replaces 9 RGB gathers + 1 point with 9 point reads and reuses center depth. Retain the original gathers as a control. Previous depth/velocity fetches are needed only inside the shown gate. If finite exceptional inputs matter, compare emitted min/max NaN behavior and the post-max exponent check. A five-color cross changes edge bits and reconstruction. Keep it out of the quality preset. Match MRT1 exactly over sequences before claiming temporal equivalence.

## Light probe weights · CS_ae4a5d38d88e3370

No depth==1 exit. There is a bounds check and an empty tile sentinel **before** depth. Trace 383 and 388 share t0 and t1 but have different t2 buffers and different 1280×720 R16G16B16A16_UINT UAVs. Never drop the second dispatch. One tile is 64×64 pixels, shared by 8×8 groups of 8×8 threads. Empty output is four 0xff00 words. Depth 1 can reconstruct a position inside a probe. Only enable SKY_UNUSED after proving no consumer needs those pixels or showing identical UAVs. If 30% of baseline cost is in active sky lanes and 70% of that disappears, the estimate is 0.69×0.30×0.70 = 0.145 ms. If sky tiles already have cache.x==-1 the gain is zero. Count active sky and single-entry tiles separately per dispatch.

The following cs_5_0 candidate keeps the original register layout. b0 reflects 32,704 bytes but only the first uint2 is live. The unused region is count @8, padding through 63, then 510 records of 64 bytes (float3 position + float radius, float3 X + uint textureIndex, float3 Y + uint weightScaling, float3 Z + float sphereScalingAndIntensity). b1 matrix @0 and gridCount @64. b2 65,536 bytes. b3 48,960 bytes with row-major transform @0, invCells @48, positive/negative Y fades @56/60, start @64, end @80. No samplers. t2 stride 256, count @0 and 63 indices starting @4.

```hlsl
cbuffer cb0 : register(b0) { uint2 extent; uint count0,pad0; uint4 unused0[2043]; };
cbuffer cb1 : register(b1) { column_major float4x4 invVP; uint2 gridCount; };
cbuffer cb2 : register(b2) { uint4 cache[4096]; };
struct Grid { float4 X,Y,Z,params,start,end; };
cbuffer cb3 : register(b3) { Grid grids[510]; };
struct Tile { uint count; uint indices[63]; };
Texture2D<float> dep : register(t0);
Texture2D<float4> mat : register(t1);
StructuredBuffer<Tile> tiles : register(t2);
RWTexture2D<uint4> dst : register(u0);
static const uint nil=0xff80ffffu, pm=0x007f0000u;
float evaluate(uint id,float4 P) {
    Grid g=grids[id&65535];
    float y=dot(g.Y,P), fy=(.5-abs(y))*(y>0?g.params.z:g.params.w);
    float f;
    if(g.end.x<0) f=saturate(min(fy,(-g.end.x-length(P.xz-g.end.zw))*g.end.y));
    else {
        float2 xz=float2(dot(g.X,P),dot(g.Z,P));
        float4 t=(xz.xxyy-min(max(xz.xxyy,g.start.yyww),g.start.xxzz))*g.end;
        f=1-saturate(max(1-fy,max(max(t.x,t.y),max(t.z,t.w))));
    }
    return f*f*(3-2*f);
}
uint4 packProbe(uint4 ids,float4 w) {
    float4 q=w*w;
    float A=((ids.x&pm)==(ids.y&pm))?1:0;
    float B=((ids.y&pm)==(ids.z&pm))?1:0;
    float inv=rcp(max(1,dot(q.yxz,float3(1,A,B))));
    float rem=1-dot(q.xyz,float3(1,A,A*B));
    float3 a=float3(A,1,B)*inv+float3(0,1-A,1-B)*rem;
    float3 b=float3(1,rem*inv,rem*((1-A)*(1-B)*(1-w.y*w.y)+B*inv));
    q.xyz*=b+A*(a-b);
    if(q.z<asfloat(0x3aab5601u)) ids.zw=0xffffffffu;
    if(q.y<asfloat(0x3aab5601u)) ids.yzw=0xffffffffu;
    return ((ids&255u)<<8) | (uint4)min(255.0,q*255+asfloat(0x3f2aaaabu));
}
[numthreads(8,8,1)]
void main(uint3 tid:SV_DispatchThreadID) {
    uint2 p=tid.xy;
    if(any(p>=extent)) return;
    uint tile=(p.y>>6)*gridCount.x+(p.x>>6);
    uint4 list=cache[tile];
    if(list.x==0xffffffffu) { dst[p]=0xff00u; return; }
    float z=dep.Load(int3(p,0));
#if SKY_UNUSED
    if(z==1) { dst[p]=0xff00u; return; }
#endif
    float2 xy=(2*float2(p)+1)*rcp(float2(extent))-1;
    float4 P=mul(invVP,float4(xy.x,-xy.y,z,1));
    P=float4(P.xyz/P.w,1);
    bool allowed=mat.Load(int3(p,0)).w>.5;
    [branch] if(list.y==0xffffffffu) {
        float v=0;
        if((list.x&0x80000000u)==0 || allowed) v=evaluate(list.x,P);
        uint word=v>asfloat(0x3d141744u)?
            (((list.x&255u)<<8)|(uint)min(255.0,v*v*255+asfloat(0x3f2aaaabu))):0xff00u;
        dst[p]=uint4(word,0xff00u,0xff00u,0xff00u); return;
    }
    uint4 ids=nil; float4 w=0; uint used=0,limit=4;
    [loop] for(uint i=0;i<limit && used<3;i++) {
        uint id;
        if(i<4) {
            id=list[i];
            if(id==0xffffffffu) break;
            if(i==3) limit=tiles[tile].count;
        } else id=tiles[tile].indices[i];
        if((id&0x80000000u)!=0 && !allowed) continue;
        float v=evaluate(id,P);
        if(!(v>asfloat(0x3d141744u))) continue;
        float score=float(id&pm)+v;
        float3 scores=float3(ids.xyz&pm)+w.xyz;
        if(score>scores.x) { ids=uint4(id,ids.xyz); w=float4(v,w.xyz); }
        else if(score>scores.y) { ids.yzw=uint3(id,ids.yz); w.yzw=float3(v,w.yz); }
        else {
            ids.w=ids.z; w.w=w.z;
            ids.z=i<4?asuint((int)(float)id):id; w.z=v;
        }
        used++;
    }
    dst[p]=packProbe(ids,w);
}
```

Key invariants (lines 145–380). The cache terminates at the first all-ones entry. Only four exhausted slots permit the tail. A fourth accepted probe is never visited. A valid candidate has positive score even when its priority is zero. Thus with at most two prior entries a third sorted insertion always fits. Stable ties follow input order. Keep the unusual unsigned→float→signed conversion for a cached candidate inserted third (204–205), especially when bit 31 is set. Verify FXC does not remove it. The original checks the tail count only after all four fail to yield three hits. To avoid a speculative t2 read split the loop at i==4 or bump limit to 5 at i==3 and check count at the start of i==4. Do not normalize by a simple sum. The masked priority bits are **unshifted** when added to the score. Only eight ID bits survive packing. Slot w stays 0xff00. A rejected low-weight ID can still have low weight bits, so preserve the original ID-only masking. Probe thresholds are SHEX D626/D1342, D1776–77, and bias D1853–56. Check exact packed words at each quantization boundary and each priority ordering. Try an early fy<=0 reject for finite inputs before the radial or box math.

## DXBC conventions and water raymarch · PS_70e2253a8c6b65e6

D is a zero-based DWORD from the first SHEX **payload** word (version at D0, length at D1), exactly the convention of dxbc_utils::PatchShexDwords. File byte address = 4 × (base + D). Bases and lengths in DWORDs are 70e2 457/1666, 1b60 262/1945, 9a9a 4050/13156, f42b 1801/2312, fa6d 862/735, 389d 920/812, 3fa4 404/3955, ae4a 567/1887. Match complete shader ID, size and original words. Reject partial matches. Re-sign using the existing helper. For splices update SHEX D1, chunk length, container length, later offsets and checksum as in dxbc_utils.h, or pad a shorter replacement with single-word NOP 0100003a. Always read source slices from the immutable original. All ranges below are half-open.

70e2 runs sample-frequency. b0 projection/inverse projection/view @0/64/128, b1 sizes @16/24, negativeFarPlane @32, edgeFadeStart @36, waterSSRParams @48 and normalSpread @64. s0 point clamp. t0 color, t1 packed normal, t2 depth, t3 linear depth, t4 uint2 stencil.y. A 2:1 stencil-width ratio selects one stencil test, otherwise four OR-addressed tests. Water class is (st&224)==32. Then decode octahedral normal, reflect, reject degenerate directions, reflected z>0.8 and negative view-up dot. Phase = 1+(x&1)+2*(y&1). First sample includes phase plus one coarse step. Loop uses mip 1, exits at reciprocal ray depth ≤1, next UV offscreen, or 0 < reciprocal scene depth minus clamped reciprocal ray depth < 3.5×abs(change in ray depth). There is **no fixed iteration cap or binary search**. Two conditional-position backsteps use the same fixed unit each time. Miss is black with alpha one.

|D|file DWORD|old hex|×1.5|×2|
|---:|---:|---|---|---|
|905|1362|40000000|40400000|40800000|
|906|1363|c0000000|c0400000|c0800000|
|908|1365|40800000|40c00000|41000000|
|1022|1479|40000000|40400000|40800000|
|1023|1480|c0000000|c0400000|c0800000|
|1089|1546|40800000|40c00000|41000000|

D899 is the initial MAD, D1014 the loop UV MAD and D1083 the loop depth MAD. Change all six together or, preferably, **only the last three** to keep the first sample and its phase unchanged. Leave D1138–1140 = 3f000000 bf000000 3f800000 and the two post-hit reads intact for baseline backsteps. A wider step then covers less of its interval in refinement. As a separate experiment scale all three backstep factors together to 3f400000 bf400000 3fc00000 for ×1.5. Neither preserves all possible thin hits. Do not scale thickness too, since the depth delta already scales. For a cap insert before D932 (8d000048) inside D931 loop: uge r5.x, r2.z, l(65) then breakc_nz r5.x. Counter starts at one and r1.w is zero on entry and every continuation. This permits 64 coarse samples. D1108 is the counter increment, never a stride knob. Test uncapped ×1.5 first.

## Forward ocean · PS_9a9ac3e109d5fc3d

31 DXBC temporaries are not a measured VGPR count. The four light list loops start at D5831/7213/8449/8975. Only the first two contain shadow fetches. Removing loop iterations drops lights. t14/s3 is the directional comparison array, t11/s1 the local atlas. Each group uses four weighted comparison reads summing to 16 before normalization. Keep the unshifted center, array slice and original compare depth. Reusing a corner with a larger weight biases the shadow. These are independent approximate variants. Numbers in code blocks are hexadecimal words, slice indices decimal.

* Directional. Keep D4740 mov_sat. Replace [4745,5030) with a copy of original [4915,4928) followed by the seven words below. This samples r10.xywx with r10.z into r8.z at the center and writes r3.w=16*r8.z. Both D5030 and D5053 consume the unnormalized value. Keep both. The old comparison starts are 4915,4940,4974,5008, all 8d000047.

```
07000038 00100082 00000003 0010002a 00000008 00004001 41800000
```

* Local A. Replace [6459,6744) with the following MOV and comparison. r11.z is already zero at line 1527. The original unshifted atlas UV is r18.zw. Read r10.y before writing it. Old samples at 6637/6657/6686/6715 start with 8d000047. This replaces the normalization too.

```
05000036 00100032 0000000b 00100ae6 00000012
8d000047 80000202 00155543 00100022 0000000a 00100246 0000000b 00107006 0000000b 00106000 00000001 0010001a 0000000a
```

* Local B. Replace [7606,7891) with the words below. r11.z is zero at line 1703. UV is r20.zw, reference r21.z, result r8.z. Retain the edge attenuation starting D7891. Old samples at 7784/7804/7833/7862 start with 8d000047.

```
05000036 00100032 0000000b 00100ae6 00000014
8d000047 80000202 00155543 00100042 00000008 00100246 0000000b 00107006 0000000b 00106000 00000001 0010002a 00000015
```

Use the original span SHA-256 values below as guards for all overwritten words, including padding. The first old words are 0c000032, 0d000032 and 0d000032 respectively. Verify device shader creation and GPU output. The comparison sampler's filtering depends on the live sampler descriptor.

**Larger opportunity shared with f42b.** D2446–2722 computes one entire wave pair. It uses t24/s7 at D2528/2555 and t25/s7 at D2582/2594. D2723 scales the *other* layer and must survive. D2731 scales this pair. Its eventual coefficient at D2777 is saturate(2*(0.5-0.01*d)) where d=-v5.z*cb5[18].y. Move D2739–2769 before D2446 using a fresh temporary for r7.xyw (r7 is live). Compute the two UVs and derivatives before branching. When weight.x is zero, assign r6.yz=0 and bypass the four reads and blend math. For nonzero weight use SampleGrad with original gradients, preserving sampler, offsets and addressing. Reapply D2723 and D2731 then restore the precomputed weights into r7.xyw and resume D2770. Alternatively for **draw-uniform proven zero weight** replace [2446,2723) with mov r6.yz, l(0) and padding. Do not apply that variant globally. The original D2446 is 08000038. Recheck live ranges around D2723. t3 at D12647–12752 is filtered 3D fog, not shadow PCF. Probe, fog and foam contributions are not proven dead. Keep them.

## Ocean G-buffer · PS_f42b54c35ba5fd5e

b0 per frame, b1 material, b2 mesh flags, b3 view, b4 ocean. s0 point clamp, s1 ripple, s2 linear wrap, s3 material sampler. t0 linear depth, t1 ripple, t2 wave normal, t3 wave blend, t4 far normal, t5 flow, t6 near normal, all Texture2D<float4>. Lines 306–352 use flow, two near and **two far** reads to create r1.xyz. The remaining **three** far reads are weighted by saturate(v1.y/cb1[19].x), where v1.y is SEM_DEPTH_PS. The weight is usually positive for positive depth and denominator. A zero-weight branch here can be worthless. Count it before implementing.

Exact finite-input splice for proven zero-weight draws: replace [556,722) with original [646,654) only and pad. D556=08000038, D564/576/654=8c000045, D646=08000038, D705=0800200e, D713=09000032, D722=07000010. The retained multiplication updates r0.xy for later waves. For a per-pixel branch use the following equivalent source fragment. The implicit samples require derivatives outside divergent control. Original samples read **xy**, promoted to (x,1,y), with no 2x-1 remap.

```hlsl
float3 farN(float2 p,float2 dx,float2 dy) {
    float2 v=farTex.SampleGrad(wrapSampler,p,dx,dy).xy;
    return normalize(float3(v.x,1,v.y));
}
// At D556, uv = r0.xy, baseN = r1.xyz, mat19 = cb1[19].
float2 p0=uv*mat19.z, p1=uv*mat19.y, p2=uv*mat19.w;
float2 x0=ddx(p0),y0=ddy(p0),x1=ddx(p1),y1=ddy(p1),x2=ddx(p2),y2=ddy(p2);
float fade=saturate(depthPS/mat19.x);
uv*=mat7.w;
[branch] if(fade!=0) {
    float3 avg=(farN(p0,x0,y0)+farN(p1,x1,y1)+farN(p2,x2,y2))/3;
    baseN=lerp(baseN,avg,fade);
}
// Resume D722, normalize baseN.
```

Prefer the four-read wave skip here too. D1436–1466 produces weights saturate(2*(float3(.5,1,-.5)+float3(-.01,-.01,.01)*(-v3.z*cb1[18].y))). Hoist to fresh temps. Only x weights the first wave pair at D1474. When x==0 skip lines 404–411,414–426 and set r2.xy=0. **Keep lines 412–413** which supply r3.x and r4.x to the next layer. Use explicit gradients for both UVs calculated at lines 401/403. D952/964/991/1003 are the four 8c000045 sample starts. The second pair contributes through y and z, which are never simultaneously zero for finite distance. Do not discard the whole normal path. The original r0.z flow factor also affects the base normal and the shader writes additional data after normal encoding.

## Vegetation · PS_fa6d9960b7d30a45 and PS_389d3ccacc0c146d

One base-color sample for grass (v5.xy D336), one base plus NRT.xy for leaves (v6.xy D386 and D666). One discard each at D387/D440. Both compute screen-space 4×4 LOD dithering and alpha cutoff before four MRT writes (o1–3.xyzw, o4.xy). No SV_Coverage output. Alpha-to-coverage state is external. Grass threshold is lerp(cb1[0].w,.9,v1.y), leaf threshold cb1[0].w*(1-clamp(v1.y/cb1[3].y,0,.999)). Dither bypass is cb3[0].w/v1.w==0 or cb4[0].w/v1.z==0 respectively. Keep the original round-to-even fade, per-axis negative-offset fallback, cutout, octahedral 12+12-bit normal packing and velocity. Avoid forcing early depth writes across discard.

The likely costs are overlapping cards, helper lanes, filtered alpha reads, discard limiting depth updates and MRT traffic. Draw time includes geometry and raster work. Measure PSInvocations, samples passed and VSInvocations per matched draw group before attributing the cost to overdraw. Diagnostic variants should keep discard and depth state. No evidence of redundant texture reads.

Replace grass [104,236) or leaves [112,244) with this equivalent expression. Input is r0.xy **after** the existing conversion and negative-coordinate fallback. Output r0.x is an integer. Both original spans start 0a00002a and end in 0700001e 00100012 00000000 0010002a 00000000 0010000a 00000000. Pair value is 2*(xBit XOR yBit)+yBit, so the 16 cases can also be packed into two constants. The same pattern applies to negative integers after masking.

```hlsl
uint dither4(uint2 p) {
    uint table=(p.y&2u)?0x5d7f91b3u:0x6e4ca280u;
    return (table>>(((p.x&3u)|((p.y&1u)<<2))*4u))&15u;
}
```

A second variant moves the dither arithmetic under a uniform LOD-disabled test when the per-draw fade parameter is zero and denominators are finite nonzero. Do not force a prepass without measuring duplicated geometry. Dropping normalization before L1 projection is algebraically tempting but can change rounded packed bits.

## Original span guards and validation

SHA-256 over little-endian SHEX payload slices, excluding the right endpoint.

```
9a9a [4745,5030) c9b2c285dc3d9f3aaa859fe2d67a933c64d4726d464040f83090cc14cc6fce1d
9a9a [6459,6744) ed66bd4e6bfcca3f2be602dfb8c28159125cafc4a34b01fe260177713f5b08a7
9a9a [7606,7891) 3beab4385f8d019ea28ef1d22927be344aff72fd2d59c9b5a016c07754af4fee
9a9a [2446,2723) c2a6ebb098ddb61e0f3d55354457f66cfa02bd4881813148a73facdc797e6f07
f42b [556,722) 8a94c2f0a0b1cca9af7facd10c7cfee170ed1440d98b0a40fe52e8e419cda236
fa6d [104,236) and 389d [112,244) b483709f4f2abc86710cfd9a584f85e81431c4b5c8c946aabfaca9bcc756afab
```

1. Compile with the existing D3DCompile path, disassemble, check resource types, signature registers and sample frequency. Fall back to the original on any mismatch. Keep one switch per candidate.
2. Replay identical inputs into scratch targets. Compare integer TAA MRT1 and both probe UAVs bit for bit, including empty tiles, high-bit IDs, priority ties, tail hits, sky, edges, hair, water, pause and cuts. Compare SSR misses and inspect the one-pixel border. Log coverage and time per variant without instrumentation in timing runs.
3. Warm shader caches. Alternate original and candidate at fixed Deck power, clocks and camera, with the same SK state. Report median and p95 GPU frame time and per-pass deltas at Galdin and Leide. Repeat pans, foliage motion, specular edges, shorelines and disocclusions over multiple jitter cycles. Inspect temporal differences alongside still-image quality. Reject visible shimmer, trails, missing hits or shadow swimming. A still PSNR cannot certify stability.

