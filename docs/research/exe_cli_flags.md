# Final Fantasy XV Windows Edition · build 6575095 · Steam Deck OLED

Local static analysis of `ffxv_s.exe`, SHA-256 `78d29c1cbce8b94bf1e0fa2b67053a24521a8c49b763d487c1da29f63dca0c8c`. Build number supplied by requester. All instruction addresses below are hexadecimal VAs at base 0x140000000. See **evidence.txt** for searchable Intel disassembly, constants and imports. The EXE was never run or changed. No Deck access. No frame times or runtime settings observed.

## What to benchmark first

|Priority|Change one variable per run|Expected signal and tradeoff|
|---|---|---|
|1 · CPU or traversal spikes|Keep the existing launch path. Compare no flags, `--numThreads 0 --numAsyncThreads 0`, then `--numThreads 5 --numAsyncThreads 2`, then `--numThreads 4 --numAsyncThreads 2`. If needed isolate with 4/3.|Both switches reach actual thread creation. With eight CPUs in the process affinity mask, auto is 4 spawned task workers plus 3 async. 5/2 removes one async worker. 4/2 also removes one main-pool worker. No direct visual change. Fewer workers can delay streaming or lengthen busy frames.|
|2 · GPU bound|Use the existing retail settings path. Compare ShadowResolution 100 to 75 if currently 100. Keep display resolution and AA unchanged.|The retail path scales a 1024 base to 768 and retains the ≥75 branch. Check foliage and moving shadows. No guarantee of proportional GPU time. If already at 50, skip.|
|3 · GPU bound, especially sky-heavy views|On a matched full-INI baseline, set `ProceduralSkySpec=-1` or use `--proceduralSkySpec -1` with no overriding key.|Two renderer arguments fall from 1536 and 512 to 1024 and 384. Check cloud edges, gradients, sky reflections and time-of-day transitions. Surface layout and cost are unknown.|
|4 · CPU/GPU shadow work|On that same baseline, test `ShadowDistanceScaling=85` against 100. Keep ShadowResolution fixed.|A separate float reaches shadow state. Fewer distant casters are plausible. Check distant shadow loss and pop-in. No final culling formula established.|
|5 · GPU or pacing controls|If necessary, compare 100 to 90 retail RenderingResolutionRatio at fixed output, or test VSync off with one external frame cap at the same target.|90% on both axes means about 19% fewer internal pixels. Expect some softness. Check pacing and tearing separately. Verify the actual internal resolution and presentation interval.|
|6 · Only when symptoms match|Test `--particleSpec -1` in heavy effects or `--textureSpec -1` under texture pressure. Test FP16BackBuffer=0 only when FP16 is active and HDR is expendable.|Particle capacities drop. Texture quality can drop a full mip. FP16 off can change HDR output. These are poor blanket defaults.|

Use the same save, camera route, power limit, refresh, FPS cap and warmed shader cache. Alternate A/B/A with several repeats. Record p50/p95/p99 frame time, frames over the target budget, GPU busy time, memory pressure and actual thread counts. Compare stills from matched frames. At 30 fps the budget is 33.33 ms. A cap can hide GPU savings. A setting that changes no active state is a failed experiment. No static evidence establishes a significant millisecond saving.

## Two configuration paths

