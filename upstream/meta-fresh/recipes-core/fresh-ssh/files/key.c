/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "key.h"

#include <openssl/evp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define RSA_MIN 3072

/* Strict: no other characters, padded, unused bits 0. -1 when it is not base64. */
static int base64_decode(const char *in, size_t len, uint8_t *out, size_t size)
{
    static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = 0, pad = 0;

    if (!len || len % 4)
        return -1;
    while (pad < 2 && in[len - 1 - pad] == '=')
        pad++;
    for (size_t i = 0; i < len; i += 4) {
        size_t have = i + 4 == len ? 4 - pad : 4;
        uint32_t v = 0;

        for (size_t j = 0; j < 4; j++) {
            const char *p = j < have && in[i + j] ? strchr(digits, in[i + j]) : NULL;

            if (j < have && !p)
                return -1;
            v = v << 6 | (j < have ? (uint32_t)(p - digits) : 0);
        }
        for (size_t j = 0; j < 3; j++) {
            uint8_t b = (uint8_t)(v >> (16 - 8 * j));

            if (j + 1 < have) {
                if (n == size)
                    return -1;
                out[n++] = b;
            } else if (b) {
                return -1;
            }
        }
    }
    return (int)n;
}

struct reader {
    const uint8_t *p;
    size_t left;
};

/* A length and as many bytes, of the wire format */
static bool field(struct reader *r, const uint8_t **data, size_t *len)
{
    uint32_t n;

    if (r->left < 4)
        return false;
    n = (uint32_t)r->p[0] << 24 | (uint32_t)r->p[1] << 16 | (uint32_t)r->p[2] << 8 | r->p[3];
    if (n > r->left - 4)
        return false;
    *data = r->p + 4;
    *len = n;
    r->p += 4 + n;
    r->left -= 4 + n;
    return true;
}

static bool same(const uint8_t *data, size_t len, const char *text)
{
    return len == strlen(text) && !memcmp(data, text, len);
}

/* Of a positive number in its shortest form; 0 when it is none */
static unsigned bits_of(const uint8_t *data, size_t len)
{
    unsigned bits;

    if (!len || data[0] & 0x80)
        return 0;
    if (!data[0]) {
        if (len < 2 || !(data[1] & 0x80))
            return 0;
        data++;
        len--;
    }
    bits = (unsigned)len * 8;
    for (uint8_t top = data[0]; !(top & 0x80); top <<= 1)
        bits--;
    return bits;
}

static const struct curve {
    const char *type, *name;
    unsigned bits;
    size_t point;
} curves[] = {
    { "ecdsa-sha2-nistp256", "nistp256", 256, 65 },
    { "ecdsa-sha2-nistp384", "nistp384", 384, 97 },
    { "ecdsa-sha2-nistp521", "nistp521", 521, 133 },
};

static enum key_result check(struct key *k, const uint8_t *blob, size_t size)
{
    struct reader r = { blob, size };
    const uint8_t *data;
    size_t len;

    if (!field(&r, &data, &len) || !same(data, len, k->type))
        return KEY_BAD;
    if (!strcmp(k->type, "ssh-ed25519")) {
        k->bits = 256;
        return field(&r, &data, &len) && len == 32 && !r.left ? KEY_OK : KEY_BAD;
    }
    if (!strcmp(k->type, "ssh-rsa")) {
        const uint8_t *e;
        size_t elen;

        if (!field(&r, &e, &elen) || !field(&r, &data, &len) || r.left)
            return KEY_BAD;
        if (bits_of(e, elen) < 2 || bits_of(e, elen) > 64 || !(e[elen - 1] & 1))
            return KEY_BAD;
        k->bits = bits_of(data, len);
        if (!k->bits || !(data[len - 1] & 1))
            return KEY_BAD;
        return k->bits >= RSA_MIN ? KEY_OK : KEY_WEAK;
    }
    for (size_t i = 0; i < sizeof(curves) / sizeof(*curves); i++)
        if (!strcmp(k->type, curves[i].type)) {
            k->bits = curves[i].bits;
            if (!field(&r, &data, &len) || !same(data, len, curves[i].name))
                return KEY_BAD;
            return field(&r, &data, &len) && len == curves[i].point && data[0] == 4 && !r.left ? KEY_OK : KEY_BAD;
        }
    return KEY_WEAK;
}

static bool fingerprint(struct key *k, const uint8_t *blob, size_t size)
{
    unsigned char hash[EVP_MAX_MD_SIZE], text[2 * EVP_MAX_MD_SIZE];
    unsigned n;

    if (!EVP_Digest(blob, size, hash, &n, EVP_sha256(), NULL))
        return false;
    EVP_EncodeBlock(text, hash, (int)n);
    text[strcspn((char *)text, "=")] = 0;
    return snprintf(k->id, sizeof(k->id), "SHA256:%s", text) < (int)sizeof(k->id);
}

static bool blank(char c)
{
    return c == ' ' || c == '\t';
}

static size_t word(const char *p, size_t len)
{
    size_t n = 0;

    while (n < len && !blank(p[n]))
        n++;
    return n;
}

