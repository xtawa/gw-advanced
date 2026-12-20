/*
 * Copyright (c) 2018 Park Bumgyu, Samsung Electronics Co., Ltd <bumgyu.park@samsung.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * Exynos CPU Power Management driver implementation
 */

/*
 * This is the 5.15 exynos-cpupm driver (SM-R870, R870XXS2JYL6) adapted to
 * the 4.19 kernel. The EL3 and APM firmware of bootloader rev2 was built for
 * the 5.15 driver, so the C2/CPD/SICD handling below follows it. Differences
 * forced by the 4.19 kernel:
 *
 * - 4.19 has no vendor hooks. android_vh_cpu_idle_enter/exit became
 *   exynos_cpupm_idle_enter/exit(), called by drivers/cpuidle/cpuidle-exynos64.c
 *   around cpu_pm_enter()/cpu_pm_exit() in the same order as 5.15.
 * - SMC_CMD_CPUPM_ENABLE is sent at the end of probe, as in 5.15, with
 *   cpuidle paused around it (see cpupm_el3_enable()).
 * - The idle-ip API keeps its 4.19 form (exynos_get_idle_ip_index() without
 *   io_cc, fix-idle-ip), since 4.19 drivers and the cpuidle profiler use it.
 * - SICD enter/exit is announced on the 4.19 exynos_pm notifier chain
 *   (exynos-powermode.c), where the 4.19 UART and I2C drivers listen.
 * - The 4.19 /sys/power/cpupm interface (mode switches, idle_ip_list,
 *   sicd_block_jig) is kept next to the 5.15 one.
 * - Time in the idle path is read with ktime_get_mono_fast_ns(): on 4.19 the
 *   suspend-to-idle loop runs cpuidle with timekeeping suspended.
 */

#include <linux/cpumask.h>
#include <linux/slab.h>
#include <linux/tick.h>
#include <linux/cpu.h>
#include <linux/cpuhotplug.h>
#include <linux/cpu_pm.h>
#include <linux/cpuidle.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/sched/clock.h>
#include <linux/smc.h>
#include <linux/timekeeping.h>
#include <linux/workqueue.h>
#include <linux/cpuidle_profiler.h>

#include <trace/events/ipi.h>

#include <soc/samsung/exynos-cpupm.h>
#include <soc/samsung/exynos-powermode.h>
#include <soc/samsung/exynos-pmu.h>
#include <soc/samsung/exynos-pm.h>
#include <soc/samsung/cal-if.h>
#include <soc/samsung/debug-snapshot.h>

#if defined(CONFIG_SEC_PM) && defined(CONFIG_MUIC_NOTIFIER)
#include <linux/muic/muic.h>
#include <linux/muic/muic_notifier.h>
#if defined(CONFIG_PDIC_NOTIFIER)
#include <linux/usb/typec/common/pdic_notifier.h>
#endif /* CONFIG_PDIC_NOTIFIER */
#if defined(CONFIG_CCIC_NOTIFIER)
#include <linux/ccic/ccic_notifier.h>
#endif /* CONFIG_CCIC_NOTIFIER */
#endif /* CONFIG_SEC_PM && CONFIG_MUIC_NOTIFIER */

/*
 * State of CPUPM objects
 * All CPUPM objects have 2 states, BUSY and IDLE.
 *
 * @BUSY
 * a state in which the power domain referred to by the object is turned on.
 *
 * @IDLE
 * a state in which the power domain referred to by the object is turned off.
 * However, the power domain is not necessarily turned off even if the object
 * is in IDLE state because the cpu may be booting or executing power off
 * sequence.
 */
enum {
	CPUPM_STATE_BUSY = 0,
	CPUPM_STATE_IDLE,
};

/* Length of power mode name */
#define NAME_LEN	32

/* CPUPM statistics */
struct cpupm_stats {
	/* count of power mode entry */
	unsigned int entry_count;

	/* count of power mode entry cancllations */
	unsigned int cancel_count;

	/* power mode residency time */
	s64 residency_time;

	/* time entered power mode */
	ktime_t entry_time;
};

struct wakeup_mask {
	int mask_reg_offset;
	int stat_reg_offset;
	int mask;
};

/* wakeup mask configuration for system idle */
struct wakeup_mask_config {
	int num_wakeup_mask;
	struct wakeup_mask *wakeup_masks;

	int num_eint_wakeup_mask;
	int *eint_wakeup_mask_reg_offset;
};
static struct wakeup_mask_config *wm_config;

/*
 * Power modes
 * In CPUPM, power mode controls the power domain consisting of cpu and enters
 * the power mode by cpuidle. Basically, to enter power mode, all cpus in power
 * domain must be in IDLE state, and sleep length of cpus must be smaller than
 * target_residency.
 */
struct power_mode {
	/* name of power mode, it is declared in device tree */
	char		name[NAME_LEN];

	/* id of this power mode, used by the 4.19 cpuidle profiler */
	int		id;

	/* power mode state, BUSY or IDLE */
	int		state;

	/* sleep length criterion of cpus to enter power mode */
	int		target_residency;

	/* type according to range of power domain */
	int		type;

	/* index of cal, for POWERMODE_TYPE_CLUSTER */
	int		cal_id;

	/* cpus belonging to the power domain */
	struct cpumask	siblings;

	/*
	 * Among siblings, the cpus that can enter the power mode.
	 * Due to H/W constraint, only certain cpus need to enter power mode.
	 */
	struct cpumask	entry_allowed;

	/* disable count */
	atomic_t	disable;

	/*
	 * device attribute for sysfs,
	 * it supports for enabling or disabling this power mode
	 */
	struct device_attribute	attr;

	/* the same switch in the 4.19 /sys/power/cpupm directory */
	struct kobj_attribute	kattr;

	/* user's request for enabling/disabling power mode */
	bool		user_request;

	/* list of power mode */
	struct list_head	list;

	/* CPUPM statistics */
	struct cpupm_stats	stat;
	struct cpupm_stats	stat_snapshot;

	/* mode deferred */
	bool		deferred;
};

static LIST_HEAD(mode_list);

/*
 * Main struct of CPUPM
 * Each cpu has its own data structure and main purpose of this struct is to
 * manage the state of the cpu and the power modes containing the cpu.
 */
struct exynos_cpupm {
	/* cpu state, BUSY or IDLE */
	int			state;

	/* CPU statistics */
	struct cpupm_stats	stat[CPUIDLE_STATE_MAX];
	struct cpupm_stats	stat_snapshot[CPUIDLE_STATE_MAX];
	int			entered_state;

	/* array to manage the power mode that contains the cpu */
	struct power_mode *	modes[POWERMODE_TYPE_END];

	/* hotplug flag */
	bool			hotplug;

	/* next timer event at idle entry (cpu_next_event in 5.15) */
	ktime_t			next_event;

	/* an IPI is raised and not yet handled (cpu_ipi_pending in 5.15) */
	int			ipi_pending;
};

static DEFINE_PER_CPU(struct exynos_cpupm, cpupm);
static int cpuidle_state_max;

static struct delayed_work deferred_work;

/* probe is done, the idle hooks may use the power modes */
static bool cpupm_probed;