* Startup allocates 0x1d0 at 1404d3b3e, installs the result at owner+30 at 1404d3b67, calls CLI at 1404d3b7e and the full parser at 1404d3b87. Retail settings are a separate 0x5c object at owner+28. 1404d3bbe–1404d3bd1 passes Boot+1c0 and Boot+40 to 1407a7160.
* Full parser 1404d1160 compares five bytes including the terminator against lowercase `skip` at 1404d11ac–1404d11db. Otherwise it constructs a path from a directory helper and the supplied name or `GraphicsConfig.ini` at 1404d12ab–1404d12f7. Load success at 1404d13fd–1404d1404 reaches 1404d1d45 even when sections are absent. A later platform callback can force fullscreen at 1404d1d66. The default is **beside the EXE**. 142dc3dd0 → 14ee704e4 calls GetModuleFileNameA(NULL,...), then 14034e940 → 1464912ce → 14ee6e41d–14ee6e479 takes the directory before the last slash or backslash. Use a simple filename for a matched test.
* **Retail replaces the constructed path.** 1407a71ac–1407a71c1 builds a candidate using the supplied name. 1407a723a–1407a7267 calls 1407cd360 with DL=1, joins the literal `GraphicsConfig.ini` and swaps its pointer into [rbp-38]. 1407a736e–1407a7376 loads that replacement. 14739dbf9–14739dc9a builds `%USERPROFILE%\Documents\My Games\FINAL FANTASY XV\Steam\<Steam ID>\savestorage` (game name pointer 1444bc410 → 1431c0f30). The retail file is in this directory. Proton host paths were not inspected.
* At 1404d3bd6–1404d3bf1 full success bypasses retail fallback, sync **and** setting owner+cf69. That byte gates the later retail apply call 1404d4667–1404d467e → 1407a7d30. A missing full file or `--graphicsIni skip` permits retail sync, with 1407a7a40 choosing a preset on retail failure. Retail sync overwrites both resolution pairs even after CLI overrides. A tiny custom file can therefore change many unrelated settings. Use a full matched control, including explicit display and rendering sizes, frame cap, quality, VSync and HDR values. Compare it to itself with one changed key.
* Full-parser section names are `[BasicSettings]`, `[DisplaySettings]`, `[RenderingSettings]` and `[NVIDIAGameWorksSettings]`. Use the exact spellings below. Boot+108 skips the last two at 1404d1911–1404d1918. The retail parser checks the same byte via [rsi+c8] at 1407a7384 and imports packed CLI values at 1407a7926–1407a79ce. Individual spec CLI values can be overwritten by matching full-INI keys.
* 1404d3c1b → 1404cb8f0 → 14691efb6 → 1469278e0 → 148845dbc stores Boot at application+8 and publishes the application at 144ceddd8. Getter 1473af0c0 returns that pointer. 1404d3e3f → 1404ce900 → 146928360 passes it to device initialization 146763460, resource setup 146763c00 and then calls the task setup at 14692839f. Renderer path 1404d407c → 1404cb9b0 → 14691f3b6 → 1404ce960 → 1404cedca–1404cedd5 → 140472160 → 146764348 → 1467667e0 receives the same Boot pointer in RDX, saved to RSI at 14676680e.

## BootConfig byte coverage

All offsets and bit masks are hex. Values are decimal except explicit hex. Defaults here are **constructor writes**, before user inputs. 1404d10c0 jumps to 14692b860, which calls 1488467c0 then overrides base values. 14884681f calls 148846ae0 on Boot+40. This nested initializer has obfuscated control flow. A question mark means the initial value or role was not recovered. Unknown bytes may include padding. No assumption of a zero-filled allocation. The table covers the object but does not claim all private fields are identified.

Integer keys consume 32 bits. 142dd7580 → 14eead2f0 uses the current value when missing/empty and otherwise jumps to 14ee7eb80, also reached from CLI via 142dc7090. It accumulates digits, ignores other characters, and negates for a leading minus. **Use plain integers.** Boolean reader 142dd75c0 → 14eead3c0 → 14ee7ee20 recognizes true/false case-insensitively, otherwise tests integer nonzero. Use 0/1. Floats use 142dd7610. Unless specified, no parser clamp was observed. This does not establish a safe range.

