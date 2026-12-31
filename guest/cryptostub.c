// A replacement for libSystem.Security.Cryptography.Native.OpenSsl.so with the digests that the game uses and without OpenSSL:
// SHA-256 (cache keys, on every start), SHA-1 (SystemInfo.deviceUniqueIdentifier) and MD5 (for mods).
// The original aborts the process when no libssl is found. Everything else in System.Security.Cryptography ends in
// EntryPointNotFoundException, which managed code can catch.
//
// build: aarch64-linux-gnu-gcc -O2 -Wall -Wextra -march=armv8-a+crypto -shared -fPIC -o libSystem.Security.Cryptography.Native.OpenSsl.so cryptostub.c
#include <arm_neon.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define API __attribute__((visibility("default")))

typedef struct ctx ctx;
typedef struct { int size, big_endian; const uint32_t *start; void (*blocks)(uint32_t *h, const uint8_t *p, size_t n); } md;
struct ctx { const md *type; uint32_t h[8]; uint64_t length; uint8_t buffer[64]; };

static void sha256_blocks(uint32_t *h, const uint8_t *p, size_t n)
{
    static const uint32_t K[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
    uint32x4_t a = vld1q_u32(h), e = vld1q_u32(h + 4);
    for (; n--; p += 64) {
        uint32x4_t w[4], a0 = a, e0 = e;
        for (int i = 0; i < 4; i++) w[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p + 16 * i)));
        for (int i = 0; i < 16; i++) {
            uint32x4_t k = vaddq_u32(w[i & 3], vld1q_u32(K + 4 * i)), t = a;
            if (i < 12) w[i & 3] = vsha256su1q_u32(vsha256su0q_u32(w[i & 3], w[(i + 1) & 3]), w[(i + 2) & 3], w[(i + 3) & 3]);
            a = vsha256hq_u32(a, e, k);
            e = vsha256h2q_u32(e, t, k);
        }
        a = vaddq_u32(a, a0);
        e = vaddq_u32(e, e0);
    }
    vst1q_u32(h, a);
    vst1q_u32(h + 4, e);
}

