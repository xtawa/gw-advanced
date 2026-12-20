
/*
 * Copyright (c) 2018 Park Bumgyu, Samsung Electronics Co., Ltd <bumgyu.park@samsung.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 */

#ifndef __EXYNOS_CPUPM_H
#define __EXYNOS_CPUPM_H __FILE__

/* power mode types, the "type" property of the cpupm nodes (as in 5.15) */
enum {
	POWERMODE_TYPE_CLUSTER = 0,
	POWERMODE_TYPE_DSU,
	POWERMODE_TYPE_SYSTEM,
	POWERMODE_TYPE_END,
};

struct cpuidle_device;
struct cpumask;

#ifdef CONFIG_EXYNOS_CPUPM
extern void exynos_update_ip_idle_status(int index, int idle);
extern int exynos_get_idle_ip_index(const char *name);
extern void disable_power_mode(int cpu, int type);
extern void enable_power_mode(int cpu, int type);
extern int exynos_cpu_pm_enter(int cpu, int index);
extern void exynos_cpu_pm_exit(int cpu, int cancel);
extern int exynos_cpupm_idle_enter(struct cpuidle_device *dev, int state);
extern void exynos_cpupm_idle_exit(struct cpuidle_device *dev, int ret);
extern void update_pm_allowed_mask(const struct cpumask *mask);
extern void update_idle_allowed_mask(const struct cpumask *mask);
#else
static inline void exynos_update_ip_idle_status(int index, int idle) { return; }
static inline int exynos_get_idle_ip_index(const char *name) { return 0; }
static inline void disable_power_mode(int cpu, int type) { return; }
static inline void enable_power_mode(int cpu, int type) { return; }
static inline int exynos_cpu_pm_enter(int cpu, int index) { return 0; }
static inline void exynos_cpu_pm_exit(int cpu, int cancel) { return; }
static inline int exynos_cpupm_idle_enter(struct cpuidle_device *dev, int state) { return state; }
static inline void exynos_cpupm_idle_exit(struct cpuidle_device *dev, int ret) { }
static inline void update_pm_allowed_mask(const struct cpumask *mask) { }
static inline void update_idle_allowed_mask(const struct cpumask *mask) { }
#endif

struct fix_idle_ip {
	/* name of fix-idle-ip */
	const char		*name;
	/* register index of fix-idle-ip */
	unsigned int		reg_index;
	/* non-idle count for cpuidle-profiler */
	unsigned int		count;
};

struct idle_ip {
	/* list of idle-ip */
	struct list_head	list;
	/* name of idle-ip */
	const char		*name;
	/* identity of idle-ip */
	unsigned int		index;
	/* non-idle count for cpuidle-profiler */
	unsigned int		count;
};

#ifdef CONFIG_SMP
extern DEFINE_PER_CPU(bool, pending_ipi);
static inline bool is_IPI_pending(const struct cpumask *mask)
{
	unsigned int cpu;

	for_each_cpu_and(cpu, cpu_online_mask, mask) {
		if (per_cpu(pending_ipi, cpu))
			return true;
	}
	return false;
}
#else
static inline bool is_IPI_pending(const struct cpumask *mask)
{
	return false;
}
#endif

#endif /* __EXYNOS_CPUPM_H */