|Offset|Storage and initial value|Meaning, write VA and later use|
|---|---|---|
|000–007|pointer 1431c0ea8|vtable at 14692b883|
|008–00b|int 30|Basic MaxFramerate 1404d1704. Getter 1404d2ba0 via vtable+8, compared at 1407a8103. No verified arbitrary-FPS guarantee.|
|00c–00f|zero|Upper half of qword at 1488467e5. Role unknown.|
|010–014|bytes 0,0,1,0,0|Basic FixedFrameRate true writes word 0x0100 at +12, thus +12=0 and +13=1 at 1404d177e. False leaves it alone. Later timing effect unresolved.|
|015–017|?|Unknown|
|018–01f|two dwords 0x3f800000, 0x411ce80a|Float-like constants at 1488467f8/1488467ff. Role unknown.|
|020–024|bytes 0,1,0,0,0|+20 checked at 1467634d9 and +23 at 1404cec3e. +22 cleared at 14692b8c2.|
|025–027|?|Unknown|
|028–02f|qword 0|14884680e|
|030–03f|subobject ?|Initialized at 148846816. Accessors at 1404d3d22–1404d3d63.|
|040–04f|string-like ?|CLI initializes from process argv[0] at 1404d1ff1. Also start of nested settings block.|
|050–05f|string|Base NoName replaced by FINAL FANTASY XV at 14692b89f–14692b8b3.|
|060–06f|string-like ?|CLI fallback swap if null at 1404d28bf–1404d295a.|
|070–0af|four apparent 16-byte slots ?|Pointers +70/+80/+90/+a0 tested at 14691f333–14691f358 and 146763707–146763722.|
|0b0–0ff|?|+b0 pointer checked at 1404d28a0. Rest unresolved.|
|100–108|flags|Detailed below.|
|109–10f|?|Unknown|
|110–11f|string-like|Empty assignment at 148846920–148846936.|
|120/124|int W/H 1920/1080|Basic DisplayResolutionWH at 1404d149e/1404d14f5, Auto clears pair at 1404d154d. DisplayResolution height at 1404d1582/1404d1594. Used at 14676369b/1467636a1.|
|128|dword ?|CLI display lock 1, checked 1404d1426.|
|12c|int ?|Display DisplayScalingMode 1404d1890. 146763820–146763837 accepts 0 or 1, otherwise leaves window+1e4 alone.|
|130/134|int W/H 1920/1080|Basic RenderingResolutionWH 1404d1612/1404d1669 or RenderingResolution height 1404d16d5/1404d16e7. Copied to three renderer size pairs at 146766a08–146766a28.|
|138|dword ?|CLI rendering lock 1, checked 1404d159a.|
|13c|int 0|Rendering TextureAnisotropicFilter 1404d1995 → 146766894. Retail apply 1407a82f8–1407a830f clamps 0–15.|
|140|int ?|LightingQuality 1404d19b5 → 146766c52. Thresholds 1,2,3.|
|144|int ?|AmbientOcclusion 1404d19d5 → 146766cb6. Thresholds 1,2.|
|148|int 100|ModelLODScaling 1404d1a45 → 146766aaa–146766afe. Non-100 goes through ×0.01. One copy caps at 1.0, another does not.|
|14c|int 100|ShadowResolution 1404d19f5 → 1467668a0. See shadow details.|
|150|float 1.0|ShadowDistanceScaling 1404d1a23. INI integer percent, missing uses 100.|
|154|int 2|ScreenFilterDetail 1404d1a65 → 1467668bc. Retail compares 1 and 3 at 1407a8958–1407a8971.|
|158|int ?|Antialias 1404d1a85 → 146766b17, branches 0,1,2,>2. Retail ≥4 can revert to 2 and ratio 100 at 1407a82ab–1407a82de.|
|15c/160|float ?/?|Display HDRGammaScale/HDRLuminanceScale 1404d18e6/1404d1909 → 14676363c/14676364c. Retail +14 is integer converted to float for +160 at 14692ba75.|
|164/168/16c|dwords 256,0x13a4c9,0|148846872, 14692b8b8, 1488468ea. +164 read at 14676372c.|
|170/174|32-bit ?/?|--numThreads/--numAsyncThreads 1404d2141/1404d218b → 146256507/146256527. Zero means automatic.|
|178–17b|dword 0|1488468f0|
|17c–19f|?|Unknown|
|1a0–1a3|dword 0|14884693b|
|1a4|byte 0|HighSpecAsset 1404d1955 → 14676361f, 14676692f, 1404d4af1.|
|1a5–1a7|?|Unknown|
|1a8/1ac|signed ints 0/0|TextureSpec/ParticleSpec 1404d1ada/1404d1afa or --textureSpec/--particleSpec 1404d2710/1404d275a. See below.|
|1b0/1b4|signed ints 0/0|HeightFieldSpec/ProceduralSkySpec 1404d1b1a/1404d1b3a or --heightFieldSpec/--proceduralSkySpec 1404d27aa/1404d27fa.|
|1b8|int 600|TextureStreamingMemory 1404d1975 → 1404d4abe. MiB.|
|1bc|byte 0|DisabledLightProbe 1404d1b5b or --disabledLightProbe sets 1 at 1404d2832.|
|1bd–1bf|?|Unknown|
|1c0–1cf|string|Pointer null, +1c8 zero, +1cc low 26 bits cleared at 14692b888–14692b895. Low 24 bits are length. --graphicsIni NAME 1404d2216–1404d2220, read 1404d1194 and 1404d3bc6.|