/* SMC_CMD_CPUPM_ENABLE was sent, EL3 accepts C2 */
static bool el3_enabled;

static void do_nothing(void *unused) { }

/* CLOCK_MONOTONIC, also usable while timekeeping is suspended */
static inline ktime_t cpupm_now(void)
{
	return ns_to_ktime(ktime_get_mono_fast_ns());
}

/******************************************************************************
 *                                  IDLE_IP                                   *
 ******************************************************************************/
#define PMU_IDLE_IP			0x03E0

#define IDLE_IP_MAX			64
#define FIX_IDLE_IP_MAX			32

static DEFINE_SPINLOCK(idle_ip_list_lock);
static DEFINE_SPINLOCK(idle_ip_bit_field_lock);
static unsigned long long idle_ip_bit_field;

/*
 * list head of idle-ip
 */
LIST_HEAD(idle_ip_list);

static int fix_idle_ip_count;

/*
 * array of fix-idle-ip
 */
struct fix_idle_ip fix_idle_ip_arr[FIX_IDLE_IP_MAX];

static int get_index_last_entry(struct list_head *head)
{
	struct idle_ip *ip;

	if (list_empty(head))
		return -1;

	ip = list_last_entry(head, struct idle_ip, list);

	return ip->index;
}

static bool check_fix_idle_ip(void)
{
	unsigned int val, mask;

	if (fix_idle_ip_count <= 0)
		return false;

	exynos_pmu_read(PMU_IDLE_IP, &val);
	/*
	 * Up to 32 fix-idle-ip are supported.
	 * HW register value is
	 * 			== 0, it means non-idle.
	 * 			== 1, it means idle.
	 */
	mask = (1 << fix_idle_ip_count) - 1;
	val = ~val & mask;
	if (val) {
		cpuidle_profile_fix_idle_ip(val, fix_idle_ip_count);

		return true;
	}

	return false;
}

static bool check_idle_ip(void)
{
	unsigned long flags;

	spin_lock_irqsave(&idle_ip_bit_field_lock, flags);

	if (idle_ip_bit_field) {
		cpuidle_profile_idle_ip(idle_ip_bit_field);
		spin_unlock_irqrestore(&idle_ip_bit_field_lock, flags);

		return true;
	}
	spin_unlock_irqrestore(&idle_ip_bit_field_lock, flags);

	return check_fix_idle_ip();
}

/*
 * 5.15 skips the IPs without IO coherency for the DSU mode. The 4.19 idle-ip
 * API has no io_cc information, so every IP counts for every mode.
 */
static bool ip_busy(struct power_mode *mode)
{
	return check_idle_ip();
}

/*
 * @ip_index: index of idle-ip
 * @idle: idle status, (idle == 0)non-idle or (idle == 1)idle
 */
void exynos_update_ip_idle_status(int ip_index, int idle)
{
	unsigned long flags;
	unsigned long long val = 1;

	if (ip_index < 0 || ip_index > get_index_last_entry(&idle_ip_list))
		return;

	spin_lock_irqsave(&idle_ip_bit_field_lock, flags);
	if (idle)
		idle_ip_bit_field &= ~(val << ip_index);
	else
		idle_ip_bit_field |= (val << ip_index);
	spin_unlock_irqrestore(&idle_ip_bit_field_lock, flags);
}

int exynos_get_idle_ip_index(const char *ip_name)
{
	struct idle_ip *ip;
	int ip_index;
	unsigned long flags;

	ip = kzalloc(sizeof(struct idle_ip), GFP_KERNEL);
	if (!ip) {
		pr_err("Faile to allocate idle_ip [failed %s].", ip_name);
		return -1;
	}

	spin_lock_irqsave(&idle_ip_list_lock, flags);
	ip_index = get_index_last_entry(&idle_ip_list) + 1;
	if (ip_index >= IDLE_IP_MAX) {
		spin_unlock_irqrestore(&idle_ip_list_lock, flags);
		pr_err("Up to 64 idle-ip can be supported[failed %s].", ip_name);
		goto free;
	}

	ip->name = ip_name;
	ip->index = ip_index;

	list_add_tail(&ip->list, &idle_ip_list);
	spin_unlock_irqrestore(&idle_ip_list_lock, flags);

	exynos_update_ip_idle_status(ip->index, 0);

	return ip->index;
free:
	kfree(ip);
	return -1;
}

/* fix-idle-ip names are read from the idle-ip child of the cpupm node */
static void fix_idle_ip_init(struct device_node *cpupm_dn)
{
	struct device_node *dn = of_get_child_by_name(cpupm_dn, "idle-ip");
	int i;
	const char *ip_name;

	if (!dn)
		return;

	fix_idle_ip_count = of_property_count_strings(dn, "fix-idle-ip");
	if (fix_idle_ip_count <= 0 || fix_idle_ip_count > FIX_IDLE_IP_MAX) {
		fix_idle_ip_count = 0;
		return;
	}

	for (i = 0; i < fix_idle_ip_count; i++) {
		of_property_read_string_index(dn, "fix-idle-ip", i, &ip_name);
		fix_idle_ip_arr[i].name = ip_name;
		fix_idle_ip_arr[i].reg_index = i;
	}
}

static ssize_t idle_ip_list_print(char *buf)
{
	struct idle_ip *ip;
	unsigned long flags;
	int i, ret = 0;

	for (i = 0; i < fix_idle_ip_count; i++)
		ret += scnprintf(buf + ret, PAGE_SIZE - ret, "[fix:%d] %s\n",
				fix_idle_ip_arr[i].reg_index,
				fix_idle_ip_arr[i].name);

	spin_lock_irqsave(&idle_ip_list_lock, flags);

	list_for_each_entry(ip, &idle_ip_list, list)
		ret += scnprintf(buf + ret, PAGE_SIZE - ret, "[%d] %s\n",
				ip->index, ip->name);

	spin_unlock_irqrestore(&idle_ip_list_lock, flags);

	return ret;
}

/******************************************************************************
 *                               CPUPM profiler                               *
 ******************************************************************************/
static ktime_t cpupm_init_time;
static void cpupm_profile_begin(struct cpupm_stats *stat, ktime_t now)
{
	stat->entry_time = now;
	stat->entry_count++;
}

static void
cpupm_profile_end(struct cpupm_stats *stat, int cancel, ktime_t now)
{
	if (!stat->entry_time)
		return;

	if (cancel) {
		stat->cancel_count++;
		return;
	}

	stat->residency_time +=
		ktime_to_us(ktime_sub(now, stat->entry_time));
	stat->entry_time = 0;
}

static int profiling;
static ktime_t profile_time;

/*
 * The IDLE-IP part of the 5.15 statistics is left out: the 4.19 cpuidle
 * profiler keeps the idle-ip statistics.
 */
