/*
 * Self-contained RFC 1321 MD5 + Base64 decoder for Android ADB RSA key fingerprints.
 * Computes the exact MD5(base64_decode(key_body)) colon-hex fingerprint displayed by
 * Android SystemUI's "Allow USB/Wi-Fi debugging?" prompt.
 */
#ifndef GW_MD5_B64_H
#define GW_MD5_B64_H

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t state[4];
    uint64_t count;
    uint8_t buffer[64];
} gw_md5_ctx_t;

static inline uint32_t gw_rotl32(uint32_t x, unsigned n)
{
    return (x << n) | (x >> (32U - n));
}

static void gw_md5_transform(uint32_t state[4], const uint8_t block[64])
{
    static const uint32_t K[64] = {
        0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu,
        0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
        0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
        0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
        0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau,
        0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
        0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
        0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
        0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
        0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
        0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u,
        0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
        0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u,
        0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
        0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
        0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u,
    };
    static const uint8_t S[64] = {
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
        5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20,
        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
    };

    uint32_t M[16];
    for (int i = 0; i < 16; i++) {
        M[i] = ((uint32_t)block[i * 4]) |
               ((uint32_t)block[i * 4 + 1] << 8) |
               ((uint32_t)block[i * 4 + 2] << 16) |
               ((uint32_t)block[i * 4 + 3] << 24);
    }

    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f, g;
        if (i < 16) {
            f = (b & c) | ((~b) & d);
            g = (uint32_t)i;
        } else if (i < 32) {
            f = (d & b) | ((~d) & c);
            g = (uint32_t)((5 * i + 1) & 15);
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (uint32_t)((3 * i + 5) & 15);
        } else {
            f = c ^ (b | (~d));
            g = (uint32_t)((7 * i) & 15);
        }
        uint32_t tmp = d;
        d = c;
        c = b;
        b = b + gw_rotl32(a + f + K[i] + M[g], S[i]);
        a = tmp;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
}

static void gw_md5_init(gw_md5_ctx_t *ctx)
{
    ctx->state[0] = 0x67452301u;
    ctx->state[1] = 0xefcdab89u;
    ctx->state[2] = 0x98badcfeu;
    ctx->state[3] = 0x10325476u;
    ctx->count = 0;
}

static void gw_md5_update(gw_md5_ctx_t *ctx, const uint8_t *data, size_t len)
{
    size_t idx = (size_t)(ctx->count & 63u);
    ctx->count += (uint64_t)len;
    size_t i = 0;
    if (idx > 0) {
        size_t take = 64 - idx;
        if (take > len) take = len;
        memcpy(ctx->buffer + idx, data, take);
        idx += take;
        i += take;
        if (idx == 64) {
            gw_md5_transform(ctx->state, ctx->buffer);
            idx = 0;
        }
    }
    while (i + 64 <= len) {
        gw_md5_transform(ctx->state, data + i);
        i += 64;
    }
    if (i < len) {
        memcpy(ctx->buffer, data + i, len - i);
    }
}

static void gw_md5_final(gw_md5_ctx_t *ctx, uint8_t digest[16])
{
    uint64_t bits = ctx->count * 8u;
    size_t idx = (size_t)(ctx->count & 63u);
    ctx->buffer[idx++] = 0x80u;
    if (idx > 56) {
        memset(ctx->buffer + idx, 0, 64 - idx);
        gw_md5_transform(ctx->state, ctx->buffer);
        idx = 0;
    }
    memset(ctx->buffer + idx, 0, 56 - idx);
    for (int i = 0; i < 8; i++)
        ctx->buffer[56 + i] = (uint8_t)((bits >> (8 * i)) & 0xffu);
    gw_md5_transform(ctx->state, ctx->buffer);
    for (int i = 0; i < 4; i++) {
        digest[i * 4 + 0] = (uint8_t)(ctx->state[i] & 0xffu);
        digest[i * 4 + 1] = (uint8_t)((ctx->state[i] >> 8) & 0xffu);
        digest[i * 4 + 2] = (uint8_t)((ctx->state[i] >> 16) & 0xffu);
        digest[i * 4 + 3] = (uint8_t)((ctx->state[i] >> 24) & 0xffu);
    }
}

static int gw_b64_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static size_t gw_b64_decode(const char *src, size_t src_len, uint8_t *dst, size_t dst_cap)
{
    size_t out = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < src_len; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '=') break;
        if (isspace(c)) continue;
        int v = gw_b64_val(c);
        if (v < 0) return 0; /* invalid base64 */
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (out >= dst_cap) return 0;
            dst[out++] = (uint8_t)((acc >> bits) & 0xffu);
        }
    }
    return out;
}

/*
 * Parses an ADB PK payload "<base64_rsa_key>[ <user@host>]" and outputs:
 *   - fp_line1 / fp_line2: 8 bytes each (e.g. "AA:BB:CC:DD:EE:FF:00:11")
 *   - fp_full: full 16-byte colon-separated MD5 fingerprint ("AA:BB:...:FF")
 *   - host_out: sanitized <user@host> label
 * Returns 1 if base64 RSA key decoded cleanly, 0 if fell back to raw MD5.
 */
static int gw_adb_key_fingerprint(const char *pk_payload,
                                  char *fp_full, size_t fp_full_sz,
                                  char *fp_line1, size_t fp_l1_sz,
                                  char *fp_line2, size_t fp_l2_sz,
                                  char *host_out, size_t host_sz)
{
    const char *p = pk_payload;
    while (*p == ' ' || *p == '\t') p++;
    const char *key_start = p;
    while (*p && !isspace((unsigned char)*p)) p++;
    size_t key_len = (size_t)(p - key_start);

    while (*p == ' ' || *p == '\t') p++;
    size_t hi = 0;
    while (*p && *p != '\r' && *p != '\n' && hi + 1 < host_sz) {
        unsigned char c = (unsigned char)*p++;
        host_out[hi++] = (c >= 32 && c <= 126) ? (char)c : '?';
    }
    host_out[hi] = '\0';
    if (hi == 0)
        snprintf(host_out, host_sz, "Unknown ADB Client");

    uint8_t decoded[2048];
    size_t dec_len = gw_b64_decode(key_start, key_len, decoded, sizeof(decoded));
    uint8_t digest[16];
    gw_md5_ctx_t ctx;
    gw_md5_init(&ctx);
    if (dec_len > 0) {
        gw_md5_update(&ctx, decoded, dec_len);
    } else {
        gw_md5_update(&ctx, (const uint8_t *)key_start, key_len);
    }
    gw_md5_final(&ctx, digest);

    if (fp_full && fp_full_sz > 0) {
        size_t pos = 0;
        for (int i = 0; i < 16 && pos + 4 < fp_full_sz; i++) {
            pos += (size_t)snprintf(fp_full + pos, fp_full_sz - pos,
                                    i ? ":%02X" : "%02X", digest[i]);
        }
    }
    if (fp_line1 && fp_l1_sz > 0) {
        snprintf(fp_line1, fp_l1_sz, "%02X:%02X:%02X:%02X:%02X:%02X:%02X:%02X",
                 digest[0], digest[1], digest[2], digest[3],
                 digest[4], digest[5], digest[6], digest[7]);
    }
    if (fp_line2 && fp_l2_sz > 0) {
        snprintf(fp_line2, fp_l2_sz, "%02X:%02X:%02X:%02X:%02X:%02X:%02X:%02X",
                 digest[8], digest[9], digest[10], digest[11],
                 digest[12], digest[13], digest[14], digest[15]);
    }
    return dec_len > 0 ? 1 : 0;
}

#endif /* GW_MD5_B64_H */