### Flags and CLI

The constructor writes word 0xf018 at +104 at 1488468e1. Thus +104 starts at 0x18 and +105 at 0xf0. 14692b8cd–14692b8db sets AfterMath, hardware fullscreen and VSync. The numbers after the dot are **masks**.

|Offset.mask|Initial|Input and consumer|
|---|---|---|
|100.01–20|bits 0–5 clear|14884687d and 14692b8c6. Bits 6–7 unknown. --borderless ORs .10 at 1404d20f6, read 1467635af and 146763794. Display FullScreenModeOnStartup .20 at 1404d1806 → 1404d3e86, 1467637a3.|
|101|?| -f sets this byte to 1, clears 100.01 and sets 100.20 at 1404d20b2–1404d20c4. Blocks INI fullscreen at 1404d17ce.|
|102.01|1|Display HardwareFullScreenMode 1404d17c8 → inverted in device setup 14676359a.|
|102.40|0|--loop_mode at 1404d21c2 → tested at 146930414. Other +102 bits start clear. CLI clears .02 at 1404d28b8.|
|103.40|1|Display VSync 1404d18c5 → 1467636f8, passed at 14676376c and 146763802.|
|103.80|0|Basic ShowFPS 1404d1730 → 146766e19–146766e24. Remaining +103 bits start clear.|
|104.01|0|Basic ShowConfig 1404d175e → 146766e29–146766e32.|
|104.04|0|Display HighPrecisionRenderTarget 1404d183b → 146766a2c.|
|104.08|1|Display FP16BackBuffer 1404d1870 → 1467635dd.|
|104.10|1|Unnamed. Task setup tests at 146256563. +104.02 starts clear.|
|104.20 / .40 / .80|0/0/0|GameWorks NvidiaHairWorks, NvidiaVXAO, NvidiaHBAO at 1404d1bac, 1404d1be1, 1404d1c10. First two copied at 14676695c–146766970. No separate HBAO consumer confirmed. AmbientOcclusion is independently live.|
|105.01 / .02|0/0|GameWorks NvidiaTurf and NvidiaShadowLibs 1404d1c3e and 1404d1c71 → 146766976–14676698d.|
|105.04|0|GameWorks NvidiaFlow 1404d1ca6 → 14cd6e75b–14cd6e7e0 loads owner+30, shifts by 2 on the +148 selector, returns a boolean-like value. No direct link to the simulation loop proved.|
|105.08|0|Rendering TerrainTesselation 1404d1aba → 1467669b3–1467669bf.|
|105.10|1|--noNvidiaAfterMath clears at 1404d2862. 146763663–146763669 copies to device descriptor+33. No subsequent Aftermath call confirmed.|
|105.20|1|GameWorks NvidiaAnsel 1404d1cdb → 146763672–146763678 descriptor+32 → device+38a.|
|105.40|1|GameWorks NvidiaHighlights 1404d1d10. No proven gate from this bit to GFE initialization.|
|105.80|1|GameWorks NvidiaSLI 1404d1d3f → 14676367e–146763681 descriptor+34 → 14ed88e36–14ed88e42. No proof of multi-GPU execution.|
|106|0xc4|148846912–148846959. Packed MotionBlur .80 at 1404d2432, read 146766c18 and 1407a7959. .40 read 14676362c.|
|107 / 108|bit 0 clear, others ? / ?|148846960. Packed CLI sets +108 to 1 at 1404d24a0. See precedence above.|