static ssize_t show_stats(char *buf, bool profile)
{
	struct exynos_cpupm *pm;
	struct power_mode *mode;
	struct cpupm_stats *stat;
	s64 total;
	int i, cpu, ret = 0;

	if (profile && profiling)
		return scnprintf(buf, PAGE_SIZE, "Profile is ongoing\n");

	ret += scnprintf(buf + ret, PAGE_SIZE - ret,
			"format : [mode] [entry_count] [cancel_count] [time] [(ratio)]\n\n");

	total = profile ? ktime_to_us(profile_time)
			: ktime_to_us(ktime_sub(cpupm_now(), cpupm_init_time));
	if (total <= 0)
		total = 1;

	for (i = 0; i <= cpuidle_state_max; i++) {
		ret += scnprintf(buf + ret, PAGE_SIZE - ret, "[state%d]\n", i);
		for_each_possible_cpu(cpu) {
			pm = &per_cpu(cpupm, cpu);
			stat = profile ? pm->stat_snapshot : pm->stat;
			ret += scnprintf(buf + ret, PAGE_SIZE - ret,
					 "cpu%d %d %d %lld (%d%%)\n",
					 cpu,
					 stat[i].entry_count,
					 stat[i].cancel_count,
					 stat[i].residency_time,
					 (int)(stat[i].residency_time * 100 / total));
		}
		ret += scnprintf(buf + ret, PAGE_SIZE - ret, "\n");
	}

	list_for_each_entry(mode, &mode_list, list) {
		stat = profile ? &mode->stat_snapshot : &mode->stat;
		ret += scnprintf(buf + ret, PAGE_SIZE - ret,
				 "%-7s %d %d %lld (%d%%)\n",
				 mode->name,
				 stat->entry_count,
				 stat->cancel_count,
				 stat->residency_time,
				 (int)(stat->residency_time * 100 / total));
	}

	ret += scnprintf(buf + ret, PAGE_SIZE - ret, "\n");
	ret += scnprintf(buf + ret, PAGE_SIZE - ret, "(total %lldus)\n", total);

	return ret;
}

static ssize_t profile_show(struct device *dev,
				struct device_attribute *attr,
				char *buf)
{
	return show_stats(buf, true);
}

static ssize_t profile_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct exynos_cpupm *pm;
	struct power_mode *mode;
	int input, cpu, i;

	if (!sscanf(buf, "%d", &input))
		return -EINVAL;

	input = !!input;
	if (profiling == input)
		return count;

	profiling = input;

	if (!input)
		goto stop_profile;

	preempt_disable();
	smp_call_function(do_nothing, NULL, 1);
	preempt_enable();

	for_each_possible_cpu(cpu) {
		pm = &per_cpu(cpupm, cpu);
		for (i = 0; i <= cpuidle_state_max; i++)
			pm->stat_snapshot[i] = pm->stat[i];
	}

	list_for_each_entry(mode, &mode_list, list)
		mode->stat_snapshot = mode->stat;

	profile_time = cpupm_now();

	return count;

stop_profile:
#define delta(a, b)	(a = b - a)
#define field_delta(field)				\
	delta(mode->stat_snapshot.field, mode->stat.field);
#define state_delta(field)				\
	for (i = 0; i <= cpuidle_state_max; i++)	\
		delta(pm->stat_snapshot[i].field, pm->stat[i].field)

	preempt_disable();
	smp_call_function(do_nothing, NULL, 1);
	preempt_enable();

	for_each_possible_cpu(cpu) {
		pm = &per_cpu(cpupm, cpu);
		state_delta(entry_count);
		state_delta(cancel_count);
		state_delta(residency_time);
	}

	list_for_each_entry(mode, &mode_list, list) {
		field_delta(entry_count);
		field_delta(cancel_count);
		field_delta(residency_time);
	}

	profile_time = ktime_sub(cpupm_now(), profile_time);

	return count;
}

static ssize_t time_in_state_show(struct device *dev,
				struct device_attribute *attr,
				char *buf)
{
	return show_stats(buf, false);
}

static DEVICE_ATTR_RO(time_in_state);
static DEVICE_ATTR_RW(profile);

/******************************************************************************
 *                            CPU idle management                             *
 ******************************************************************************/
/* Macros for CPUPM state */
#define set_state_busy(object)		((object)->state = CPUPM_STATE_BUSY)
#define set_state_idle(object)		((object)->state = CPUPM_STATE_IDLE)
#define check_state_busy(object)	((object)->state == CPUPM_STATE_BUSY)
#define check_state_idle(object)	((object)->state == CPUPM_STATE_IDLE)
#define valid_powermode(type)		((type >= 0) && (type < POWERMODE_TYPE_END))
/*
 * State of each cpu is managed by a structure declared by percpu, so there
 * is no need for protection for synchronization. However, when entering
 * the power mode, it is necessary to set the critical section to check the
 * state of cpus in the power domain, cpupm_lock is used for it.
 */
static DEFINE_SPINLOCK(cpupm_lock);

static void awake_cpus(const struct cpumask *cpus)
{
	int cpu;

	for_each_cpu_and(cpu, cpus, cpu_online_mask)
		smp_call_function_single(cpu, do_nothing, NULL, 1);
}

/*
 * disable_power_mode/enable_power_mode
 * It provides "disable" function to enable/disable power mode as required by
 * user or device driver. To handle multiple disable requests, it use the
 * atomic disable count, and disable the mode that contains the given cpu.
 */
static void __disable_power_mode(struct power_mode *mode)
{
	/*
	 * There are no entry allowed cpus, it means that mode is
	 * disabled, skip awaking cpus.
	 */
	if (cpumask_empty(&mode->entry_allowed))
		return;

	/*
	 * The first disable request wakes the cpus to exit power mode
	 */
	if (atomic_inc_return(&mode->disable) == 1)
		awake_cpus(&mode->siblings);
}

static void __enable_power_mode(struct power_mode *mode)
{
	atomic_dec(&mode->disable);
	awake_cpus(&mode->siblings);
}

static void control_power_mode(int cpu, int type, bool enable)
{
	struct exynos_cpupm *pm;
	struct power_mode *mode;

	if (!valid_powermode(type))
		return;

	pm = &per_cpu(cpupm, cpu);
	mode = pm->modes[type];
	if (mode == NULL)
		return;

	if (enable)
		__enable_power_mode(mode);
	else
		__disable_power_mode(mode);
}

void disable_power_mode(int cpu, int type)
{
	control_power_mode(cpu, type, false);
}
EXPORT_SYMBOL_GPL(disable_power_mode);

void enable_power_mode(int cpu, int type)
{
	control_power_mode(cpu, type, true);
}
EXPORT_SYMBOL_GPL(enable_power_mode);

struct cpumask pm_allowed_mask;
void update_pm_allowed_mask(const struct cpumask *mask)
{
	cpumask_copy(&pm_allowed_mask, mask);
}
EXPORT_SYMBOL_GPL(update_pm_allowed_mask);

struct cpumask idle_allowed_mask;
void update_idle_allowed_mask(const struct cpumask *mask)
{
	cpumask_copy(&idle_allowed_mask, mask);
}
EXPORT_SYMBOL_GPL(update_idle_allowed_mask);

static s64 get_sleep_length(int cpu, ktime_t now)
{
	ktime_t next_event = per_cpu(cpupm, cpu).next_event;

	return ktime_to_us(ktime_sub(next_event, now));
}

static inline int ipi_pending(int cpu)
{
	return per_cpu(cpupm, cpu).ipi_pending;
}

