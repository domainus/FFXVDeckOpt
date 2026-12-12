#pragma once
#include <cstdint>
#include <cstring>
#include <vector>

namespace dxbc_utils {

// Microsoft DXBC modified-MD5 checksum (offsets 4..19 cover bytes 20..end)
static void ComputeDxbcMd5(const uint8_t* data, uint32_t len, uint8_t out16[16]) {
    static const uint32_t K[64] = {
        0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,
        0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
        0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
        0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
        0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
        0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
        0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,
        0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391
    };
    static const uint32_t S[64] = {
        7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
        5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
        4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
        6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21
    };

    uint32_t a0 = 0x67452301, b0 = 0xefcdab89, c0 = 0x98badcfe, d0 = 0x10325476;
    auto block = [&](const uint32_t M[16]) {
        uint32_t A = a0, B = b0, C = c0, D = d0;
        for (uint32_t i = 0; i < 64; ++i) {
            uint32_t F, g;
            if (i < 16)      { F = (B & C) | ((~B) & D); g = i; }
            else if (i < 32) { F = (D & B) | ((~D) & C); g = (5 * i + 1) & 15; }
            else if (i < 48) { F = B ^ C ^ D;            g = (3 * i + 5) & 15; }
            else             { F = C ^ (B | (~D));       g = (7 * i) & 15; }
            F += A + K[i] + M[g];
            A = D; D = C; C = B;
            B += (F << S[i]) | (F >> (32 - S[i]));
        }
        a0 += A; b0 += B; c0 += C; d0 += D;
    };

    uint32_t fullBlocks = len / 64;
    for (uint32_t i = 0; i < fullBlocks; ++i) {
        uint32_t M[16];
        memcpy(M, data + i * 64, 64);
        block(M);
    }

    uint32_t rem = len % 64;
    uint32_t M[16] = {};
    uint8_t* Mb = (uint8_t*)M;
    if (rem >= 56) {
        memcpy(Mb, data + fullBlocks * 64, rem);
        Mb[rem] = 0x80;
        block(M);
        memset(M, 0, sizeof(M));
        M[0]  = len * 8u;
        M[15] = (len >> 29) | (len << 1) | 1u;
    } else {
        M[0] = len * 8u;
        memcpy(Mb + 4, data + fullBlocks * 64, rem);
        Mb[4 + rem] = 0x80;
        M[15] = (len >> 29) | (len << 1) | 1u;
    }
    block(M);

    memcpy(out16 + 0,  &a0, 4);
    memcpy(out16 + 4,  &b0, 4);
    memcpy(out16 + 8,  &c0, 4);
    memcpy(out16 + 12, &d0, 4);
}

static inline uint32_t FloatToU32(float f) {
    uint32_t u = 0;
    memcpy(&u, &f, 4);
    return u;
}

// In-place patch of verified DWORD indices in SHEX/SHDR chunk + re-sign DXBC MD5.
struct DwordPatch {
    uint32_t dwIndex;
    uint32_t expectedOld;
    uint32_t newValue;
};

static bool PatchShexDwords(const void* bc, size_t len, const DwordPatch* patches, size_t nPatches, std::vector<uint8_t>& out) {
    if (!bc || len < 36 || !patches || nPatches == 0) return false;
    const uint8_t* src = (const uint8_t*)bc;
    if (memcmp(src, "DXBC", 4) != 0) return false;

    uint32_t numChunks = 0;
    memcpy(&numChunks, src + 28, 4);
    if (numChunks == 0 || numChunks > 32 || 32 + numChunks * 4 > len) return false;

    uint32_t shexOff = 0, shexBytes = 0;
    bool found = false;
    for (uint32_t i = 0; i < numChunks; ++i) {
        uint32_t off = 0;
        memcpy(&off, src + 32 + i * 4, 4);
        if (off + 8 <= len && (memcmp(src + off, "SHEX", 4) == 0 || memcmp(src + off, "SHDR", 4) == 0)) {
            memcpy(&shexBytes, src + off + 4, 4);
            shexOff = off;
            found = true;
            break;
        }
    }
    if (!found || shexOff + 8 + shexBytes > len || (shexBytes & 3) != 0) return false;
    uint32_t numDw = shexBytes / 4;

    // Verify all expected values before touching anything
    for (size_t i = 0; i < nPatches; ++i) {
        if (patches[i].dwIndex >= numDw) return false;
        uint32_t cur = 0;
        memcpy(&cur, src + shexOff + 8 + patches[i].dwIndex * 4, 4);
        if (cur != patches[i].expectedOld) return false;
    }

    out.assign(src, src + len);
    for (size_t i = 0; i < nPatches; ++i) {
        memcpy(out.data() + shexOff + 8 + patches[i].dwIndex * 4, &patches[i].newValue, 4);
    }

    uint8_t md5[16];
    ComputeDxbcMd5(out.data() + 20, (uint32_t)(out.size() - 20), md5);
    memcpy(out.data() + 4, md5, 16);
    return true;
}

// Patch PS_a63544fc32285a78 (Half-res Temporal SAO):
//   1) Change loop step at D1440 from 1 -> 2 (halves spiral depth samples)
//   2) Insert `add r0.z, r0.z, r0.z` right at D1457 (after `mul r0.z, r5.x, cb0[12].x`)
//      so normalization matches N/2 samples exactly without affecting r0.xy or spiral radius!
static bool PatchSaoHalfSamplesDXBC(const void* bc, size_t len, std::vector<uint8_t>& out) {
    if (!bc || len < 36) return false;
    const uint8_t* src = (const uint8_t*)bc;
    if (memcmp(src, "DXBC", 4) != 0) return false;

    uint32_t numChunks = 0;
    memcpy(&numChunks, src + 28, 4);
    if (numChunks == 0 || numChunks > 32 || 32 + numChunks * 4 > len) return false;

    std::vector<uint32_t> offs(numChunks);
    memcpy(offs.data(), src + 32, numChunks * 4);

    int shexIdx = -1;
    for (uint32_t i = 0; i < numChunks; ++i) {
        if (offs[i] + 8 <= len && (memcmp(src + offs[i], "SHEX", 4) == 0 || memcmp(src + offs[i], "SHDR", 4) == 0)) {
            shexIdx = (int)i;
            break;
        }
    }
    if (shexIdx < 0) return false;

    uint32_t shexOff = offs[shexIdx];
    uint32_t shexBytes = 0;
    memcpy(&shexBytes, src + shexOff + 4, 4);
    if (shexOff + 8 + shexBytes > len || (shexBytes & 3) != 0) return false;
    uint32_t numDw = shexBytes / 4;
    if (numDw < 1460) return false;

    std::vector<uint32_t> dw(numDw);
    memcpy(dw.data(), src + shexOff + 8, shexBytes);

    // Strict verification of exact target instructions before patching
    if (dw[1434] != 0x0700001eu || dw[1440] != 1u || dw[1441] != 0x01000016u ||
        dw[1449] != 0x08000038u || dw[1457] != 0x0a000032u) {
        return false;
    }

    dw[1440] = 2u; // iadd r6.x, r6.x, l(2)
    // Insert `add r0.z, r0.z, r0.z` right at D1457
    const uint32_t addIns[7] = {
        0x07000000u, // op=0x00 (D3D10_SB_OPCODE_ADD), len=7
        0x00100042u, 0u, // dst r0.z (mask=4)
        0x0010002au, 0u, // src0 r0.z (select1=2)
        0x0010002au, 0u  // src1 r0.z (select1=2)
    };
    dw.insert(dw.begin() + 1457, addIns, addIns + 7);
    dw[1] = (uint32_t)dw.size();

    // Rebuild DXBC container with updated SHEX chunk size & subsequent chunk offsets
    const uint32_t deltaBytes = 7 * 4;
    out.clear();
    out.reserve(len + deltaBytes);
    // Copy header + chunk offset table
    out.insert(out.end(), src, src + shexOff + 8);
    // Write new SHEX chunk payload
    const uint8_t* newPayload = (const uint8_t*)dw.data();
    out.insert(out.end(), newPayload, newPayload + dw.size() * 4);
    // Copy everything after old SHEX chunk
    out.insert(out.end(), src + shexOff + 8 + shexBytes, src + len);

    // Update total file size (offset 24)
    uint32_t newTotal = (uint32_t)out.size();
    memcpy(out.data() + 24, &newTotal, 4);
    // Update SHEX chunk byte length
    uint32_t newShexBytes = shexBytes + deltaBytes;
    memcpy(out.data() + shexOff + 4, &newShexBytes, 4);
    // Shift offsets of any chunks located after SHEX
    for (uint32_t i = 0; i < numChunks; ++i) {
        if (offs[i] > shexOff) {
            uint32_t no = offs[i] + deltaBytes;
            memcpy(out.data() + 32 + i * 4, &no, 4);
        }
    }
    // Re-sign DXBC modified MD5
    uint8_t md5[16];
    ComputeDxbcMd5(out.data() + 20, newTotal - 20, md5);
    memcpy(out.data() + 4, md5, 16);
    return true;
}

// Helper: locate SHEX/SHDR payload DWORD vector & rebuild container after arbitrary DWORD vector edit
static bool ExtractShex(const void* bc, size_t len, uint32_t& shexOff, uint32_t& shexBytes,
                        uint32_t& numChunks, std::vector<uint32_t>& offs, std::vector<uint32_t>& dw) {
    if (!bc || len < 36) return false;
    const uint8_t* src = (const uint8_t*)bc;
    if (memcmp(src, "DXBC", 4) != 0) return false;
    memcpy(&numChunks, src + 28, 4);
    if (numChunks == 0 || numChunks > 32 || 32 + numChunks * 4 > len) return false;
    offs.resize(numChunks);
    memcpy(offs.data(), src + 32, numChunks * 4);
    for (uint32_t i = 0; i < numChunks; ++i) {
        if (offs[i] + 8 <= len && (memcmp(src + offs[i], "SHEX", 4) == 0 || memcmp(src + offs[i], "SHDR", 4) == 0)) {
            shexOff = offs[i];
            memcpy(&shexBytes, src + shexOff + 4, 4);
            if (shexOff + 8 + shexBytes > len || (shexBytes & 3) != 0) return false;
            dw.resize(shexBytes / 4);
            memcpy(dw.data(), src + shexOff + 8, shexBytes);
            return true;
        }
    }
    return false;
}

static void RebuildShex(const void* bc, size_t len, uint32_t shexOff, uint32_t oldShexBytes,
                        uint32_t numChunks, const std::vector<uint32_t>& offs,
                        std::vector<uint32_t>& newDw, std::vector<uint8_t>& out) {
    const uint8_t* src = (const uint8_t*)bc;
    newDw[1] = (uint32_t)newDw.size();
    uint32_t newShexBytes = (uint32_t)(newDw.size() * 4);
    int32_t delta = (int32_t)newShexBytes - (int32_t)oldShexBytes;

    out.clear();
    out.reserve((size_t)((int64_t)len + delta));
    out.insert(out.end(), src, src + shexOff + 8);
    const uint8_t* pay = (const uint8_t*)newDw.data();
    out.insert(out.end(), pay, pay + newShexBytes);
    out.insert(out.end(), src + shexOff + 8 + oldShexBytes, src + len);

    uint32_t newTotal = (uint32_t)out.size();
    memcpy(out.data() + 24, &newTotal, 4);
    memcpy(out.data() + shexOff + 4, &newShexBytes, 4);
    for (uint32_t i = 0; i < numChunks; ++i) {
        if (offs[i] > shexOff) {
            uint32_t no = (uint32_t)((int32_t)offs[i] + delta);
            memcpy(out.data() + 32 + i * 4, &no, 4);
        }
    }
    uint8_t md5[16];
    ComputeDxbcMd5(out.data() + 20, newTotal - 20, md5);
    memcpy(out.data() + 4, md5, 16);
}

// Patch PS_70e2253a8c6b65e6 (Water SSR Raymarch): scale loop stride 1.5x (mode=1) or 2.0x (mode=2)
// Preserves initial sample phase and both refinement backsteps.
static bool PatchSsrStrideDXBC(const void* bc, size_t len, int mode, std::vector<uint8_t>& out) {
    DwordPatch p[3] = {
        { 1022, 0x40000000u, mode == 1 ? 0x40400000u : 0x40800000u },
        { 1023, 0xc0000000u, mode == 1 ? 0xc0400000u : 0xc0800000u },
        { 1089, 0x40800000u, mode == 1 ? 0x40c00000u : 0x41000000u }
    };
    return PatchShexDwords(bc, len, p, 3, out);
}

// Patch PS_9a9ac3e109d5fc3d (Forward Ocean Water, 1.80 ms/f):
// Replace 4-tap directional & local shadow PCF blocks with centered 1-tap hardware PCF
// (eliminates 9 shadow comparisons & ~820 DWORDs of code; padded cleanly with NOP 0x0100003a).
static bool PatchWaterShadowPcfDXBC(const void* bc, size_t len, std::vector<uint8_t>& out) {
    uint32_t shexOff = 0, shexBytes = 0, numChunks = 0;
    std::vector<uint32_t> offs, dw;
    if (!ExtractShex(bc, len, shexOff, shexBytes, numChunks, offs, dw)) return false;
    if (dw.size() != 13156) return false;
    if (dw[4745] != 0x0c000032u || dw[4915] != 0x8d000047u ||
        dw[6459] != 0x0d000032u || dw[7606] != 0x0d000032u) return false;

    const std::vector<uint32_t> orig = dw;
    auto spliceNop = [&](uint32_t start, uint32_t end, const std::vector<uint32_t>& rep) {
        if (rep.size() > (end - start)) return false;
        for (size_t i = 0; i < rep.size(); ++i) dw[start + i] = rep[i];
        for (uint32_t p = start + (uint32_t)rep.size(); p < end; ++p) dw[p] = 0x0100003au; // NOP
        return true;
    };

    // 1) Directional [4745, 5030): copy center sample [4915, 4928) + mul r3.w, r8.z, 16.0f
    std::vector<uint32_t> dirRep(orig.begin() + 4915, orig.begin() + 4928);
    const uint32_t dirMul[7] = { 0x07000038u, 0x00100082u, 3u, 0x0010002au, 8u, 0x00004001u, 0x41800000u };
    dirRep.insert(dirRep.end(), dirMul, dirMul + 7);
    if (!spliceNop(4745, 5030, dirRep)) return false;

    // 2) Local A [6459, 6744)
    const std::vector<uint32_t> locA = {
        0x05000036u, 0x00100032u, 0x0000000bu, 0x00100ae6u, 0x00000012u,
        0x8d000047u, 0x80000202u, 0x00155543u, 0x00100022u, 0x0000000au,
        0x00100246u, 0x0000000bu, 0x00107006u, 0x0000000bu, 0x00106000u,
        0x00000001u, 0x0010001au, 0x0000000au
    };
    if (!spliceNop(6459, 6744, locA)) return false;

    // 3) Local B [7606, 7891)
    const std::vector<uint32_t> locB = {
        0x05000036u, 0x00100032u, 0x0000000bu, 0x00100ae6u, 0x00000014u,
        0x8d000047u, 0x80000202u, 0x00155543u, 0x00100042u, 0x00000008u,
        0x00100246u, 0x0000000bu, 0x00107006u, 0x0000000bu, 0x00106000u,
        0x00000001u, 0x0010002au, 0x00000015u
    };
    if (!spliceNop(7606, 7891, locB)) return false;

    RebuildShex(bc, len, shexOff, shexBytes, numChunks, offs, dw, out);
    return true;
}

// Patch PS_1b60ae04e009c09f (Temporal SSR Resolve, 0.40-0.44 ms/f):
// Exact-order DXBC reorder of [311, 1023): evaluates 9-tap alpha coverage FIRST and
// early-returns (0,0,0,1) before all 40 neighbor RGB compression + 9 RGB multiply ops!
static bool PatchTemporalSsrReorderDXBC(const void* bc, size_t len, std::vector<uint8_t>& out) {
    uint32_t shexOff = 0, shexBytes = 0, numChunks = 0;
    std::vector<uint32_t> offs, dw;
    if (!ExtractShex(bc, len, shexOff, shexBytes, numChunks, offs, dw)) return false;
    if (dw.size() != 1945 || dw[311] != 0x07000036u || dw[1022] != 0x01000012u) return false;

    const std::vector<uint32_t> orig = dw;
    std::vector<uint32_t> rep;
    rep.reserve(900);
    auto appendRange = [&](uint32_t a, uint32_t b) {
        rep.insert(rep.end(), orig.begin() + a, orig.begin() + b);
    };

    // 1. Eight neighbor address + fetch blocks (no RGB compression yet)
    const uint32_t fetchRanges[8][2] = {
        {311,343}, {381,415}, {453,480}, {518,549},
        {587,613}, {651,672}, {710,723}, {761,774}
    };
    for (int i = 0; i < 8; ++i) appendRange(fetchRanges[i][0], fetchRanges[i][1]);

    // 2. Alpha-only coverage accumulation into r20.w in exact original order
    appendRange(812, 820);
    for (int j = 0; j < 8; ++j) {
        uint32_t a = 827 + 22 * j;
        uint32_t b = 842 + 22 * j;
        if (orig[b + 1] != 0x001000f2u) return false;
        appendRange(a, a + 8);
        size_t pos = rep.size();
        appendRange(b, b + 7);
        rep[pos + 1] = 0x00100082u; // write r20.w only
    }

    // 3. Original compare + if + miss return + else
    appendRange(1003, 1023);

    // 4. Inside else: deferred RGB compression blocks + original [812, 1003)
    const uint32_t rgbRanges[8][2] = {
        {343,381}, {415,453}, {480,518}, {549,587},
        {613,651}, {672,710}, {723,761}, {774,812}
    };
    for (int i = 0; i < 8; ++i) appendRange(rgbRanges[i][0], rgbRanges[i][1]);
    appendRange(812, 1003);

    // Build final SHEX DWORD vector
    std::vector<uint32_t> newDw;
    newDw.reserve(orig.size() + 200);
    newDw.insert(newDw.end(), orig.begin(), orig.begin() + 311);
    newDw.insert(newDw.end(), rep.begin(), rep.end());
    newDw.insert(newDw.end(), orig.begin() + 1023, orig.end());

    RebuildShex(bc, len, shexOff, shexBytes, numChunks, offs, newDw, out);
    return true;
}

// ============================================================================
// FFXVDeckOpt v6 Verified DXBC Patchers (from Astra 6.3 blueprint)
// All verified against DXVK 2.7.1 shader creation; ae4a M1 verified 0/1,966,080 diffs.
// ============================================================================
static bool BuildV6Char(uint64_t h, const void* bc, size_t len, unsigned mode, std::vector<uint8_t>& out) {
    using U = uint32_t;
    using V = std::vector<U>;
    U off = 0, bytes = 0, count = 0;
    V offsets, d, w;
    if (!ExtractShex(bc, len, off, bytes, count, offsets, d) || d.size() < 2 || d[1] != d.size()) return false;
    bool a = (h == 0xa6d73581576e1034ULL), c = (h == 0xcb97acfa8e7133e0ULL);
    if (!a && !c && h != 0x0f778138d2cdb427ULL) return false;
    U p = a ? 1132 : (c ? 1096 : 1074), q = p + 758;
    if ((mode != 1 && mode != 2) || d.size() != (a ? 2679u : (c ? 2642u : 2621u)) ||
        d[p] != 0x06000036u || d[q] != 0x08000038u || d[q - 9] != 0x09000032u) return false;

    auto copy = [&](U s, U e) { w.insert(w.end(), d.begin() + s, d.begin() + e); };
    auto put  = [&](std::initializer_list<U> x) { w.insert(w.end(), x); };
    auto zero = [&](U r, U mask) { put({0x05000036u, 0x00100002u | (mask << 4), r, 0x4001u, 0u}); };
    auto nz   = [&](U r, U comp) { put({0x0304001fu, 0x0010000au | (comp << 4), r}); };
    constexpr U E = 0x01000012u, F = 0x01000015u;
    auto stone = [&]() { put({0x0404001fu, 0x0020801au, 1u, 3u}); };

    if (mode == 2) {
        U s = a ? 663 : (c ? 601 : 597), t = a ? 727 : (c ? 683 : 661);
        if (d[s] != 0x08000038u || d[t] != 0x0a000032u) return false;
        copy(0, s); stone(); copy(s, t); put({E});
        if (a) put({0x05000036u, 0x00100042u, 1u, 0x0010001au, 1u});
        else   put({0x05000036u, 0x00100032u, 2u, 0x00100ae6u, 1u});
        if (c) { zero(3, 7); zero(2, 12); }
        put({F}); copy(t, p);
    } else {
        copy(0, p);
    }
    // r9.x = asuint(dirt) | asuint(blood.r) | asuint(blood.g) | asuint(blood.b)
    put({0x0900003cu, 0x00100012u, 9u, 0x0020803au, 1u, 10u, 0x0020803au, 1u, 12u,
         0x0800003cu, 0x00100012u, 9u, 0x0010000au, 9u, 0x0020800au, 1u, 13u,
         0x0800003cu, 0x00100012u, 9u, 0x0010000au, 9u, 0x0020801au, 1u, 13u});
    nz(9, 0); copy(p, q); put({E});
    zero(0, 8);
    if (c) { zero(7, 1); zero(5, 8); zero(4, 8); }
    else   { zero(4, 8); zero(3, 8); zero(a ? 2 : 3, a ? 8 : 4); }
    put({F});
    if (mode == 2) {
        U s = a ? 1973 : (c ? 1937 : 1915);
        if (d[q + 47] != 0x09000034u || d[s] != 0x08000038u || d[s + 20] != 0x09000000u) return false;
        put({0x0404001fu, 0x0020802au, 1u, 13u});
        copy(q, q + 47); put({F}); copy(q + 47, s);
        stone(); copy(s, s + 20); put({E}); zero(c ? 6 : 5, 14); put({F});
        copy(s + 20, (U)d.size());
    } else {
        copy(q, (U)d.size());
    }
    RebuildShex(bc, len, off, bytes, count, offsets, w, out);
    return true;
}

static bool BuildV6Cloud(const void* bc, size_t len, unsigned cloudPreset, std::vector<uint8_t>& out) {
    using U = uint32_t;
    using V = std::vector<U>;
    U off = 0, bytes = 0, count = 0;
    V offsets, d, w;
    if (!ExtractShex(bc, len, off, bytes, count, offsets, d) || d.size() != 3589u || d[1] != d.size()) return false;
    if (d[1965] != 0x05000036u || d[3529] != 0x09000032u ||
        cloudPreset > 2 || d[461] != 0xc2700000u || d[463] != 0x42b80000u) return false;
    if (cloudPreset) {
        d[461] = FloatToU32(cloudPreset == 1 ? -45.f : -32.f);
        d[463] = FloatToU32(cloudPreset == 1 ?  69.f :  52.f);
    }
    auto copy = [&](U s, U e) { w.insert(w.end(), d.begin() + s, d.begin() + e); };
    auto put  = [&](std::initializer_list<U> x) { w.insert(w.end(), x); };
    copy(0, 1965);
    put({0x0700003cu, 0x00100032u, 14u, 0x00100046u, 13u, 0x00100ae6u, 13u,
         0x0700003cu, 0x00100012u, 14u, 0x0010000au, 14u, 0x0010001au, 14u});
    put({0x0304001fu, 0x0010000au, 14u});
    copy(1965, 3529);
    put({0x01000015u});
    copy(3529, (U)d.size());
    RebuildShex(bc, len, off, bytes, count, offsets, w, out);
    return true;
}

static bool BuildV6Probes(const void* bc, size_t len, std::vector<uint8_t>& out) {
    using U = uint32_t;
    using V = std::vector<U>;
    U off = 0, bytes = 0, count = 0;
    V offsets, d, w;
    if (!ExtractShex(bc, len, off, bytes, count, offsets, d) || d.size() != 1887u || d[1] != d.size()) return false;
    constexpr U F = 0x01000015u;
    if (d[421] != 0x0a000031u || d[1137] != 0x0a000031u ||
        d[861] != 0x07000020u || d[903] != 0x05000036u || d[933] != F ||
        d[1513] != 0x09000037u || d[1545] != 0x09000037u || d[1554] != F) return false;
    auto copy = [&](U s, U e) { w.insert(w.end(), d.begin() + s, d.begin() + e); };
    auto put  = [&](std::initializer_list<U> x) { w.insert(w.end(), x); };
    auto nz   = [&](U r, U comp) { put({0x0304001fu, 0x0010000au | (comp << 4), r}); };

    copy(0, 421);
    put({0x07000031u, 0x00100012u, 8u, 0x4001u, 0u, 0x0010003au, 7u});
    nz(8, 0); copy(421, 861); copy(903, 933); copy(861, 868);
    put({0x03040003u, 0x0010000au, 5u, F});
    if (w.size() > 933) return false;
    w.resize(933, 0x0100003au); copy(933, 1137);
    put({0x07000031u, 0x00100082u, 8u, 0x4001u, 0u, 0x0010002au, 8u});
    nz(8, 3); copy(1137, 1345);
    nz(8, 1); copy(1345, 1513);
    for (U k : {1513u, 1522u, 1531u, 1545u}) {
        put({0x05000036u}); copy(k + 1, k + 3); copy(k + 5, k + 7);
    }
    put({F, F});
    if (w.size() > 1554) return false;
    w.resize(1554, 0x0100003au); copy(1554, (U)d.size());
    RebuildShex(bc, len, off, bytes, count, offsets, w, out);
    return true;
}

// Composable PS_9a9ac3e109d5fc3d (Forward Ocean) v6 patcher:
// flags bits: 1=v5PCF, 2=M1(foam uniform skip), 4=M2(probe zero skip),
//             8=M3(SSR full-cov probe skip, exclusive w/ M2), 16=M4(distant wave), 32=M6(1-tap fog)
static bool BuildV6Ocean(const void* bc, size_t len, unsigned flags, std::vector<uint8_t>& out) {
    using U = uint32_t;
    using V = std::vector<U>;
    U off = 0, bytes = 0, count = 0;
    V offsets, d, w;
    std::vector<uint8_t> tmp;
    const void* srcBc = bc;
    size_t srcLen = len;
    if (flags & 1u) {
        if (!PatchWaterShadowPcfDXBC(bc, len, tmp) || tmp.size() != len) return false;
        srcBc = tmp.data(); srcLen = tmp.size();
    }
    if (!ExtractShex(srcBc, srcLen, off, bytes, count, offsets, d) || d.size() != 13156u || d[1] != d.size()) return false;
    if ((flags & 4u) && (flags & 8u)) return false;

    auto copy = [&](U s, U e) { w.insert(w.end(), d.begin() + s, d.begin() + e); };
    auto put  = [&](std::initializer_list<U> x) { w.insert(w.end(), x); };
    auto zero = [&](U r, U mask) { put({0x05000036u, 0x00100002u | (mask << 4), r, 0x4001u, 0u}); };
    auto nz   = [&](U r, U comp) { put({0x0304001fu, 0x0010000au | (comp << 4), r}); };
    auto mat  = [&](U idx, U comp) { put({0x0404001fu, 0x0020800au | (comp << 4), 5u, idx}); };
    constexpr U E = 0x01000012u, F = 0x01000015u;

    U cur = 0;
    // M1: uniform foam gates [557, 1965)
    if (flags & 2u) {
        if (d[557] != 0x08000038u || d[960] != 0x0900000eu || d[1206] != 0x0900000eu ||
            d[1420] != 0x0a000000u || d[1724] != 0x0900000eu || d[1796] != 0x8c000045u ||
            d[1956] != 0x09002032u || d[1965] != 0x07000000u) return false;
        copy(cur, 557); mat(20, 1); copy(557, 904); put({E});
        copy(613, 632); put({0x05000036u, 0x001000d2u, 4u, 0x00100906u, 5u}); zero(1, 14);
        put({0x05000036u, 0x00100012u, 1u, 0x4001u, 0x3f800000u, F});
        copy(904, 960); mat(25, 0); copy(960, 1206); put({E}); zero(2, 1); put({F});
        mat(37, 0); copy(1206, 1420); copy(1706, 1715); put({F});
        mat(28, 0); copy(1420, 1706); copy(1715, 1724); put({F});
        mat(31, 0); copy(1724, 1965); put({E}); copy(1796, 1808);
        put({0x05002036u, 0x00100012u, 2u, 0x0010000au, 2u, F});
        cur = 1965;
    }
    // M4: distant wave-pair skip [2513, 2723)
    if (flags & 16u) {
        if (d[2528] != 0x8c000045u || d[2555] != 0x8c000045u || d[2723] != 0x08000038u) return false;
        copy(cur, 2513);
        auto grad = [&](U src, U dst) {
            put({0x0500000bu, 0x00100032u, dst, d[src + 6], d[src + 7],
                 0x0500000cu, 0x001000c2u, dst,
                 (src == 2528u) ? 0x00100406u : 0x00100906u, d[src + 7]});
        };
        grad(2528, 13); grad(2555, 14);
        U i = (U)w.size(); copy(2739, 2770);
        for (U j : {2u, 11u, 13u, 26u, 28u, 30u}) w[i + j] = 15u;
        nz(15, 0);
        for (U k = 2513; k < 2723;) {
            U n = (d[k] >> 24) & 127u;
            if (!n || k + n > 2723u) return false;
            if (d[k] == 0x8c000045u) {
                U g = (k == 2528u || k == 2594u) ? 13u : 14u;
                put({0x90000049u}); copy(k + 1, k + n);
                put({0x00100046u, g, 0x00100ae6u, g});
            } else copy(k, k + n);
            k += n;
        }
        put({E}); zero(6, 6); put({F});
        cur = 2723;
    }
    // M2: probe zero skip [9733, 11483)
    if (flags & 4u) {
        if (d[9733] != 0x08000039u || d[10614] != 0x8b0000a7u || d[11483] != 0x08000000u) return false;
        copy(cur, 9733);
        put({0x0900003cu, 0x00100012u, 10u, 0x0020803au, 2u, 23u, 0x0020803au, 2u, 27u,
             0x0800003cu, 0x00100012u, 10u, 0x0010000au, 10u, 0x0020803au, 2u, 31u});
        nz(10, 0); copy(9733, 11483); put({E});
        zero(4, 13); copy(10614, 10647); copy(10925, 10938); put({F});
        cur = 11483;
    }
    // M3: SSR full-coverage probe/sky skip [9733, 11585)
    if (flags & 8u) {
        if (d[9733] != 0x08000039u || d[11566] != 0x08000000u || d[11574] != 0x0b000032u ||
            d[11585] != 0x08000038u || d[10614] != 0x8b0000a7u) return false;
        copy(cur, 9733);
        U i = (U)w.size(); copy(11566, 11585); w[i + 2] = 14u; w[i + 10] = 14u; w[i + 13] = 14u;
        nz(14, 0); copy(9733, 11566); put({E}); copy(10614, 10647); zero(2, 14);
        put({F, 0x05000036u, 0x00100012u, 3u, 0x0010000au, 14u});
        cur = 11585;
    }
    // M6: 1-tap filtered 3D volumetric fog [12465, 12804)
    if (flags & 32u) {
        if (d[12465] != 0x09000000u || d[12647] != 0x8d000048u ||
            d[12762] != 0x08000031u || d[12803] != 0x3d800000u) return false;
        copy(cur, 12465); copy(12647, 12650);
        put({0x001000b2u, 2u, 0x00100246u, 2u, 0x00107846u, 3u});
        copy(12656, 12660); copy(12762, 12797);
        cur = 12804;
    }
    copy(cur, (U)d.size());
    RebuildShex(srcBc, srcLen, off, bytes, count, offsets, w, out);
    return true;
}

static bool BuildV6OceanNormal(const void* bc, size_t len, unsigned mode, std::vector<uint8_t>& out) {
    using U = uint32_t;
    using V = std::vector<U>;
    U off = 0, bytes = 0, count = 0;
    V offsets, d, w;
    if (!ExtractShex(bc, len, off, bytes, count, offsets, d) || d.size() != 2312u || d[1] != d.size()) return false;
    auto copy = [&](U s, U e) { w.insert(w.end(), d.begin() + s, d.begin() + e); };
    auto put  = [&](std::initializer_list<U> x) { w.insert(w.end(), x); };
    auto zero = [&](U r, U mask) { put({0x05000036u, 0x00100002u | (mask << 4), r, 0x4001u, 0u}); };
    auto nz   = [&](U r, U comp) { put({0x0304001fu, 0x0010000au | (comp << 4), r}); };
    constexpr U E = 0x01000012u, F = 0x01000015u;

    if (mode == 1) { // M4: distant wave-pair skip
        if (d[952] != 0x8c000045u || d[991] != 0x8c000045u || d[1174] != 0x09000038u) return false;
        copy(0, 952);
        auto grad = [&](U src, U dst) {
            put({0x0500000bu, 0x00100032u, dst, d[src + 6], d[src + 7],
                 0x0500000cu, 0x001000c2u, dst, 0x00100406u, d[src + 7]});
        };
        grad(952, 5); grad(991, 6);
        copy(1436, 1467); nz(3, 0);
        for (U k = 952; k < 1174;) {
            U n = (d[k] >> 24) & 127u;
            if (!n || k + n > 1174u) return false;
            if (d[k] == 0x8c000045u) {
                U g = (k < 991u) ? 5u : 6u;
                put({0x90000049u}); copy(k + 1, k + n);
                put({0x00100046u, g, 0x00100ae6u, g});
            } else copy(k, k + n);
            k += n;
        }
        put({E}); copy(1047, 1066); zero(2, 3); put({F}); copy(1174, (U)d.size());
    } else if (mode == 2) { // M5: LightweightMode uniform bypass
        if (d[758] != 0x09000000u || d[1884] != 0x0d000037u || d[1897] != 0x07000038u) return false;
        copy(0, 758); put({0x0404001fu, 0x0020803au, 1u, 16u});
        copy(1701, 1754); copy(1830, 1838);
        put({0x08000036u, 0x00100072u, 0u, 0x4002u, 0u, 0u, 0x3f800000u, 0u, E});
        copy(758, 1884); put({F}); copy(1897, (U)d.size());
    } else return false;
    RebuildShex(bc, len, off, bytes, count, offsets, w, out);
    return true;
}

static bool BuildV6FogComp(const void* bc, size_t len, std::vector<uint8_t>& out) {
    using U = uint32_t;
    using V = std::vector<U>;
    U off = 0, bytes = 0, count = 0;
    V offsets, d, w;
    if (!ExtractShex(bc, len, off, bytes, count, offsets, d) || d.size() != 806u || d[1] != d.size()) return false;
    if (d[129] != 0x05000036u || d[149] != 0x8d000048u || d[305] != 0x8d000048u ||
        d[441] != 0x0f000032u || d[795] != 0x3d800000u) return false;
    auto copy = [&](U s, U e) { w.insert(w.end(), d.begin() + s, d.begin() + e); };
    copy(0, 129); copy(149, 162); copy(305, 318); copy(441, 789); copy(796, (U)d.size());
    RebuildShex(bc, len, off, bytes, count, offsets, w, out);
    return true;
}

} // namespace dxbc_utils