The full parser recognizes lowercase `x` in WH pairs at 1404d1464 and 1404d15d8. Only DisplayResolutionWH has the observed case-insensitive Auto path. Scalar heights derive width by truncating height × 16/9. `--displayResolution W H` and `--renderingResolution W H` set pair and lock (1404d25c6–1404d2626, 1404d26b6–1404d26c2). A single value is a height when the next argument is absent or parses nonpositive. `--720p` and `--2160p` lock both to 1280×720 or 3840×2160 at 1404d24f2 and 1404d255a. `--locale=` is skipped by this loop at 1404d2047. `--ui_lang` forwards the next argument to 140d8d040 at 1404d2080.

`--graphicsSettings` consumes a positional string at 1404d2295–1404d24ba. Index 0 must be ASCII 0. Indices 1–15 are high assets, LOD [75,100,200], memory [0,300,1000,4000], AF [0,4,8,8], tessellation, lighting, shadow [50,100,200,400], AO, AA, motion blur, filter, hair, VXAO, turf, ShadowLibs. Optional index 16 nonzero forces AA=4. Brackets are zero-based tables, with out-of-range indices skipping that write. Other scalar digits are used directly. Boolean slots compare against ASCII 0. Tables at 1431c1440 and 1431c1450. Avoid for one-setting experiments.

### Retail sync is selective

The separate retail constructor 147315000 sets 1920×1080, 120 FPS, fullscreen/hardware fullscreen/VSync on, HDR luminance 600, ratio 100, LOD 100, streaming 300, AF 4, lighting 1, shadow 100, AO 1, AA 2, motion blur on, filter 1 and the four retail GameWorks switches off. Presets or loaded settings can replace these. The full parser and retail defaults differ.

1404d1de0 → 14692b990 calls 1473150a0 to get owner+28. Retail offsets → Boot offsets follow in hex.

* 14692b9a0–14692ba22 copies +0/+4 to +120/+124, caps height at floor(9W/16), sets +128/+138 to 1 and derives +130/+134 by integer percentage. Thus 1280×800 becomes 1280×720 at this stage. Retail +20 ratio gets an unsigned 25–400 bound here. Retail file reader 1407a7887–1407a7898 accepts 50–200, otherwise substitutes 100. Full parser does not consume RenderingResolutionRatio.
* 14692ba28–14692ba7e maps c→8, 10→100.20, 54→102.01, 11→103.40, 14→160 and sets +101 to 1.
* 14692ba86–14692bad4 maps 24≥1→1a4, 28→148, 2c→1b8, 30→13c, 38→140, 3c→14c, 44→158, 4c→154. 14692bada–14692bb34 maps bytes 50–53 to 104.20, 104.40, 105.01, 105.02. No direct sync of AO, motion blur, tessellation or ShowFPS. Later retail apply reads them at 1407a87a5, 1407a8969, 1407a843d and 1407a8d9a.

## Thread sizing and limits

14ee96b50 reads cached 14515be14. On a miss 14ee96b6f/14ee96b82 call GetCurrentProcess and GetProcessAffinityMask. 14ee96ba0–14ee96bca counts two bits per iteration for 32 iterations, minimum one. No physical-core or SMT distinction. 1462564f3–14625653b computes these values for nonnegative inputs, with N the process affinity population.

```
autoTasks = N if N <= 3 else 3 + floor((N - 3) / 2)
tasks     = clamp(numThreads      or autoTasks, 3, 24)
async     = clamp(numAsyncThreads or 3,         2,  8)
```

14ee3cf43–14ee3cf79 uses unsigned comparisons. A negative thread override selects the high bound, and async 1 becomes 2. Explicit 0/0 is the reproducible automatic case. No-flags values are conditional on the opaque initializer leaving both fields zero.

