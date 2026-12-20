// SPDX-License-Identifier: GPL-2.0-or-later
// Heart rates of the hub: batches, and the 32 bits of ms that wrap.
// cc -I../files -o t heartrate-test.c ../files/ssphub.c && ./t
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "ssphub.h"

static struct ssp_event got[2000];
static size_t count;

static void event(const struct ssp_event *ev, void *arg)
{
    (void)arg;
    got[count++] = *ev;
}

static void parse(uint32_t ms, int n, uint64_t arrival_ms)
{
    uint8_t m[11 + 2000 * 2] = { 1, 1, SSP_LIB_HR_BATCH_NW, 0, 0, n & 0xff, n >> 8,
                                 ms & 0xff, ms >> 8 & 0xff, ms >> 16 & 0xff, ms >> 24 };

    for (int i = 0; i < n; i++) {
        m[11 + 2 * i] = i % 2 ? 3 : 0xff;
        m[12 + 2 * i] = i % 2 ? 60 : 0;
    }
    count = 0;
    ssp_ctx_parse(m, 11 + 2 * n, arrival_ms * 1000000, event, NULL);
    assert(count == (size_t)n);
}

static void check(uint64_t last_ms)
{
    for (size_t i = 0; i < count; i++) {
        assert(got[i].kind == SSP_EV_HEARTRATE && got[i].lib == SSP_LIB_HR_BATCH_NW);
        assert(got[i].timestamp == (last_ms - (count - 1 - i) * 1000) * 1000000);
        assert(got[i].v[0] == (i % 2 ? 60 : 0) && got[i].v[1] == (i % 2 ? 3 : -1));
    }
}

int main(void)
{
    const uint64_t round = 1ULL << 32;

    for (int n = 1; n <= 1000; n = n * 10 - (n == 100 ? 400 : 0)) { /* 1, 10, 100, 600 */
        parse(5000000, n, 5000040);
        check(5000000);
    }
    /* a little earlier or later than the message came */
    parse(5000000, 3, 4999990);
    check(5000000);
    /* one and three rounds on, and around the wrap */
    parse(5000000, 3, round + 5000040);
    check(round + 5000000);
    parse(5000000, 3, 3 * round + 5000040);
    check(3 * round + 5000000);
    parse(0xffffff00, 3, round + 100);
    check(round - 256);
    parse(100, 3, round - 20);
    check(round + 100);
    /* a batch over the wrap */
    parse(1500, 600, round + 1600);
    check(round + 1500);
    /* from before the boot: 0, which nobody takes */
    parse(1500, 3, 1600);
    assert(got[0].timestamp == 0 && got[1].timestamp == 500000000 && got[2].timestamp == 1500000000);
    puts("OK");
    return 0;
}
