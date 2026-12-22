/*
 * Streaming Android Sparse Image (0xED26FF3A) Decoder for 64-bit Block Flashing.
 * Handles RAW (0xCAC1), FILL (0xCAC2), DONT_CARE (0xCAC3), and CRC32 (0xCAC4)
 * chunks in constant O(64 KiB) RAM so 5+ GiB super.img flashes cleanly on 2 GiB watch.
 *
 * Requires -D_FILE_OFFSET_BITS=64 for 64-bit off_t on 32-bit ARMv7!
 */
#ifndef GW_SPARSE_STREAM_H
#define GW_SPARSE_STREAM_H

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SPARSE_MAGIC          0xED26FF3Au
#define SPARSE_CHUNK_RAW      0xCAC1u
#define SPARSE_CHUNK_FILL     0xCAC2u
#define SPARSE_CHUNK_DONTCARE 0xCAC3u
#define SPARSE_CHUNK_CRC32    0xCAC4u

typedef struct {
    uint32_t magic;
    uint16_t major_version;
    uint16_t minor_version;
    uint16_t file_hdr_sz;
    uint16_t chunk_hdr_sz;
    uint32_t blk_sz;
    uint32_t total_blks;
    uint32_t total_chunks;
    uint32_t image_checksum;
} __attribute__((packed)) gw_sparse_hdr_t;

typedef struct {
    uint16_t chunk_type;
    uint16_t reserved1;
    uint32_t chunk_sz;
    uint32_t total_sz;
} __attribute__((packed)) gw_sparse_chunk_t;

static inline uint16_t gw_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t gw_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Parse & validate 28-byte Android Sparse header. Returns 1 if valid sparse, 0 if not sparse, -1 if corrupt sparse. */
static int gw_sparse_parse_hdr(const uint8_t hdr28[28], gw_sparse_hdr_t *out, uint64_t *unsparsed_bytes)
{
    uint32_t magic = gw_le32(hdr28);
    if (magic != SPARSE_MAGIC)
        return 0;

    out->magic          = magic;
    out->major_version  = gw_le16(hdr28 + 4);
    out->minor_version  = gw_le16(hdr28 + 6);
    out->file_hdr_sz    = gw_le16(hdr28 + 8);
    out->chunk_hdr_sz   = gw_le16(hdr28 + 10);
    out->blk_sz         = gw_le32(hdr28 + 12);
    out->total_blks     = gw_le32(hdr28 + 16);
    out->total_chunks   = gw_le32(hdr28 + 20);
    out->image_checksum = gw_le32(hdr28 + 24);

    if (out->major_version != 1 || out->file_hdr_sz < 28 || out->chunk_hdr_sz < 12)
        return -1;
    if (out->blk_sz == 0 || (out->blk_sz & 4095u) != 0 || out->blk_sz > 1048576u)
        return -1;
    if (out->total_blks == 0 || out->total_chunks == 0)
        return -1;

    uint64_t total = (uint64_t)out->total_blks * (uint64_t)out->blk_sz;
    if (total / out->blk_sz != (uint64_t)out->total_blks)
        return -1; /* overflow guard */
    *unsparsed_bytes = total;
    return 1;
}

typedef ssize_t (*gw_read_fn)(void *ctx, uint8_t *buf, size_t len);
typedef void (*gw_prog_fn)(void *ctx, uint64_t done_bytes, uint64_t total_bytes);