* 14ee3d005 stores tasks at pool+18. 14ee3d030–14ee3d06b initializes every 0x70-byte slot and skips thread creation for slot zero. 14ee3d085 sets the caller's TLS index to zero. 14ee69d30 names workers LuminousTask%d. 14ee69d8e calls the common starter.
* 14ee3d115 stores async at pool+1c. 14ee3d120–14ee3d14a starts all 0x58-byte slots via 14ee6a970. 14ee6a991 references LuminousAsyncTask%d. 14ee6a9f4 calls the same starter. 14ee35a51 calls _beginthreadex. The names are format strings. Exact visible thread labels under Proton were not checked.
* 14ee84fd4/14ee84fdb default ideal CPU to −1 and affinity mask to zero. These bypass the optional placement calls at 14ee35ad6/14ee35ae9 on this path. Additional rendering, driver, audio, video and other pools can still run. Async task workers are not proven dedicated file I/O threads. GetSystemInfo at 14d4f187e feeds the separate 1–4 BinkStartAsyncThread loop at 14d4f18bd. No plain ASCII or UTF-16LE GetLogicalProcessorInformation name found.

## Rendering evidence and limits

* **Precision.** 14e9671be sets renderer descriptor[0] to 0x4d. HighPrecisionRenderTarget true forces 7 at 146766a2c–146766a3f. False preserves the baseline. These are internal codes. No proven format mapping or reason to expect a gain from repeating 0.
* **FP16.** 1467635dd–146763602 extracts the bit and clears it if a version check fails (14eeac8f0 passes 6,2,0). Device initialization 14ed7c25e → 142d60543 → 14ed88bbd copies descriptor+45 to device+39d. 142d831f9–142d832bf requests three buffers and chooses DXGI format 10 (RGBA16F) if set, 24 (RGB10A2) otherwise. 142d832d2–142d83344 checks the output via 142d82700 → 14edb7730 → 14edbac50. The output color-space comparison at 14edbac93 is against 12 (PQ/Rec.2020). Failure can recreate in 24, then 28 (RGBA8), clearing the bit at 142d83312 or 142d8335e. Requested FP16 storage is twice the bytes per pixel of 24. No evidence it doubles total GPU work.
* **Shadows.** 1404d19fb–1404d1a23 reads integer 100 by default, multiplies by float 0.01 at 14308452c. 1467668ac copies to descriptor+74. 14e8cffd8–14e8cffe1 passes descriptor to 14eb2b680. 14eb2b6b7 loads +74 into XMM1 and 14ec99ff0 stores the float at shadow subobject+160. The last use in visibility calculations is unresolved. Separately, 14eb2b720–14eb2b740 computes base × ShadowResolution / 100 from descriptor+58 and +70. Base 1024 at 14e96720f. Retail apply bounds the percentage to 50–400 and tests ≥75 at 1407a8668–1407a86ab.
* **Sky.** 14e967252 and 14e96725c initialize descriptor+88/+8c to 0x600/0x200. 1467668f9–14676690c substitutes 0x400/0x180 for negative spec only. 14e8d0131/14e8d0169 pass them to separate constructors 14eaef290 and 14eb82c90. Do not interpret this pair as a single verified texture area.
* **Particles.** 14681673d–14681678f selects (0x200000,0x800,0xc00) for negative and twice those values otherwise. 14681684b–1468168a7 supplies a second block whose first value is 0x1800000, 0x2000000 or 0x20000000 for negative, zero or positive. Positive also increases the other three values. These look like capacities. No direct timing or particle-count equivalence.
* **Height field.** 1404d48c0 → 1405024d0 → 1469c631d captures the spec. At 1469c645f–1469c646f a negative value forces 144f03c30 to 1, otherwise the previous value remains. 1469ec1c7–1469ec1df computes 1024 >> value. The shift of one gives 512. Renderer also passes descriptor+84 to 142c34ee0 at 14e8d033e. Possible terrain detail loss.
* **Texture.** 146763c1c → 1484c88e0 stores spec at 144ce9160. 140c6f0d8–140c6f104 increments a base mip skip when negative and size ≥0x10000. 142d69d70 → 14ed93d40 → 142d69960 handles BTEX/SEDB. 142d69a84–142d69b0e excludes some flags, formats and non-power-of-two dimensions. It bounds skip by mip count minus one and minimum dimension 4, then shifts both dimensions and subtracts mip levels. This can visibly blur eligible assets.
* **Streaming.** 1404d4abe–1404d4b0b splits budgets ≥800 into floor(7M/8) and floor(M/8). 140485daf and 140485dbe shift MiB by 20. Later retail apply 1407a8192–1407a81da clamps to 0–8192 MiB and subtracts the secondary budget from the total. 600→600+0, 1000→875+125. Increasing memory can reduce churn or increase memory pressure. Avoid negative inputs.
* **Probes.** 14148792a–14148793c and 149efdeed–149efdef8 branch around substantial initialization on +1bc. This supports a real feature bypass. The visual result is unmeasured. Keep enabled for quality.

