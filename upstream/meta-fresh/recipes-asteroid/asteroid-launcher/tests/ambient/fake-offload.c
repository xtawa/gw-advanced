/* A libaodoffload that remembers what it was asked. With the real one's header. */
#include "aod_offload.h"
#include <string.h>

struct fake {
	int init, arm, arm_picture, check, running;             /* what is returned */
	int inits, arms, pictures, checks, fails, disarms;      /* how often */
	int hour12;
	struct aod_picture picture;
	struct aod_clock clocks[2];
	unsigned background, cells[2];                          /* sums of all that may be read */
} fake;

static unsigned sum(const uint8_t *p, size_t stride, size_t row, size_t rows)
{
	unsigned s = 0;
	size_t x, y;

	for (y = 0; p && y < rows; y++)
		for (x = 0; x < row; x++)
			s = s * 31 + p[y * stride + x];
	return s;
}

struct fake *fake_offload(void) { return &fake; }
int aod_offload_init(void) { fake.inits++; return fake.init; }
int aod_offload_arm(int hour12) { fake.arms++; fake.hour12 = hour12; return fake.arm; }
int aod_offload_running(void) { return fake.running; }
void aod_offload_failed(void) { fake.fails++; }
void aod_offload_disarm(void) { fake.disarms++; }

#ifndef OLD
static void keep(const struct aod_picture *p)
{
	unsigned i;

	memset(&fake.picture, 0, sizeof(fake.picture));
	memset(fake.clocks, 0, sizeof(fake.clocks));
	if (p->size != sizeof(*p) || p->clock_count > 2)
		return;
	fake.picture = *p;
	fake.background = sum(p->background, p->stride, p->width * 4, p->height);
	for (i = 0; i < p->clock_count; i++) {
		const struct aod_clock *c = p->clocks[i];

		if (c->size != sizeof(*c))
			return;
		fake.clocks[i] = *c;
		fake.cells[i] = sum(c->cells, c->stride, c->cell_width * 40, c->cell_height);
	}
}

unsigned aod_offload_api(void) { return AOD_OFFLOAD_API; }
int aod_offload_check(const struct aod_picture *p) { fake.checks++; keep(p); return fake.check; }
int aod_offload_arm_picture(const struct aod_picture *p) { fake.pictures++; keep(p); return fake.arm_picture; }
#endif