static int gw_read_exact(gw_read_fn rfn, void *rctx, uint8_t *buf, size_t len)
{
    size_t got = 0;
    while (got < len) {
        ssize_t n = rfn(rctx, buf + got, len - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        got += (size_t)n;
    }
    return 0;
}

static int gw_write_all_fd(int fd, const uint8_t *buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

/*
 * Decode Android sparse image from streaming reader (starting right AFTER the 28-byte
 * header already read into `hdr`) and write directly to block/file `out_fd`.
 */
static int gw_sparse_decode_to_fd(const gw_sparse_hdr_t *hdr,
                                  gw_read_fn rfn, void *rctx,
                                  int out_fd, uint64_t part_limit,
                                  gw_prog_fn pfn, void *pctx,
                                  uint64_t *written_out,
                                  char *errbuf, size_t errsz)
{
    uint64_t expected_total = (uint64_t)hdr->total_blks * (uint64_t)hdr->blk_sz;
    if (expected_total > part_limit) {
        snprintf(errbuf, errsz, "Unsparsed size (%llu B) exceeds partition (%llu B)",
                 (unsigned long long)expected_total, (unsigned long long)part_limit);
        return -1;
    }

    /* Consume any extra file header bytes beyond 28 */
    if (hdr->file_hdr_sz > 28) {
        uint8_t skip[256];
        size_t rem = (size_t)hdr->file_hdr_sz - 28u;
        while (rem > 0) {
            size_t step = rem > sizeof(skip) ? sizeof(skip) : rem;
            if (gw_read_exact(rfn, rctx, skip, step) < 0) {
                snprintf(errbuf, errsz, "Truncated extended sparse file header");
                return -1;
            }
            rem -= step;
        }
    }

    if (lseek(out_fd, 0, SEEK_SET) < 0) {
        snprintf(errbuf, errsz, "Failed seeking target partition: %s", strerror(errno));
        return -1;
    }

    uint8_t *io_buf = (uint8_t *)malloc(65536);
    if (!io_buf) {
        snprintf(errbuf, errsz, "OOM allocating 64 KiB sparse buffer");
        return -1;
    }

    uint64_t out_off = 0;
    uint64_t out_blks = 0;

    for (uint32_t ci = 0; ci < hdr->total_chunks; ci++) {
        uint8_t ch_raw[12];
        if (gw_read_exact(rfn, rctx, ch_raw, 12) < 0) {
            snprintf(errbuf, errsz, "Truncated sparse chunk header #%u", ci);
            free(io_buf);
            return -1;
        }
        gw_sparse_chunk_t ch;
        ch.chunk_type = gw_le16(ch_raw);
        ch.reserved1  = gw_le16(ch_raw + 2);
        ch.chunk_sz   = gw_le32(ch_raw + 4);
        ch.total_sz   = gw_le32(ch_raw + 8);

        if (ch.total_sz < hdr->chunk_hdr_sz) {
            snprintf(errbuf, errsz, "Invalid sparse chunk #%u total_sz=%u", ci, ch.total_sz);
            free(io_buf);
            return -1;
        }

        /* Skip extended chunk header bytes beyond 12 */
        if (hdr->chunk_hdr_sz > 12) {
            size_t rem = (size_t)hdr->chunk_hdr_sz - 12u;
            while (rem > 0) {
                size_t step = rem > 65536u ? 65536u : rem;
                if (gw_read_exact(rfn, rctx, io_buf, step) < 0) {
                    snprintf(errbuf, errsz, "Truncated extended chunk header #%u", ci);
                    free(io_buf);
                    return -1;
                }
                rem -= step;
            }
        }

        uint64_t data_sz = (uint64_t)ch.total_sz - (uint64_t)hdr->chunk_hdr_sz;
        uint64_t out_bytes = (uint64_t)ch.chunk_sz * (uint64_t)hdr->blk_sz;
        if (ch.chunk_sz > 0 && out_bytes / hdr->blk_sz != (uint64_t)ch.chunk_sz) {
            snprintf(errbuf, errsz, "Sparse chunk #%u size overflow", ci);
            free(io_buf);
            return -1;
        }
        if (out_off + out_bytes > part_limit || out_off + out_bytes < out_off) {
            snprintf(errbuf, errsz, "Sparse chunk #%u exceeds partition boundary", ci);
            free(io_buf);
            return -1;
        }

        if (ch.chunk_type == SPARSE_CHUNK_RAW) {
            if (data_sz != out_bytes) {
                snprintf(errbuf, errsz, "RAW chunk #%u data_sz mismatch", ci);
                free(io_buf);
                return -1;
            }
            uint64_t rem = out_bytes;
            while (rem > 0) {
                size_t step = rem > 65536u ? 65536u : (size_t)rem;
                if (gw_read_exact(rfn, rctx, io_buf, step) < 0) {
                    snprintf(errbuf, errsz, "Truncated RAW chunk #%u payload", ci);
                    free(io_buf);
                    return -1;
                }
                if (gw_write_all_fd(out_fd, io_buf, step) < 0) {
                    snprintf(errbuf, errsz, "Write error on RAW chunk #%u: %s", ci, strerror(errno));
                    free(io_buf);
                    return -1;
                }
                rem -= step;
                out_off += step;
                if (pfn) pfn(pctx, out_off, expected_total);
            }
            out_blks += (uint64_t)ch.chunk_sz;
        } else if (ch.chunk_type == SPARSE_CHUNK_FILL) {
            if (data_sz != 4u) {
                snprintf(errbuf, errsz, "FILL chunk #%u invalid data_sz=%llu", ci, (unsigned long long)data_sz);
                free(io_buf);
                return -1;
            }
            uint8_t fill4[4];
            if (gw_read_exact(rfn, rctx, fill4, 4) < 0) {
                snprintf(errbuf, errsz, "Truncated FILL chunk #%u value", ci);
                free(io_buf);
                return -1;
            }
            for (size_t i = 0; i < 65536u; i += 4)
                memcpy(io_buf + i, fill4, 4);
            uint64_t rem = out_bytes;
            while (rem > 0) {
                size_t step = rem > 65536u ? 65536u : (size_t)rem;
                if (gw_write_all_fd(out_fd, io_buf, step) < 0) {
                    snprintf(errbuf, errsz, "Write error on FILL chunk #%u: %s", ci, strerror(errno));
                    free(io_buf);
                    return -1;
                }
                rem -= step;
                out_off += step;
                if (pfn) pfn(pctx, out_off, expected_total);
            }
            out_blks += (uint64_t)ch.chunk_sz;
        } else if (ch.chunk_type == SPARSE_CHUNK_DONTCARE) {
            if (data_sz != 0) {
                snprintf(errbuf, errsz, "DONT_CARE chunk #%u unexpected data", ci);
                free(io_buf);
                return -1;
            }
            out_off += out_bytes;
            if (lseek(out_fd, (off_t)out_off, SEEK_SET) < 0) {
                snprintf(errbuf, errsz, "Seek error on DONT_CARE chunk #%u: %s", ci, strerror(errno));
                free(io_buf);
                return -1;
            }
            out_blks += (uint64_t)ch.chunk_sz;
            if (pfn) pfn(pctx, out_off, expected_total);
        } else if (ch.chunk_type == SPARSE_CHUNK_CRC32) {
            if (ch.chunk_sz != 0 || data_sz != 4u) {
                snprintf(errbuf, errsz, "CRC32 chunk #%u invalid chunk_sz/data_sz", ci);
                free(io_buf);
                return -1;
            }
            uint8_t crc4[4];
            if (gw_read_exact(rfn, rctx, crc4, 4) < 0) {
                snprintf(errbuf, errsz, "Truncated CRC32 chunk #%u", ci);
                free(io_buf);
                return -1;
            }
        } else {
            snprintf(errbuf, errsz, "Unknown sparse chunk type 0x%04x at #%u", ch.chunk_type, ci);
            free(io_buf);
            return -1;
        }
    }

    free(io_buf);
    if (out_blks != (uint64_t)hdr->total_blks) {
        snprintf(errbuf, errsz, "Sparse block count mismatch: wrote %llu != expected %u",
                 (unsigned long long)out_blks, hdr->total_blks);
        return -1;
    }
    if (written_out) *written_out = out_off;
    return 0;
}

#endif /* GW_SPARSE_STREAM_H */