#define ROL(x, n) ((x) << (n) | (x) >> (32 - (n)))
static void sha1_blocks(uint32_t *h, const uint8_t *p, size_t n)
{
    for (; n--; p += 64) {
        uint32_t w[80], a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 16; i++) { memcpy(w + i, p + 4 * i, 4); w[i] = __builtin_bswap32(w[i]); }
        for (int i = 16; i < 80; i++) w[i] = ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        for (int i = 0; i < 80; i++) {
            uint32_t f = i < 20 ? ((b & c) | (~b & d)) + 0x5a827999 : i < 40 ? (b ^ c ^ d) + 0x6ed9eba1
                       : i < 60 ? ((b & c) | (b & d) | (c & d)) + 0x8f1bbcdc : (b ^ c ^ d) + 0xca62c1d6;
            uint32_t t = ROL(a, 5) + f + e + w[i];
            e = d; d = c; c = ROL(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
}

static void md5_blocks(uint32_t *h, const uint8_t *p, size_t n)
{
    static const uint8_t R[16] = { 7,12,17,22, 5,9,14,20, 4,11,16,23, 6,10,15,21 };
    static const uint32_t S[64] = {
        0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
        0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
        0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
        0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391 };
    for (; n--; p += 64) {
        uint32_t w[16], a = h[0], b = h[1], c = h[2], d = h[3];
        memcpy(w, p, 64);
        for (int i = 0; i < 64; i++) {
            uint32_t f; int g;
            if (i < 16) f = (b & c) | (~b & d), g = i;
            else if (i < 32) f = (d & b) | (~d & c), g = (5 * i + 1) & 15;
            else if (i < 48) f = b ^ c ^ d, g = (3 * i + 5) & 15;
            else f = c ^ (b | ~d), g = (7 * i) & 15;
            f += a + S[i] + w[g];
            a = d; d = c; c = b; b += ROL(f, R[(i >> 4) * 4 + (i & 3)]);
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    }
}

static const uint32_t iv256[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
static const uint32_t iv1[8] = { 0x67452301,0xefcdab89,0x98badcfe,0x10325476,0xc3d2e1f0 };       // MD5 starts with the first four
static const md sha256 = { 32, 1, iv256, sha256_blocks }, sha1 = { 20, 1, iv1, sha1_blocks }, md5 = { 16, 0, iv1, md5_blocks };

static void init(ctx *c, const md *type) { c->type = type; c->length = 0; memcpy(c->h, type->start, 32); }
static void update(ctx *c, const uint8_t *p, size_t n)
{
    size_t have = c->length & 63;
    c->length += n;
    if (have) {
        size_t take = 64 - have < n ? 64 - have : n;
        memcpy(c->buffer + have, p, take);
        p += take; n -= take;
        if (have + take < 64) return;
        c->type->blocks(c->h, c->buffer, 1);
    }
    c->type->blocks(c->h, p, n / 64);
    memcpy(c->buffer, p + (n & ~(size_t)63), n & 63);
}
static void final(ctx c, uint8_t *out, uint32_t *size)      // works on a copy, so the caller's state stays usable
{
    uint64_t bits = c.length * 8;
    uint8_t pad[72] = { 0x80 };
    size_t n = ((c.length & 63) < 56 ? 56 : 120) - (c.length & 63);
    if (c.type->big_endian) bits = __builtin_bswap64(bits);
    memcpy(pad + n, &bits, 8);
    update(&c, pad, n + 8);
    for (int i = 0; i < c.type->size / 4; i++) {
        uint32_t v = c.type->big_endian ? __builtin_bswap32(c.h[i]) : c.h[i];
        memcpy(out + 4 * i, &v, 4);
    }
    if (size) *size = c.type->size;
}

API int32_t CryptoNative_EnsureOpenSslInitialized(void) { return 0; }
API int64_t CryptoNative_OpenSslVersionNumber(void) { return 0x30000000; }
API void CryptoNative_ErrClearError(void) { }
API uint64_t CryptoNative_ErrGetExceptionError(int32_t *isAllocFailure) { if (isAllocFailure) *isAllocFailure = 0; return 0; }
API uint64_t CryptoNative_ErrPeekError(void) { return 0; }
API uint64_t CryptoNative_ErrPeekLastError(void) { return 0; }
API const char *CryptoNative_ErrReasonErrorString(uint64_t e) { (void)e; return "not supported"; }
API void CryptoNative_ErrErrorStringN(uint64_t e, char *buf, int32_t n) { (void)e; if (n > 0) { strncpy(buf, "not supported", n - 1); buf[n - 1] = 0; } }

API const md *CryptoNative_EvpSha256(void) { return &sha256; }
API const md *CryptoNative_EvpSha1(void) { return &sha1; }
API const md *CryptoNative_EvpMd5(void) { return &md5; }
API int32_t CryptoNative_EvpMdSize(const md *type) { return type->size; }
API int32_t CryptoNative_GetMaxMdSize(void) { return 64; }
API ctx *CryptoNative_EvpMdCtxCreate(const md *type) { ctx *c = type ? malloc(sizeof *c) : NULL; if (c) init(c, type); return c; }
API ctx *CryptoNative_EvpMdCtxCopyEx(const ctx *c) { ctx *d = c ? malloc(sizeof *d) : NULL; if (d) *d = *c; return d; }
API void CryptoNative_EvpMdCtxDestroy(ctx *c) { free(c); }
API int32_t CryptoNative_EvpDigestReset(ctx *c, const md *type) { init(c, type ? type : c->type); return 1; }
API int32_t CryptoNative_EvpDigestUpdate(ctx *c, const void *p, int32_t n) { if (n > 0) update(c, p, n); return 1; }
API int32_t CryptoNative_EvpDigestFinalEx(ctx *c, uint8_t *out, uint32_t *size) { final(*c, out, size); init(c, c->type); return 1; }
API int32_t CryptoNative_EvpDigestCurrent(const ctx *c, uint8_t *out, uint32_t *size) { final(*c, out, size); return 1; }
API int32_t CryptoNative_EvpDigestOneShot(const md *type, const void *p, int32_t n, uint8_t *out, uint32_t *size)
{
    ctx c;
    if (!type || !out || n < 0) return 0;
    init(&c, type);
    if (n) update(&c, p, n);
    final(c, out, size);
    return 1;
}
