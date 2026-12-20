/*
 * sepolicy-permissive < policy > policy: marks every type of a binary kernel
 * policy (version 23 to 33) as permissive.
 *
 * Android's init needs a loaded policy (no service starts without a domain
 * transition), and a kernel without SECURITY_SELINUX_DEVELOP cannot turn
 * enforcing off as a whole. The permissive map is an ebitmap near the start of
 * the file; the tables up to the types are only read to learn how many there
 * are.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TYPES (1 << 16)
#define PROPERTY_ATTRIBUTE 2

static uint8_t data[16 << 20];
static uint64_t bits[MAX_TYPES / 64];
static size_t size, pos;
static uint32_t version;

static void die(const char *msg)
{
    fprintf(stderr, "sepolicy-permissive: %s\n", msg);
    exit(1);
}
static void skip(size_t n)
{
    if (n > size - pos)
        die("truncated policy");
    pos += n;
}
static uint32_t get(void)
{
    size_t p = pos;
    skip(4);
    return data[p] | data[p + 1] << 8 | data[p + 2] << 16 | (uint32_t)data[p + 3] << 24;
}
static void ebitmap(void)
{
    uint32_t bits = get(), count;
    get(); /* highest bit */
    count = get();
    if (bits != 64 || count > 1 << 16)
        die("unexpected ebitmap");
    skip(count * 12);
}
static void permissions(uint32_t n)
{
    while (n--) {
        uint32_t len = get();
        get(); /* value */
        skip(len);
    }
}
static void constraints(uint32_t n)
{
    while (n--) {
        uint32_t exprs;
        get(); /* permissions */
        for (exprs = get(); exprs--;) {
            uint32_t type = get();
            get(); /* attribute */
            get(); /* operator */
            if (type != 5) /* names */
                continue;
            ebitmap();
            if (version >= 29) {
                ebitmap();
                ebitmap();
                get(); /* flags */
            }
        }
    }
}
static void commons(void)
{
    get(); /* primary names */
    for (uint32_t n = get(); n--;) {
        uint32_t len = get(), perms;
        get(); /* value */
        get(); /* primary permissions */
        perms = get();
        skip(len);
        permissions(perms);
    }
}
static void classes(void)
{
    get();
    for (uint32_t n = get(); n--;) {
        uint32_t len = get(), common = get(), perms, cons;
        get(); /* value */
        get();
        perms = get();
        cons = get();
        skip(len);
        skip(common);
        permissions(perms);
        constraints(cons);
        constraints(get()); /* validatetrans, since version 19 */
        if (version >= 27)
            skip(12); /* default user, role, range */
        if (version >= 28)
            skip(4); /* default type */
    }
}
static void roles(void)
{
    get();
    for (uint32_t n = get(); n--;) {
        uint32_t len = get();
        get(); /* value */
        if (version >= 24)
            get(); /* bounds */
        skip(len);
        ebitmap();
        ebitmap();
    }
}
static void put(uint32_t v)
{
    uint8_t b[4] = { v, v >> 8, v >> 16, v >> 24 };
    if (fwrite(b, 4, 1, stdout) != 1)
        die("write failed");
}

int main(void)
{
    size_t map, rest;
    uint32_t types, high = 0, count = 0;

    size = fread(data, 1, sizeof(data), stdin);
    if (get() != 0xf97cff8c || get() != 8 || size < 16 || memcmp(data + 8, "SE Linux", 8))
        die("not a kernel policy");
    skip(8);
    version = get();
    if (version < 23 || version > 33)
        die("unknown policy version");
    skip(12); /* configuration, number of symbol tables, of object contexts */
    ebitmap(); /* policy capabilities */
    map = pos;
    ebitmap(); /* permissive types */
    rest = pos;
    commons();
    classes();
    roles();
    types = get();
    if (!types || types >= MAX_TYPES)
        die("implausible number of types");
    for (uint32_t n = get(); n--;) {
        uint32_t len = get(), value = get(), properties = 0;
        if (version >= 24) {
            properties = get();
            get(); /* bounds */
        } else {
            get(); /* primary */
        }
        skip(len);
        if (value > types)
            die("type out of range");
        if (!(properties & PROPERTY_ATTRIBUTE))
            bits[value / 64] |= 1ULL << (value % 64);
    }

    /* bit n is type n */
    for (uint32_t w = 0; w < MAX_TYPES / 64; w++)
        if (bits[w]) {
            count++;
            high = (w + 1) * 64;
        }
    fwrite(data, 1, map, stdout);
    put(64);
    put(high);
    put(count);
    for (uint32_t w = 0; w < MAX_TYPES / 64; w++) {
        if (!bits[w])
            continue;
        put(w * 64);
        put((uint32_t)bits[w]);
        put(bits[w] >> 32);
    }
    fwrite(data + rest, 1, size - rest, stdout);
    if (fflush(stdout))
        die("write failed");
    return 0;
}