## Peripheral SDKs and presentation

|Path|Observed behavior and recommendation|
|---|---|
|GFE Highlights|Startup 1404d4b69–1404d4b71 calls 1403509d0 → 146498980. Null-handle guard 1464989b2 then NVGSDK_Create at 146498ab2 and settings query at 146498b3f. Screenshot/video submits 140350ee6/140350f95. No +105.40 gate found on this startup path. No frame-rate poll established.|
|Ansel|Device+38a tested at 142d60d53, 14ed74c25, 14ed7514f and 14ed75cbd. 142d86b40 checks initialization, loads AnselSDK64.dll at 142d86b74 and checks NvCamera64.dll. NvidiaAnsel=0 can skip these attempts. No steady-state gain proved.|
|Tobii|Vtable 143104548 points to 140344030 and 1403440a0. The load result at +8 gates Start and update. Null exits at 1403440cf → 140344749. With a handle, SetWindow at 1403440e8, Update at 14034410a **before** IsConnected at 140344114. More gaze work at 140344327 and 140344356. This is the strongest peripheral profiling lead if the DLL loads without hardware. Dispatch frequency is unknown. No BootConfig switch found.|
|LED integrations|CTLEDMgr.dll and CTIntrfu.dll at 140d8f295/140d8f29c. LightFX.dll at 140d90c9e, load 140d90cad. RzChromaSDK64.dll load 140d977e7, resolves effects, SetEffect and QueryDevice through 140d9790c. No demonstrated per-frame calls or supported disable key here.|
|NvFlow|Context call 14ebcc7fc → 142e29884 and GridUpdate 14ebd4496 → 142e297be. A grid update site does not prove active simulation on Deck. Boot defaults off.|
|Steam|14ee9a155–14ee9a1b7 registers 142df0ea0 → SteamAPI_RunCallbacks once on the first initialization path. Invocation cadence and cost unresolved. Keep callbacks intact.|
|D3D11 / DXGI|142d60613 and 142d60663 are initial device creation and retry. 142d83770 loads sync interval from +20c, tests swap-chain readiness with flags 1 at 142d837ab, then presents with flags 0 at 142d83900 between critical-section calls 142d838db and 142d8390c. 14ed78f47–14ed78f58 chooses the configured interval or zero. Retail VSync compares against +20c at 1407a7e43.|
|Conditional GPU wait|142d837eb–142d837ff requires device+214528 zero and +368 nonzero. 142d83877–142d838b3 polls a query via context vtable+e8, sleeping 1 ms per retry for up to 1000 retries while status is 1. **Device+368 comes from descriptor+10, zero at 14ed7bf1d and copied at 14ed88b9e.** No startup enable found. Do not attribute stalls to this loop without observing execution.|

No verified always-on SDK bottleneck, hidden debug speed mode, or reason to deploy a shim. The best low-risk tests are thread count changes, existing shadow settings and matched sky tests. No patch, injection, DLL replacement, config write or runtime experiment was performed.
