/*
 * Standalone 4 KiB block-dedup binary delta patch applier (`BDP1` format).
 * Zero external library dependencies (built-in FIPS 180-4 SHA-256 + 64-bit pread64/write).
 * Safe against partial writes: verifies src SHA-256 before starting, streams dst SHA-256
 * while writing `<dst>.tmp`, fsyncs, verifies exact dst SHA-256, then atomically renames.
 *
 * Usage: blkdelta_apply <src_img> <patch.bdp> <dst_img>
 */

#define _FILE_OFFSET_BITS 64
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- Minimal standalone FIPS 180-4 SHA-256 ---- */
typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t data[64];
    size_t datalen;
} Sha256Ctx;

static const uint32_t kShaK[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static inline uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

static void sha256_transform(Sha256Ctx* ctx, const uint8_t blk[64]) {
    uint32_t m[64];
    for (int i = 0; i < 16; ++i) {
        m[i] = ((uint32_t)blk[i * 4] << 24) | ((uint32_t)blk[i * 4 + 1] << 16) |
               ((uint32_t)blk[i * 4 + 2] << 8) | (uint32_t)blk[i * 4 + 3];
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(m[i - 15], 7) ^ rotr32(m[i - 15], 18) ^ (m[i - 15] >> 3);
        uint32_t s1 = rotr32(m[i - 2], 17) ^ rotr32(m[i - 2], 19) ^ (m[i - 2] >> 10);
        m[i] = m[i - 16] + s0 + m[i - 7] + s1;
    }
    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + kShaK[i] + m[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sha256_init(Sha256Ctx* ctx) {
    ctx->datalen = 0;
    ctx->bitlen = 0;
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
}

static void sha256_update(Sha256Ctx* ctx, const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ) {
        if (ctx->datalen == 0 && len - i >= 64) {
            sha256_transform(ctx, data + i);
            ctx->bitlen += 512;
            i += 64;
        } else {
            size_t take = 64 - ctx->datalen;
            if (take > len - i) take = len - i;
            memcpy(ctx->data + ctx->datalen, data + i, take);
            ctx->datalen += take;
            i += take;
            if (ctx->datalen == 64) {
                sha256_transform(ctx, ctx->data);
                ctx->bitlen += 512;
                ctx->datalen = 0;
            }
        }
    }
}

static void sha256_final(Sha256Ctx* ctx, uint8_t out[32]) {
    size_t i = ctx->datalen;
    ctx->bitlen += (uint64_t)ctx->datalen * 8ULL;
    ctx->data[i++] = 0x80;
    if (i > 56) {
        while (i < 64) ctx->data[i++] = 0;
        sha256_transform(ctx, ctx->data);
        i = 0;
    }
    while (i < 56) ctx->data[i++] = 0;
    for (int j = 0; j < 8; ++j) {
        ctx->data[56 + j] = (uint8_t)(ctx->bitlen >> (56 - j * 8));
    }
    sha256_transform(ctx, ctx->data);
    for (int j = 0; j < 8; ++j) {
        out[j * 4]     = (uint8_t)(ctx->state[j] >> 24);
        out[j * 4 + 1] = (uint8_t)(ctx->state[j] >> 16);
        out[j * 4 + 2] = (uint8_t)(ctx->state[j] >> 8);
        out[j * 4 + 3] = (uint8_t)(ctx->state[j]);
    }
}

static void print_hex(const uint8_t d[32]) {
    for (int i = 0; i < 32; ++i) printf("%02x", d[i]);
}

static uint32_t rd_u32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd_u64(const uint8_t* p) {
    return (uint64_t)rd_u32(p) | ((uint64_t)rd_u32(p + 4) << 32);
}

static int read_full(int fd, uint8_t* buf, size_t n) {
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, buf + got, n - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

static int pread_full(int fd, uint8_t* buf, size_t n, uint64_t off) {
    size_t got = 0;
    while (got < n) {
        ssize_t r = pread64(fd, buf + got, n - got, (off64_t)(off + got));
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

static int write_full(int fd, const uint8_t* buf, size_t n) {
    size_t sent = 0;
    while (sent < n) {
        ssize_t w = write(fd, buf + sent, n - sent);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        sent += (size_t)w;
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc != 4) {
        fprintf(stderr, "Usage: %s <src_img> <patch.bdp> <dst_img>\n", argv[0]);
        return 2;
    }
    const char* src_path = argv[1];
    const char* patch_path = argv[2];
    const char* dst_path = argv[3];

    int pfd = open(patch_path, O_RDONLY | O_LARGEFILE);
    if (pfd < 0) { perror("open patch"); return 1; }

    uint8_t hdr[96];
    if (read_full(pfd, hdr, sizeof(hdr)) != 0) {
        fprintf(stderr, "ERROR: truncated patch header\n");
        close(pfd);
        return 1;
    }
    if (memcmp(hdr, "BDP1", 4) != 0) {
        fprintf(stderr, "ERROR: invalid patch magic (expected BDP1)\n");
        close(pfd);
        return 1;
    }
    uint32_t block_size = rd_u32(hdr + 4);
    uint64_t src_size = rd_u64(hdr + 8);
    uint64_t dst_size = rd_u64(hdr + 16);
    const uint8_t* expect_src_sha = hdr + 24;
    const uint8_t* expect_dst_sha = hdr + 56;
    uint32_t num_ops = rd_u32(hdr + 88);

    if (block_size != 4096) {
        fprintf(stderr, "ERROR: unsupported block_size %u\n", block_size);
        close(pfd);
        return 1;
    }

    int sfd = open(src_path, O_RDONLY | O_LARGEFILE);
    if (sfd < 0) { perror("open src"); close(pfd); return 1; }
    struct stat64 st;
    if (fstat64(sfd, &st) != 0) { perror("fstat64 src"); close(sfd); close(pfd); return 1; }
    int maybe_already_patched = ((uint64_t)st.st_size == dst_size && strcmp(src_path, dst_path) == 0);
    if ((uint64_t)st.st_size != src_size && !maybe_already_patched) {
        fprintf(stderr, "ERROR: source size mismatch: got %llu expected %llu\n",
                (unsigned long long)st.st_size, (unsigned long long)src_size);
        close(sfd); close(pfd);
        return 1;
    }

    const size_t kBufSz = 1024 * 1024; /* 1 MiB I/O buffer */
    uint8_t* io_buf = (uint8_t*)malloc(kBufSz);
    uint8_t* zero_buf = (uint8_t*)calloc(1, kBufSz);
    if (!io_buf || !zero_buf) {
        fprintf(stderr, "ERROR: OOM\n");
        free(io_buf); free(zero_buf); close(sfd); close(pfd);
        return 1;
    }

    /* 1. Verify source SHA-256 (or skip cleanly if already patched to dst!) */
    uint64_t cur_size = (uint64_t)st.st_size;
    printf("[1/3] Checking source image %s (%llu MiB)...\n",
           src_path, (unsigned long long)(cur_size / (1024ULL * 1024ULL)));
    fflush(stdout);
    Sha256Ctx sh;
    sha256_init(&sh);
    uint64_t rem = cur_size;
    uint64_t pos = 0;
    while (rem > 0) {
        size_t chunk = (rem > kBufSz) ? kBufSz : (size_t)rem;
        if (pread_full(sfd, io_buf, chunk, pos) != 0) {
            fprintf(stderr, "ERROR: read src failed at %llu\n", (unsigned long long)pos);
            free(io_buf); free(zero_buf); close(sfd); close(pfd);
            return 1;
        }
        sha256_update(&sh, io_buf, chunk);
        pos += chunk;
        rem -= chunk;
    }
    uint8_t actual_src_sha[32];
    sha256_final(&sh, actual_src_sha);
    if (maybe_already_patched && memcmp(actual_src_sha, expect_dst_sha, 32) == 0) {
        printf("[OK] %s is ALREADY patched to target SHA-256 (", src_path);
        print_hex(actual_src_sha);
        printf(")\n");
        free(io_buf); free(zero_buf); close(sfd); close(pfd);
        return 0;
    }
    if (cur_size != src_size || memcmp(actual_src_sha, expect_src_sha, 32) != 0) {
        fprintf(stderr, "ERROR: source SHA-256 mismatch!\n  got:      ");
        for (int i = 0; i < 32; ++i) fprintf(stderr, "%02x", actual_src_sha[i]);
        fprintf(stderr, "\n  expected: ");
        for (int i = 0; i < 32; ++i) fprintf(stderr, "%02x", expect_src_sha[i]);
        fprintf(stderr, "\n");
        free(io_buf); free(zero_buf); close(sfd); close(pfd);
        return 3;
    }
    printf("      Source SHA-256 OK.\n");

    /* 2. Stream-apply operations into <dst_path>.tmp */
    size_t tmp_len = strlen(dst_path) + 8;
    char* tmp_path = (char*)malloc(tmp_len);
    if (!tmp_path) {
        free(io_buf); free(zero_buf); close(sfd); close(pfd);
        return 1;
    }
    snprintf(tmp_path, tmp_len, "%s.tmp", dst_path);
    int dfd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_LARGEFILE, 0644);
    if (dfd < 0) {
        perror("open dst.tmp");
        free(tmp_path); free(io_buf); free(zero_buf); close(sfd); close(pfd);
        return 1;
    }

    printf("[2/3] Applying %u patch ops -> %llu MiB...\n",
           num_ops, (unsigned long long)(dst_size / (1024ULL * 1024ULL)));
    fflush(stdout);

    Sha256Ctx dh;
    sha256_init(&dh);
    uint64_t written = 0;
    int last_pct = -1;

    for (uint32_t op_i = 0; op_i < num_ops; ++op_i) {
        uint8_t tag = 0;
        if (read_full(pfd, &tag, 1) != 0) {
            fprintf(stderr, "ERROR: truncated op tag at op %u\n", op_i);
            goto fail;
        }
        if (tag == 1) { /* COPY_SRC */
            uint8_t args[8];
            if (read_full(pfd, args, 8) != 0) {
                fprintf(stderr, "ERROR: truncated COPY_SRC at op %u\n", op_i);
                goto fail;
            }
            uint64_t src_off = (uint64_t)rd_u32(args) * (uint64_t)block_size;
            uint64_t left = (uint64_t)rd_u32(args + 4) * (uint64_t)block_size;
            if (src_off + left > src_size) {
                fprintf(stderr, "ERROR: COPY_SRC out of bounds at op %u\n", op_i);
                goto fail;
            }
            while (left > 0) {
                size_t chunk = (left > kBufSz) ? kBufSz : (size_t)left;
                if (pread_full(sfd, io_buf, chunk, src_off) != 0 ||
                    write_full(dfd, io_buf, chunk) != 0) {
                    perror("COPY_SRC I/O");
                    goto fail;
                }
                sha256_update(&dh, io_buf, chunk);
                src_off += chunk;
                left -= chunk;
                written += chunk;
            }
        } else if (tag == 2) { /* LITERAL_RAW */
            uint8_t args[4];
            if (read_full(pfd, args, 4) != 0) {
                fprintf(stderr, "ERROR: truncated LITERAL_RAW at op %u\n", op_i);
                goto fail;
            }
            uint64_t left = rd_u32(args);
            while (left > 0) {
                size_t chunk = (left > kBufSz) ? kBufSz : (size_t)left;
                if (read_full(pfd, io_buf, chunk) != 0 ||
                    write_full(dfd, io_buf, chunk) != 0) {
                    perror("LITERAL_RAW I/O");
                    goto fail;
                }
                sha256_update(&dh, io_buf, chunk);
                left -= chunk;
                written += chunk;
            }
        } else if (tag == 3) { /* ZERO_RUN */
            uint8_t args[4];
            if (read_full(pfd, args, 4) != 0) {
                fprintf(stderr, "ERROR: truncated ZERO_RUN at op %u\n", op_i);
                goto fail;
            }
            uint64_t left = rd_u32(args);
            while (left > 0) {
                size_t chunk = (left > kBufSz) ? kBufSz : (size_t)left;
                if (write_full(dfd, zero_buf, chunk) != 0) {
                    perror("ZERO_RUN write");
                    goto fail;
                }
                sha256_update(&dh, zero_buf, chunk);
                left -= chunk;
                written += chunk;
            }
        } else {
            fprintf(stderr, "ERROR: unknown op tag %u at op %u\n", tag, op_i);
            goto fail;
        }

        int pct = (dst_size > 0) ? (int)((written * 100ULL) / dst_size) : 100;
        if (pct / 10 != last_pct / 10) {
            last_pct = pct;
            printf("      %d%% (%llu / %llu MiB)\n", pct,
                   (unsigned long long)(written / (1024ULL * 1024ULL)),
                   (unsigned long long)(dst_size / (1024ULL * 1024ULL)));
            fflush(stdout);
        }
    }

    if (written != dst_size) {
        fprintf(stderr, "ERROR: output size mismatch: wrote %llu expected %llu\n",
                (unsigned long long)written, (unsigned long long)dst_size);
        goto fail;
    }

    uint8_t actual_dst_sha[32];
    sha256_final(&dh, actual_dst_sha);
    if (memcmp(actual_dst_sha, expect_dst_sha, 32) != 0) {
        fprintf(stderr, "ERROR: output SHA-256 mismatch!\n");
        goto fail;
    }

    if (fsync(dfd) != 0 || close(dfd) != 0) {
        perror("fsync/close dst.tmp");
        unlink(tmp_path);
        free(tmp_path); free(io_buf); free(zero_buf); close(sfd); close(pfd);
        return 1;
    }
    dfd = -1;
    close(sfd); sfd = -1;
    close(pfd); pfd = -1;

    if (rename(tmp_path, dst_path) != 0) {
        perror("rename dst.tmp -> dst");
        unlink(tmp_path);
        free(tmp_path); free(io_buf); free(zero_buf);
        return 1;
    }

    printf("[3/3] PASS: %s verified (", dst_path);
    print_hex(actual_dst_sha);
    printf(")\n");
    free(tmp_path); free(io_buf); free(zero_buf);
    return 0;

fail:
    if (dfd >= 0) close(dfd);
    unlink(tmp_path);
    free(tmp_path); free(io_buf); free(zero_buf);
    if (sfd >= 0) close(sfd);
    if (pfd >= 0) close(pfd);
    return 1;
}