static void skip(const char **p, size_t *len, size_t n)
{
    *p += n;
    *len -= n;
    while (*len && blank(**p)) {
        ++*p;
        --*len;
    }
}

/* The types there are, also those that are refused */
static bool is_type(const char *p, size_t len)
{
    static const char *const types[] = {
        "ssh-ed25519", "ssh-rsa", "ssh-dss", "ecdsa-sha2-nistp256", "ecdsa-sha2-nistp384", "ecdsa-sha2-nistp521",
        "sk-ssh-ed25519@openssh.com", "sk-ecdsa-sha2-nistp256@openssh.com",
        "ssh-ed25519-cert-v01@openssh.com", "ssh-rsa-cert-v01@openssh.com",
    };

    for (size_t i = 0; i < sizeof(types) / sizeof(*types); i++)
        if (len == strlen(types[i]) && !memcmp(p, types[i], len))
            return true;
    return false;
}

/* From the type on */
static enum key_result rest(const char *p, size_t len, struct key *k)
{
    uint8_t blob[KEY_LINE_MAX];
    size_t n = word(p, len);
    enum key_result result;
    int size;

    if (n >= sizeof(k->type) || !is_type(p, n))
        return KEY_BAD;
    memcpy(k->type, p, n);
    skip(&p, &len, n);
    n = word(p, len);
    if (n >= sizeof(k->text))
        return KEY_BAD;
    memcpy(k->text, p, n);
    size = base64_decode(p, n, blob, sizeof(blob));
    if (size < 0)
        return KEY_BAD;
    skip(&p, &len, n);
    key_clean_name(p, len, k->name);
    result = check(k, blob, (size_t)size);
    if (result != KEY_BAD && !fingerprint(k, blob, (size_t)size))
        return KEY_BAD;
    return result;
}

enum key_result key_parse(const char *line, size_t len, struct key *k)
{
    const char *const all = line;
    const size_t size = len;
    enum key_result result = KEY_BAD;

    memset(k, 0, sizeof(*k));
    while (len && (line[len - 1] == '\n' || line[len - 1] == '\r' || blank(line[len - 1])))
        len--;
    while (len && blank(*line)) {
        line++;
        len--;
    }
    if (len && len <= KEY_LINE_MAX && !memchr(line, '\n', len) && !memchr(line, '\r', len) && !memchr(line, 0, len))
        result = rest(line, len, k);
    /* Only what is no public key: the words can be somebody's comment */
    return result == KEY_BAD && memmem(all, size, "PRIVATE KEY", 11) ? KEY_PRIVATE : result;
}

bool key_find(const char *line, size_t len, struct key *k)
{
    memset(k, 0, sizeof(*k));
    while (len && blank(*line)) {
        line++;
        len--;
    }
    if (!len || *line == '#' || memchr(line, 0, len))
        return false;
    if (!is_type(line, word(line, len))) {
        /* Options: up to the first blank that is not quoted */
        bool quoted = false;
        size_t n = 0;

        while (n < len && (quoted || !blank(line[n]))) {
            if (line[n] == '\\' && n + 1 < len && line[n + 1] == '"')
                n++;
            else if (line[n] == '"')
                quoted = !quoted;
            n++;
        }
        skip(&line, &len, n);
    }
    return rest(line, len, k) != KEY_BAD;
}

void key_clean_name(const char *in, size_t len, char out[KEY_NAME_MAX + 1])
{
    size_t n = 0;

    for (size_t i = 0; i < len;) {
        const uint8_t *p = (const uint8_t *)in + i;
        size_t size = *p < 0x80 ? 1 : *p >= 0xc2 && *p < 0xe0 ? 2 : *p >= 0xe0 && *p < 0xf0 ? 3 : *p >= 0xf0 && *p < 0xf5 ? 4 : 0;
        bool good = size && size <= len - i;

        for (size_t j = 1; good && j < size; j++)
            good = (p[j] & 0xc0) == 0x80;
        if (!good) {
            i++;
            continue;
        }
        /* Control characters, long forms, surrogates, above U+10FFFF, marks that turn the direction of the text */
        if ((size == 1 && (*p < 0x20 || *p == 0x7f)) || (size == 2 && *p == 0xc2 && p[1] < 0xa0)
            || (size == 3 && ((*p == 0xe0 && p[1] < 0xa0) || (*p == 0xed && p[1] >= 0xa0)))
            || (size == 4 && ((*p == 0xf0 && p[1] < 0x90) || (*p == 0xf4 && p[1] >= 0x90)))
            || (size == 3 && *p == 0xe2 && p[1] == 0x80 && ((p[2] >= 0x8e && p[2] <= 0x8f) || (p[2] >= 0xa8 && p[2] <= 0xae)))
            || (size == 3 && *p == 0xe2 && p[1] == 0x81 && p[2] >= 0xa6 && p[2] <= 0xa9)) {
            i += size;
            continue;
        }
        if (n + size > KEY_NAME_MAX)
            break;
        if (n || *p != ' ') {
            memcpy(out + n, p, size);
            n += size;
        }
        i += size;
    }
    while (n && out[n - 1] == ' ')
        n--;
    out[n] = 0;
}