static int cpus_busy(int target_residency, const struct cpumask *cpus)
{
	int cpu;
	ktime_t now = cpupm_now();

	/*
	 * If there is even one cpu which is not in POWERDOWN state or has
	 * the smaller sleep length than target_residency, CPUPM regards
	 * it as BUSY.
	 */
	for_each_cpu_and(cpu, cpu_online_mask, cpus) {
		struct exynos_cpupm *pm = &per_cpu(cpupm, cpu);

		if (check_state_busy(pm))
			return -EBUSY;

		if (get_sleep_length(cpu, now) < target_residency)
			return -EBUSY;

		if (ipi_pending(cpu))
			return -EBUSY;
	}

	return 0;
}

static int cpus_last_core_detecting(int request_cpu, const struct cpumask *cpus)
{
	int cpu;

	for_each_cpu_and(cpu, cpu_online_mask, cpus) {
		if (cpu == request_cpu)
			continue;

		if (cal_is_lastcore_detecting(cpu))
			return -EBUSY;
	}

	return 0;
}

#define BOOT_CPU	0
static int cluster_busy(void)
{
	int cpu;
	struct power_mode *mode = NULL;

	for_each_online_cpu(cpu) {
		if (mode && cpumask_test_cpu(cpu, &mode->siblings))
			continue;

		mode = per_cpu(cpupm, cpu).modes[POWERMODE_TYPE_CLUSTER];
		if (mode == NULL)
			continue;

		if (cpumask_test_cpu(BOOT_CPU, &mode->siblings))
			continue;

		if (check_state_busy(mode))
			return 1;
	}

	return 0;
}

static bool system_busy(struct power_mode *mode)
{
	if (mode->type < POWERMODE_TYPE_DSU)
		return false;

	if (cluster_busy())
		return true;

	if (ip_busy(mode))
		return true;

	return false;
}

#if defined(CONFIG_SEC_PM) && defined(CONFIG_MUIC_NOTIFIER)
static bool sicd_block_jig = true; /* blocking SICD by jig */
static bool jig_is_attached;
static bool is_jig_attached(void)
{
	if (sicd_block_jig && jig_is_attached)
		return true;

	return false;
}

static ssize_t show_sicd_block_jig(struct kobject *kobj,
				     struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "sicd_block_jig: %d\n",
			 (int)sicd_block_jig);
}

static ssize_t store_sicd_block_jig(struct kobject *kobj,
				      struct kobj_attribute *attr, const char *buf,
				      size_t count)
{
	int input;

	if (!sscanf(buf, "%1d", &input))
		return -EINVAL;

	sicd_block_jig = !!input;

	return count;
}

static struct kobj_attribute sicd_block_jig_attr =
	__ATTR(sicd_block_jig, 0644, show_sicd_block_jig, store_sicd_block_jig);
#else
static inline bool is_jig_attached(void) { return false; }
#endif /* CONFIG_SEC_PM && CONFIG_MUIC_NOTIFIER */

/*
 * In order to enter the power mode, the following conditions must be met:
 * 1. power mode should not be disabled
 * 2. the cpu attempting to enter must be a cpu that is allowed to enter the
 *    power mode.
 */
static bool entry_allow(int cpu, struct power_mode *mode)
{
	if (atomic_read(&mode->disable))
		return false;

	if (mode->type == POWERMODE_TYPE_CLUSTER && !cpumask_test_cpu(cpu, &pm_allowed_mask))
		return false;

	if (!cpumask_test_cpu(cpu, &mode->entry_allowed))
		return false;

	if (cpus_busy(mode->target_residency, &mode->siblings))
		return false;

	if (cpus_last_core_detecting(cpu, &mode->siblings))
		return false;

	if (system_busy(mode))
		return false;

	/*
	 * 5.15 disables the SYSTEM and DSU modes while a JIG is attached;
	 * 4.19 checks it here, so that sicd_block_jig keeps working.
	 */
	if (mode->type >= POWERMODE_TYPE_DSU && is_jig_attached())
		return false;

	return true;
}

extern u32 exynos_eint_wake_mask_array[3];
static void set_wakeup_mask(void)
{
	int i;

	if (unlikely(!wm_config)) {
		WARN_ONCE(1, "no wakeup mask information\n");
		return;
	}

	for (i = 0; i < wm_config->num_wakeup_mask; i++) {
		exynos_pmu_write(wm_config->wakeup_masks[i].stat_reg_offset, 0);
		exynos_pmu_write(wm_config->wakeup_masks[i].mask_reg_offset,
				wm_config->wakeup_masks[i].mask);
	}

	for (i = 0; i < wm_config->num_eint_wakeup_mask; i++)
		exynos_pmu_write(wm_config->eint_wakeup_mask_reg_offset[i],
				exynos_eint_wake_mask_array[i]);
}

static void cluster_disable(struct power_mode *mode)
{
	cal_cluster_disable(mode->cal_id);
}

static void cluster_enable(struct power_mode *mode)
{
	cal_cluster_enable(mode->cal_id);
}

/*
 * 5.15 sends SICD_ENTER/EXIT and DSUPD_ENTER/EXIT on its own cpupm notifier
 * chain. The 4.19 listeners (UART, I2C) are on the exynos_pm chain, which
 * knows SICD only; 4.19 has no DSUPD listener.
 */
static bool system_disabled;
static int system_disable(struct power_mode *mode)
{
	if (mode->type == POWERMODE_TYPE_DSU)
		acpm_noti_dsu_cpd(true);
	else
		acpm_noti_dsu_cpd(false);

	if (system_disabled)
		return 0;

	if (mode->type == POWERMODE_TYPE_SYSTEM) {
		if (unlikely(exynos_pm_notify(SICD_ENTER))) {
			exynos_pm_notify(SICD_EXIT);
			return -EBUSY;
		}
	}

	set_wakeup_mask();
	cal_pm_enter(mode->cal_id);
	system_disabled = 1;

	return 0;
}

static void system_enable(struct power_mode *mode, int cancel)
{
	if (!system_disabled)
		return;

	acpm_noti_dsu_cpd(false);

	if (cancel)
		cal_pm_earlywakeup(mode->cal_id);
	else
		cal_pm_exit(mode->cal_id);

	if (mode->type == POWERMODE_TYPE_SYSTEM)
		exynos_pm_notify(SICD_EXIT);

	system_disabled = 0;
}

static void enter_power_mode(int cpu, struct power_mode *mode, ktime_t now)
{
	switch (mode->type) {
	case POWERMODE_TYPE_CLUSTER:
		cluster_disable(mode);
		break;
	case POWERMODE_TYPE_DSU:
	case POWERMODE_TYPE_SYSTEM:
		if (system_disable(mode))
			return;
		break;
	}

	dbg_snapshot_cpuidle(mode->name, 0, 0, DSS_FLAG_IN);
	set_state_idle(mode);

	cpupm_profile_begin(&mode->stat, now);
	cpuidle_profile_group_idle_enter(mode->id);
}

