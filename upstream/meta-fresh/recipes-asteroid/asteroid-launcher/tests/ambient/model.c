/* The real library in front of the model of the kernel from its own tests */
#include "tests/kernel.h"

int model_take(const struct aod_picture *picture)
{
	int e = aod_offload_check(picture);

	if (!e)
		e = aod_offload_arm_picture(picture);
	if (!e) {
		doze_suspend();
		assert(aod_offload_running());
		wake();
	}
	aod_offload_disarm();
	return e;
}
