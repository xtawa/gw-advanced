/*
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * Copyright (C) 2013 ARM Limited
 *
 * Author: Will Deacon <will.deacon@arm.com>
 */

#define pr_fmt(fmt) "psci: " fmt

#include <linux/init.h>
#include <linux/of.h>
#include <linux/smp.h>
#include <linux/delay.h>
#include <linux/psci.h>
#include <linux/mm.h>

#include <uapi/linux/psci.h>

#include <asm/compiler.h>
#include <asm/cpu_ops.h>
#include <asm/errno.h>
#include <asm/mmu_context.h>
#include <asm/smp_plat.h>

#include "cpu-reset.h"

static int __init cpu_psci_cpu_init(unsigned int cpu)
{
	return 0;
}

static int __init cpu_psci_cpu_prepare(unsigned int cpu)
{
	if (!psci_ops.cpu_on) {
		pr_err("no cpu_on method, not booting CPU%d\n", cpu);
		return -ENODEV;
	}

	return 0;
}

#ifdef CONFIG_HOTPLUG_CPU
/*
 * With bootloader rev2 (R870XXS2JZG3) PSCI CPU_OFF returns PSCI_SUCCESS
 * instead of powering the core down, while AFFINITY_INFO already reports
 * it as off; a later CPU_ON then does not start it either. Such a core
 * parks in cpu_psci_cpu_die() and is released from here; it then restarts
 * through secondary_entry with the MMU off, like a core started by CPU_ON.
 * If a parked core does not answer (it lost power, e.g. in system
 * suspend), CPU_ON is used.
 */
static unsigned long psci_parked[NR_CPUS];
static unsigned long psci_release[NR_CPUS];

static bool cpu_psci_release_parked(unsigned int cpu)
{
	int i;

	if (!READ_ONCE(psci_parked[cpu]))
		return false;

	WRITE_ONCE(psci_release[cpu], 1);
	dsb(sy);
	/* a pending interrupt ends WFI even with interrupts masked */
	smp_send_reschedule(cpu);

	/* the parked core clears psci_parked[] before it restarts */
	for (i = 0; i < 1000; i++) {
		if (!READ_ONCE(psci_parked[cpu]))
			return true;
		udelay(10);
	}

	WRITE_ONCE(psci_release[cpu], 0);
	WRITE_ONCE(psci_parked[cpu], 0);
	pr_info("CPU%d: parked core did not answer, using CPU_ON\n", cpu);
	return false;
}
#else
static bool cpu_psci_release_parked(unsigned int cpu)
{
	return false;
}
#endif

static int cpu_psci_cpu_boot(unsigned int cpu)
{
	int err;

	if (cpu_psci_release_parked(cpu))
		return 0;

	err = psci_ops.cpu_on(cpu_logical_map(cpu),
			      __pa_function(secondary_entry));
	if (err)
		pr_err("failed to boot CPU%d (%d)\n", cpu, err);

	return err;
}

#ifdef CONFIG_HOTPLUG_CPU
static int cpu_psci_cpu_disable(unsigned int cpu)
{
	/* Fail early if we don't have CPU_OFF support */
	if (!psci_ops.cpu_off)
		return -EOPNOTSUPP;

	/* Trusted OS will deny CPU_OFF */
	if (psci_tos_resident_on(cpu))
		return -EPERM;

	return 0;
}

static void cpu_psci_cpu_die(unsigned int cpu)
{
	int ret;
	/*
	 * There are no known implementations of PSCI actually using the
	 * power state field, pass a sensible default for now.
	 */
	u32 state = PSCI_POWER_STATE_TYPE_POWER_DOWN <<
		    PSCI_0_2_POWER_STATE_TYPE_SHIFT;

	ret = psci_ops.cpu_off(state);

	/* see cpu_psci_release_parked() */
	if (ret == 0) {
		WRITE_ONCE(psci_parked[cpu], 1);
		dsb(sy);
		while (!READ_ONCE(psci_release[cpu]))
			wfi();
		WRITE_ONCE(psci_release[cpu], 0);
		WRITE_ONCE(psci_parked[cpu], 0);
		dsb(sy);
		cpu_soft_restart(__pa_function(secondary_entry), 0, 0, 0);
	}
}

static int cpu_psci_cpu_kill(unsigned int cpu)
{
	int err;
	unsigned long start, end;

	if (!psci_ops.affinity_info)
		return 0;
	/*
	 * cpu_kill could race with cpu_die and we can
	 * potentially end up declaring this cpu undead
	 * while it is dying. So, try again a few times.
	 */

	start = jiffies;
	end = start + msecs_to_jiffies(100);
	do {
		err = psci_ops.affinity_info(cpu_logical_map(cpu), 0);
		if (err == PSCI_0_2_AFFINITY_LEVEL_OFF) {
			pr_info("CPU%d killed (polled %d ms)\n", cpu,
				jiffies_to_msecs(jiffies - start));
			return 0;
		}

		usleep_range(100, 1000);
	} while (time_before(jiffies, end));

	pr_warn("CPU%d may not have shut down cleanly (AFFINITY_INFO reports %d)\n",
			cpu, err);
	return -ETIMEDOUT;
}
#endif

const struct cpu_operations cpu_psci_ops = {
	.name		= "psci",
#ifdef CONFIG_CPU_IDLE
	.cpu_init_idle	= psci_cpu_init_idle,
	.cpu_suspend	= psci_cpu_suspend_enter,
#endif
	.cpu_init	= cpu_psci_cpu_init,
	.cpu_prepare	= cpu_psci_cpu_prepare,
	.cpu_boot	= cpu_psci_cpu_boot,
#ifdef CONFIG_HOTPLUG_CPU
	.cpu_disable	= cpu_psci_cpu_disable,
	.cpu_die	= cpu_psci_cpu_die,
	.cpu_kill	= cpu_psci_cpu_kill,
#endif
};