static void exit_power_mode(int cpu, struct power_mode *mode, int cancel, ktime_t now)
{
	cpuidle_profile_group_idle_exit(mode->id, cancel);
	cpupm_profile_end(&mode->stat, cancel, now);

	/*
	 * Configure settings to exit power mode. This is executed by the
	 * first cpu exiting from power mode.
	 */
	set_state_busy(mode);
	dbg_snapshot_cpuidle(mode->name, 0, 0, DSS_FLAG_OUT);

	switch (mode->type) {
	case POWERMODE_TYPE_CLUSTER:
		cluster_enable(mode);
		break;
	case POWERMODE_TYPE_DSU:
	case POWERMODE_TYPE_SYSTEM:
		system_enable(mode, cancel);
		break;
	}
}

/*
 * exynos_cpupm_enter/exit() are called by exynos_cpupm_idle_enter/exit()
 * (android_vh_cpu_idle_enter/exit() in 5.15) to handle platform specific
 * configuration to control cpu power domain.
 */
static void exynos_cpupm_enter(int cpu, ktime_t now)
{
	struct exynos_cpupm *pm;
	int i;

	spin_lock(&cpupm_lock);

	pm = &per_cpu(cpupm, cpu);

	/* Configure PMUCAL to power down core */
	cal_cpu_disable(cpu);

	/* Set cpu state to IDLE */
	set_state_idle(pm);

	/* Try to enter power mode */
	for (i = 0; i < POWERMODE_TYPE_END; i++) {
		struct power_mode *mode = pm->modes[i];

		if (mode == NULL)
			continue;

		if (entry_allow(cpu, mode))
			enter_power_mode(cpu, mode, now);
	}

	spin_unlock(&cpupm_lock);
}

static void exynos_cpupm_exit(int cpu, int cancel, ktime_t now)
{
	struct exynos_cpupm *pm;
	int i;

	spin_lock(&cpupm_lock);
	pm = &per_cpu(cpupm, cpu);

	/* Make settings to exit from mode */
	for (i = 0; i < POWERMODE_TYPE_END; i++) {
		struct power_mode *mode = pm->modes[i];

		if (mode == NULL)
			continue;

		if (check_state_idle(mode))
			exit_power_mode(cpu, mode, cancel, now);
	}

	/* Set cpu state to BUSY */
	set_state_busy(pm);

	/* Configure PMUCAL to power up core */
	cal_cpu_enable(cpu);

	spin_unlock(&cpupm_lock);
}

/*
 * 4.19 interface of the old driver: the power modes are entered and left
 * as above and no PSCI power state bits are returned, the PSCI state stays
 * the one of the cpuidle state.
 */
int exynos_cpu_pm_enter(int cpu, int index)
{
	per_cpu(cpupm, cpu).next_event = *get_next_event_cpu(cpu);
	exynos_cpupm_enter(cpu, cpupm_now());

	return index;
}

void exynos_cpu_pm_exit(int cpu, int cancel)
{
	exynos_cpupm_exit(cpu, cancel, cpupm_now());
}

/******************************************************************************
 *			mode deferred control				      *
 ******************************************************************************/
#define BOOT_LOCK_TIME_MS	40000
static void deferred_work_fn(struct work_struct *work)
{
	struct power_mode *mode;

	list_for_each_entry(mode, &mode_list, list) {
		if (mode->deferred) {
			__enable_power_mode(mode);
			pr_info("%s: [%s] deferred done", __func__, mode->name);
		}
	}
}

/*
 * 5.15 disables the deferred modes and schedules their enabling at the end
 * of probe, right after SMC_CMD_CPUPM_ENABLE. Here the modes are disabled
 * at probe and the 40 s countdown starts when the SMC is sent.
 */
static void deferred_init(void)
{
	struct power_mode *mode;

	list_for_each_entry(mode, &mode_list, list) {
		if (mode->deferred) {
			__disable_power_mode(mode);
			pr_info("%s: [%s] deferred start", __func__, mode->name);
		}
	}

	INIT_DELAYED_WORK(&deferred_work, deferred_work_fn);
}

static void deferred_start(void)
{
	schedule_delayed_work(&deferred_work, msecs_to_jiffies(BOOT_LOCK_TIME_MS));
}

/******************************************************************************
 *                          EL3 notification (CPUPM_ENABLE)                   *
 ******************************************************************************/
/*
 * EL3 refuses C2 (and CPU_OFF does not power a core down) until
 * SMC_CMD_CPUPM_ENABLE. 5.15 sends it at the end of probe
 * (notify_cpupm_init_to_el3()), and so does this driver. cpuidle is paused
 * around the SMC, so that no cpu is inside a power down sequence while it
 * runs; afterwards C2 is allowed and the 40 s countdown of the deferred
 * power modes (SICD) starts. Until then cpuidle uses WFI only.
 *
 * The state is in /sys/module/exynos_cpupm/parameters/el3_enable; writing 1
 * sends the SMC if it has not been sent yet, writing 0 is refused.
 */
static DEFINE_MUTEX(el3_enable_lock);

static void cpupm_el3_enable(void)
{
	int ret;

	mutex_lock(&el3_enable_lock);
	if (el3_enabled) {
		mutex_unlock(&el3_enable_lock);
		return;
	}

	cpuidle_pause_and_lock();
	/* 0 : Disable 1 : Enable for the second argument*/
	ret = exynos_smc(SMC_CMD_CPUPM_ENABLE, 1, 0, 0);
	WRITE_ONCE(el3_enabled, true);
	cpuidle_resume_and_unlock();

	deferred_start();
	mutex_unlock(&el3_enable_lock);

	pr_info("exynos-cpupm: CPUPM_ENABLE sent to EL3 (ret %d)\n", ret);
}

static int el3_enable_set(const char *val, const struct kernel_param *kp)
{
	bool enable;
	int ret;

	ret = kstrtobool(val, &enable);
	if (ret)
		return ret;

	if (!enable)
		return -EINVAL;

	if (!READ_ONCE(cpupm_probed))
		return -ENODEV;

	cpupm_el3_enable();

	return 0;
}

static const struct kernel_param_ops el3_enable_ops = {
	.set = el3_enable_set,
	.get = param_get_bool,
};
module_param_cb(el3_enable, &el3_enable_ops, &el3_enabled, 0644);
MODULE_PARM_DESC(el3_enable, "write 1 to send SMC_CMD_CPUPM_ENABLE and allow C2");

/******************************************************************************
 *                               sysfs interface                              *
 ******************************************************************************/
static ssize_t debug_net_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	int cpu, ret = 0;

	for_each_online_cpu(cpu)
		ret += scnprintf(buf + ret, PAGE_SIZE - ret, "[cpu%d] %lld\n",
				cpu, per_cpu(cpupm, cpu).next_event);

	return ret;
}
static DEVICE_ATTR_RO(debug_net);

static ssize_t debug_ipip_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	int cpu, ret = 0;

	for_each_online_cpu(cpu)
		ret += scnprintf(buf + ret, PAGE_SIZE - ret, "[cpu%d] %d\n",
				cpu, per_cpu(cpupm, cpu).ipi_pending);

	return ret;
}
static DEVICE_ATTR_RO(debug_ipip);

static ssize_t idle_ip_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	return idle_ip_list_print(buf);
}
static DEVICE_ATTR_RO(idle_ip);

static ssize_t __power_mode_show(struct power_mode *mode, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%s\n",
			 atomic_read(&mode->disable) > 0 ? "disabled" : "enabled");
}

static ssize_t __power_mode_store(struct power_mode *mode, const char *buf,
		size_t count)
{
	unsigned int val;

	if (!sscanf(buf, "%u", &val))
		return -EINVAL;

	val = !!val;
	if (mode->user_request == val)
		return count;

	mode->user_request = val;
	if (val)
		__enable_power_mode(mode);
	else
		__disable_power_mode(mode);

	return count;
}

static ssize_t power_mode_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	return __power_mode_show(container_of(attr, struct power_mode, attr), buf);
}

static ssize_t power_mode_store(struct device *dev,
		struct device_attribute *attr, const char *buf, size_t count)
{
	return __power_mode_store(container_of(attr, struct power_mode, attr),
			buf, count);
}

static ssize_t power_mode_kobj_show(struct kobject *kobj,
		struct kobj_attribute *attr, char *buf)
{
	return __power_mode_show(container_of(attr, struct power_mode, kattr), buf);
}

static ssize_t power_mode_kobj_store(struct kobject *kobj,
		struct kobj_attribute *attr, const char *buf, size_t count)
{
	return __power_mode_store(container_of(attr, struct power_mode, kattr),
			buf, count);
}

static struct attribute *exynos_cpupm_attrs[] = {
	&dev_attr_debug_net.attr,
	&dev_attr_debug_ipip.attr,
	&dev_attr_idle_ip.attr,
	&dev_attr_time_in_state.attr,
	&dev_attr_profile.attr,
	NULL,
};

static struct attribute_group exynos_cpupm_group = {
	.name = "cpupm",
	.attrs = exynos_cpupm_attrs,
};

#define CPUPM_ATTR(_attr, _name, _mode, _show, _store)		\
	sysfs_attr_init(&_attr.attr);				\
	_attr.attr.name	= _name;				\
	_attr.attr.mode	= VERIFY_OCTAL_PERMISSIONS(_mode);	\
	_attr.show	= _show;				\
	_attr.store	= _store;

/* 4.19 interface: /sys/power/cpupm/{<mode>,idle_ip_list,sicd_block_jig} */
static ssize_t show_idle_ip_list(struct kobject *kobj,
		struct kobj_attribute *attr, char *buf)
{
	return idle_ip_list_print(buf);
}

static struct kobj_attribute idle_ip_list_attr =
	__ATTR(idle_ip_list, 0444, show_idle_ip_list, NULL);

static void cpupm_legacy_sysfs_init(void)
{
	struct kobject *kobj;
	struct power_mode *mode;

	kobj = kobject_create_and_add("cpupm", power_kobj);
	if (!kobj) {
		pr_warn("Failed to create /sys/power/cpupm\n");
		return;
	}

	list_for_each_entry(mode, &mode_list, list) {
		if (cpumask_empty(&mode->entry_allowed))
			continue;

		CPUPM_ATTR(mode->kattr, mode->name, 0644,
				power_mode_kobj_show, power_mode_kobj_store);
		if (sysfs_create_file(kobj, &mode->kattr.attr))
			pr_warn("Failed to add /sys/power/cpupm/%s\n", mode->name);
	}

	if (sysfs_create_file(kobj, &idle_ip_list_attr.attr))
		pr_warn("Failed to add /sys/power/cpupm/idle_ip_list\n");

#if defined(CONFIG_SEC_PM) && defined(CONFIG_MUIC_NOTIFIER)
	if (sysfs_create_file(kobj, &sicd_block_jig_attr.attr))
		pr_warn("Failed to add /sys/power/cpupm/sicd_block_jig\n");
#endif
}

/******************************************************************************
 *                               CPU HOTPLUG                                  *
 ******************************************************************************/
static void cpuhp_cluster_enable(int cpu)
{
	struct exynos_cpupm *pm = &per_cpu(cpupm, cpu);
	struct power_mode *mode = pm->modes[POWERMODE_TYPE_CLUSTER];

	if (mode) {
		struct cpumask mask;

		cpumask_and(&mask, &mode->siblings, cpu_online_mask);
		if (cpumask_weight(&mask) == 0)
			cluster_enable(mode);
	}
}

static void cpuhp_cluster_disable(int cpu)
{
	struct exynos_cpupm *pm = &per_cpu(cpupm, cpu);
	struct power_mode *mode = pm->modes[POWERMODE_TYPE_CLUSTER];

	if (mode) {
		struct cpumask mask;

		cpumask_and(&mask, &mode->siblings, cpu_online_mask);
		if (cpumask_weight(&mask) == 1)
			cluster_disable(mode);
	}
}

static int cpuhp_cpupm_online(unsigned int cpu)
{
	cpuhp_cluster_enable(cpu);
	cal_cpu_enable(cpu);

	/*
	 * At this point, mark this cpu as finished the hotplug.
	 * Because the hotplug in sequence is done, this cpu could enter C2.
	 */
	per_cpu(cpupm, cpu).hotplug = false;

	return 0;
}

static int cpuhp_cpupm_offline(unsigned int cpu)
{
	/*
	 * At this point, mark this cpu as entering the hotplug.
	 * In order not to confusing ACPM, the cpu that entering the hotplug
	 * should not enter C2.
	 */
	per_cpu(cpupm, cpu).hotplug = true;

	cal_cpu_disable(cpu);
	cpuhp_cluster_disable(cpu);

	return 0;
}

/*
 * true when no cpu of the cluster of @cpu is online; false as well when the
 * cluster power mode cannot be entered (no entry-allowed cpus)
 */
bool exynos_cpuhp_last_cpu(unsigned int cpu)
{
	struct power_mode *mode = per_cpu(cpupm, cpu).modes[POWERMODE_TYPE_CLUSTER];
	struct cpumask mask;

	if (!mode || cpumask_empty(&mode->entry_allowed))
		return false;

	cpumask_and(&mask, &mode->siblings, cpu_online_mask);

	return cpumask_empty(&mask);
}

/******************************************************************************
 *                        cpuidle hooks (vendor hooks in 5.15)                *
 ******************************************************************************/
/*
 * Called by the Exynos cpuidle driver before cpu_pm_enter(), as 5.15 calls
 * android_vh_cpu_idle_enter() before the cpuidle state's enter callback.
 * Returns the state to enter, which is lower than @state when C2 is not
 * allowed.
 */
int exynos_cpupm_idle_enter(struct cpuidle_device *dev, int state)
{
	int cpu = dev->cpu;
	struct exynos_cpupm *pm = &per_cpu(cpupm, cpu);
	ktime_t now;

	if (unlikely(!READ_ONCE(cpupm_probed)))
		return 0;

	now = cpupm_now();

	if (pm->hotplug) {
		cpuhp_cluster_enable(cpu);
		cal_cpu_enable(cpu);
		state = 0;
	}

	/* EL3 refuses C2 until SMC_CMD_CPUPM_ENABLE, see el3_enable */
	if (!READ_ONCE(el3_enabled))
		state = 0;

	if (!cpumask_test_cpu(cpu, &idle_allowed_mask))
		state = 0;

	/*
	 * 5.15 sends C2_ENTER on its cpupm notifier chain here; its only
	 * listener (EHLD) does not exist in 4.19.
	 */

	pm->entered_state = state;
	cpupm_profile_begin(&pm->stat[pm->entered_state], now);

	/* Only handle requests except C1 */
	if (pm->entered_state > 0) {
		pm->next_event = *get_next_event_cpu(cpu);
		exynos_cpupm_enter(cpu, now);
	}

	return state;
}

/*
 * Called by the Exynos cpuidle driver after cpu_pm_exit(), as 5.15 calls
 * android_vh_cpu_idle_exit() after the cpuidle state's enter callback.
 * @ret is the result of the enter callback, negative when the entry failed.
 */
void exynos_cpupm_idle_exit(struct cpuidle_device *dev, int ret)
{
	int cpu = dev->cpu;
	struct exynos_cpupm *pm = &per_cpu(cpupm, cpu);
	int cancel = (ret < 0);
	ktime_t now;

	if (unlikely(!READ_ONCE(cpupm_probed)))
		return;

	now = cpupm_now();

	cpupm_profile_end(&pm->stat[pm->entered_state], cancel, now);
	if (pm->hotplug) {
		cal_cpu_disable(cpu);
		cpuhp_cluster_disable(cpu);
	}

	/* Only handle requests except C1 */
	if (pm->entered_state > 0)
		exynos_cpupm_exit(cpu, cancel, now);
}

static void ipi_raise(void *data, const struct cpumask *target,
		const char *reason)
{
	int cpu;

	for_each_cpu(cpu, target)
		per_cpu(cpupm, cpu).ipi_pending = 1;
}

static void ipi_entry(void *data, const char *reason)
{
}

static void ipi_exit(void *data, const char *reason)
{
	per_cpu(cpupm, smp_processor_id()).ipi_pending = 0;
}

/******************************************************************************
 *                                Initialization                              *
 ******************************************************************************/
static void register_ipi_hooks(void)
{
	register_trace_ipi_raise(ipi_raise, NULL);
	register_trace_ipi_entry(ipi_entry, NULL);
	register_trace_ipi_exit(ipi_exit, NULL);
}

static void wakeup_mask_free(void)
{
	if (wm_config) {
		kfree(wm_config->eint_wakeup_mask_reg_offset);
		kfree(wm_config->wakeup_masks);
		kfree(wm_config);
		wm_config = NULL;
	}
}

static void wakeup_mask_init(struct device_node *cpupm_dn)
{
	struct device_node *root_dn, *wm_dn, *ewm_dn, *dn;
	int count, i;

	root_dn = of_get_child_by_name(cpupm_dn, "wakeup-mask");
	if (!root_dn) {
		pr_warn("wakeup-mask is omitted in device tree\n");
		return;
	}

	wm_dn = of_get_child_by_name(root_dn, "wakeup-masks");
	if (!wm_dn) {
		pr_warn("wakeup-masks is omitted in device tree\n");
		return;
	}

	ewm_dn = of_get_child_by_name(root_dn, "eint-wakeup-masks");
	if (!ewm_dn) {
		pr_warn("eint-wakeup-masks is omitted in device tree\n");
		return;
	}

	wm_config = kzalloc(sizeof(struct wakeup_mask_config), GFP_KERNEL);
	if (!wm_config) {
		pr_warn("failed to allocate wakeup mask config\n");
		return;
	}

	/* Parse wakeup-masks node */
	count = of_get_child_count(wm_dn);
	wm_config->num_wakeup_mask = count;
	wm_config->wakeup_masks = kcalloc(count, sizeof(struct wakeup_mask), GFP_KERNEL);
	if (!wm_config->wakeup_masks) {
		pr_warn("failed to allocate wakeup masks\n");
		wakeup_mask_free();
		return;
	}

	i = 0;
	for_each_child_of_node(wm_dn, dn) {
		struct wakeup_mask *wm = &wm_config->wakeup_masks[i++];

		of_property_read_u32(dn, "mask-reg-offset", &wm->mask_reg_offset);
		of_property_read_u32(dn, "stat-reg-offset", &wm->stat_reg_offset);
		of_property_read_u32(dn, "mask", &wm->mask);
	}

	/* Parse eint-wakeup-masks node */
	count = of_get_child_count(ewm_dn);
	if (count > ARRAY_SIZE(exynos_eint_wake_mask_array))
		count = ARRAY_SIZE(exynos_eint_wake_mask_array);
	wm_config->num_eint_wakeup_mask = count;
	wm_config->eint_wakeup_mask_reg_offset = kcalloc(count, sizeof(int), GFP_KERNEL);
	if (!wm_config->eint_wakeup_mask_reg_offset) {
		pr_warn("failed to allocate eint wakeup masks\n");
		wakeup_mask_free();
		return;
	}

	i = 0;
	for_each_child_of_node(ewm_dn, dn) {
		if (i >= count) {
			of_node_put(dn);
			break;
		}
		of_property_read_u32(dn, "mask-reg-offset",
				&wm_config->eint_wakeup_mask_reg_offset[i++]);
	}
}

static int exynos_cpupm_mode_init(struct platform_device *pdev)
{
	struct device_node *dn = pdev->dev.of_node;
	int id = 0;

	while ((dn = of_find_node_by_type(dn, "cpupm"))) {
		struct power_mode *mode;
		const char *buf;
		int cpu, ret;

		/*
		 * Power mode is dynamically generated according to
		 * what is defined in device tree.
		 */
		mode = kzalloc(sizeof(struct power_mode), GFP_KERNEL);
		if (!mode) {
			pr_err("Failed to allocate powermode.\n");
			return -ENOMEM;
		}

		strncpy(mode->name, dn->name, NAME_LEN - 1);
		mode->id = id++;

		ret = of_property_read_u32(dn, "target-residency",
				&mode->target_residency);
		if (ret)
			return ret;

		ret = of_property_read_u32(dn, "type", &mode->type);
		if (ret)
			return ret;

		if (!valid_powermode(mode->type))
			return -EINVAL;

		if (!of_property_read_string(dn, "siblings", &buf)) {
			cpulist_parse(buf, &mode->siblings);
			cpumask_and(&mode->siblings, &mode->siblings,
					cpu_possible_mask);
		}

		if (!of_property_read_string(dn, "entry-allowed", &buf)) {
			cpulist_parse(buf, &mode->entry_allowed);
			cpumask_and(&mode->entry_allowed, &mode->entry_allowed,
					cpu_possible_mask);
		}

		ret = of_property_read_u32(dn, "cal-id", &mode->cal_id);
		if (ret) {
			if (mode->type >= POWERMODE_TYPE_DSU)
				mode->cal_id = SYS_SICD;
			else
				return ret;
		}

		mode->deferred = of_property_read_bool(dn, "deferred-enabled");

		atomic_set(&mode->disable, 0);

		/*
		 * The users' request is set to enable since initialization
		 * state of power mode is enabled.
		 */
		mode->user_request = true;

		/*
		 * Initialize attribute for sysfs.
		 * The absence of entry allowed cpu is equivalent to this power
		 * mode being disabled. In this case, no attribute is created.
		 */
		if (!cpumask_empty(&mode->entry_allowed)) {
			CPUPM_ATTR(mode->attr, mode->name, 0644,
					power_mode_show, power_mode_store);

			ret = sysfs_add_file_to_group(&pdev->dev.kobj,
					&mode->attr.attr,
					exynos_cpupm_group.name);
			if (ret)
				pr_warn("Failed to add sysfs or POWERMODE\n");
		}

		/* Connect power mode to the cpus in the power domain */
		for_each_cpu(cpu, &mode->siblings)
			per_cpu(cpupm, cpu).modes[mode->type] = mode;

		list_add_tail(&mode->list, &mode_list);

		cpuidle_profile_group_idle_register(mode->id, mode->name);

		/*
		 * At the point of CPUPM initialization, all CPUs are already
		 * hotplugged in without calling cluster_enable() because
		 * CPUPM cannot know cal-id at that time.
		 * Explicitly call cluster_enable() here.
		 */
		if (mode->type == POWERMODE_TYPE_CLUSTER)
			cluster_enable(mode);
	}

	wakeup_mask_init(pdev->dev.of_node);

	return 0;
}

static int exynos_cpuidle_state_init(void)
{
	struct device_node *cpu_node;
	int cpu, max;

	for_each_possible_cpu(cpu) {
		cpu_node = of_cpu_device_node_get(cpu);
		if (!cpu_node)
			return -ENODEV;

		max = of_count_phandle_with_args(cpu_node, "cpu-idle-states", NULL);
		of_node_put(cpu_node);
		if (max > cpuidle_state_max)
			cpuidle_state_max = max;
	}

	if (cpuidle_state_max >= CPUIDLE_STATE_MAX)
		cpuidle_state_max = CPUIDLE_STATE_MAX - 1;

	pr_info("%s: cpuidle_state_max = %d\n", __func__, cpuidle_state_max);

	return 0;
}

static int exynos_cpupm_probe(struct platform_device *pdev)
{
	int ret, cpu;

	fix_idle_ip_init(pdev->dev.of_node);

	ret = sysfs_create_group(&pdev->dev.kobj, &exynos_cpupm_group);
	if (ret)
		pr_warn("Failed to create sysfs for CPUPM\n");

	/* Link CPUPM sysfs to /sys/devices/system/cpu/cpupm */
	if (sysfs_create_link(&cpu_subsys.dev_root->kobj,
				&pdev->dev.kobj, "cpupm"))
		pr_err("Failed to link CPUPM sysfs to cpu\n");

	ret = exynos_cpuidle_state_init();
	if (ret)
		return ret;

	ret = exynos_cpupm_mode_init(pdev);
	if (ret)
		return ret;

	cpupm_legacy_sysfs_init();

	update_pm_allowed_mask(cpu_possible_mask);
	update_idle_allowed_mask(cpu_possible_mask);

	/* set PMU to power on */
	for_each_online_cpu(cpu)
		cal_cpu_enable(cpu);

	/*
	 * 5.15 uses CPUHP_AP_ARM_TWD_STARTING for the power up control, as
	 * GKI has no Exynos state; 4.19 has its own state at the same place.
	 */
	cpuhp_setup_state(CPUHP_AP_EXYNOS_CPU_UP_POWER_CONTROL,
			"AP_EXYNOS_CPU_POWER_UP_CONTROL",
			cpuhp_cpupm_online, NULL);

	cpuhp_setup_state(CPUHP_AP_ONLINE_DYN,
			"AP_EXYNOS_CPU_POWER_DOWN_CONTROL",
			NULL, cpuhp_cpupm_offline);

	register_ipi_hooks();

	cpupm_init_time = cpupm_now();

	deferred_init();

	WRITE_ONCE(cpupm_probed, true);

	/* as notify_cpupm_init_to_el3() in 5.15 */
	cpupm_el3_enable();

	return 0;
}

static const struct of_device_id of_exynos_cpupm_match[] = {
	{ .compatible = "samsung,exynos-cpupm", },
	{ },
};
MODULE_DEVICE_TABLE(of, of_exynos_cpupm_match);

static struct platform_driver exynos_cpupm_driver = {
	.driver = {
		.name = "exynos-cpupm",
		.owner = THIS_MODULE,
		.of_match_table = of_exynos_cpupm_match,
		.suppress_bind_attrs = true,
	},
	.probe		= exynos_cpupm_probe,
};

static int __init exynos_cpupm_driver_init(void)
{
	return platform_driver_register(&exynos_cpupm_driver);
}
arch_initcall(exynos_cpupm_driver_init);

#if defined(CONFIG_SEC_PM) && defined(CONFIG_MUIC_NOTIFIER)
struct notifier_block cpupm_muic_nb;

static int exynos_cpupm_muic_notifier(struct notifier_block *nb,
				unsigned long action, void *data)
{
#if defined(CONFIG_PDIC_NOTIFIER)
	PD_NOTI_ATTACH_TYPEDEF *pnoti = (PD_NOTI_ATTACH_TYPEDEF *)data;
	muic_attached_dev_t attached_dev = pnoti->cable_type;
#elif defined(CONFIG_CCIC_NOTIFIER)
	CC_NOTI_ATTACH_TYPEDEF *pnoti = (CC_NOTI_ATTACH_TYPEDEF *)data;
	muic_attached_dev_t attached_dev = pnoti->cable_type;
#else
	muic_attached_dev_t attached_dev = *(muic_attached_dev_t *)data;
#endif

	switch (attached_dev) {
	case ATTACHED_DEV_JIG_UART_OFF_MUIC:
	case ATTACHED_DEV_JIG_UART_OFF_VB_MUIC:
	case ATTACHED_DEV_JIG_UART_OFF_VB_OTG_MUIC:
	case ATTACHED_DEV_JIG_UART_OFF_VB_FG_MUIC:
	case ATTACHED_DEV_JIG_UART_ON_MUIC:
	case ATTACHED_DEV_JIG_UART_ON_VB_MUIC:
	case ATTACHED_DEV_JIG_USB_OFF_MUIC:
		if (action == MUIC_NOTIFY_CMD_DETACH)
			jig_is_attached = false;
		else if (action == MUIC_NOTIFY_CMD_ATTACH)
			jig_is_attached = true;
		else
			pr_err("%s: ACTION Error!(%lu)\n", __func__, action);

		pr_info("%s: JIG(%d) is %s\n", __func__, attached_dev,
				jig_is_attached ? "attached" : "detached");
		break;
	default:
		break;
	}

	return NOTIFY_DONE;
}

static int __init exynos_cpupm_muic_notifier_init(void)
{
	return muic_notifier_register(&cpupm_muic_nb,
			exynos_cpupm_muic_notifier, MUIC_NOTIFY_DEV_CPUIDLE);
}
late_initcall(exynos_cpupm_muic_notifier_init);
#endif /* CONFIG_SEC_PM && CONFIG_MUIC_NOTIFIER */

MODULE_DESCRIPTION("Exynos CPUPM driver");
MODULE_LICENSE("GPL");
