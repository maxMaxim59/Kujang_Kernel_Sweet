// SPDX-License-Identifier: GPL-2.0
/*
 * KernelSpace Profiles
 *
 * This Linux kernel module provides a framework for managing and switching between system profiles or modes
 * at the kernel level. Each profile represents a specific configuration of kernel features and settings
 * optimized for different use cases such as battery life, balanced performance, or maximum performance.
 *
 * The module supports various subsystems, including MSM DRM, MI DRM, and framebuffer (FB). It integrates
 * with these subsystems to receive notifications about screen state changes and adjust the active profile
 * accordingly.
 *
 * The module offers functions for setting the profile mode, overriding the mode temporarily, and retrieving
 * the active profile mode. Profiles can be dynamically switched based on system events, user requests, or
 * time-based rules.
 *
 * For more information and usage examples, refer to the README file at:
 * https://github.com/dakkshesh07/Kprofiles/blob/main/README.md
 *
 * Copyright (C) 2021-2023 Dakkshesh <dakkshesh5@gmail.com>
 * Version: 6.0.0
 * License: GPL-2.0
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#ifdef CONFIG_CPU_FREQ
#include <linux/cpufreq.h>
#include <linux/cpumask.h>
#endif

#include <linux/delay.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#ifdef CONFIG_AUTO_KPROFILES_MSM_DRM
#include <linux/msm_drm_notify.h>
#elif defined(CONFIG_AUTO_KPROFILES_MI_DRM)
#include <drm/drm_notifier_mi.h>
#elif defined(CONFIG_AUTO_KPROFILES_FB)
#include <linux/fb.h>
#endif
#include "version.h"
#include <linux/notifier.h>
#include <linux/kprofiles_game.h>

#ifdef CONFIG_AUTO_KPROFILES_MSM_DRM
#define KP_EVENT_BLANK MSM_DRM_EVENT_BLANK
#define KP_BLANK_POWERDOWN MSM_DRM_BLANK_POWERDOWN
#define KP_BLANK_UNBLANK MSM_DRM_BLANK_UNBLANK
#define kp_events msm_drm_notifier
#elif defined(CONFIG_AUTO_KPROFILES_MI_DRM)
#define KP_EVENT_BLANK MI_DRM_EVENT_BLANK
#define KP_BLANK_POWERDOWN MI_DRM_BLANK_POWERDOWN
#define KP_BLANK_UNBLANK MI_DRM_BLANK_UNBLANK
#define kp_events mi_drm_notifier
#elif defined(CONFIG_AUTO_KPROFILES_FB)
#define KP_EVENT_BLANK FB_EVENT_BLANK
#define KP_BLANK_POWERDOWN FB_BLANK_POWERDOWN
#define KP_BLANK_UNBLANK FB_BLANK_UNBLANK
#define kp_events fb_event
#endif

static BLOCKING_NOTIFIER_HEAD(kp_mode_notifier);
unsigned int KP_MODE_CHANGE = 0x80000000;
EXPORT_SYMBOL(KP_MODE_CHANGE);

static unsigned int kp_override_mode;
static bool kp_override;
#ifdef CONFIG_AUTO_KPROFILES
static bool screen_on = true;
#endif

static bool auto_kp __read_mostly = !IS_ENABLED(CONFIG_AUTO_KPROFILES_NONE);
module_param(auto_kp, bool, 0664);
MODULE_PARM_DESC(auto_kp, "Enable/disable automatic kernel profile management");

static unsigned int kp_mode = CONFIG_KP_DEFAULT_MODE;

static struct kobject *kp_kobj;

DEFINE_MUTEX(kp_set_mode_rb_lock);
DEFINE_SPINLOCK(kp_set_mode_lock);

#ifdef CONFIG_KP_VERBOSE_DEBUG
#define kp_dbg(fmt, ...) pr_info(fmt, ##__VA_ARGS__)
#else
#define kp_dbg(fmt, ...)
#endif

#define kp_err(fmt, ...) pr_err(fmt, ##__VA_ARGS__)
#define kp_info(fmt, ...) pr_info(fmt, ##__VA_ARGS__)

static __always_inline void kp_trigger_mode_change_event(void);

#ifdef CONFIG_CPU_FREQ
int kp_governor_register(void);
void kp_governor_unregister(void);
#ifdef CONFIG_CPU_FREQ_GOV_VORPAL
extern void vorpal_set_gaming_mode(unsigned int val);
#endif
#endif

/**
 * kp_set_mode_rollback - Change profile to a given mode for a specific duration
 * @level: The profile mode level to set (0-3)
 * @duration_ms: The duration to keep the profile mode in milliseconds
 *
 * This function changes the profile to the specified mode for a specific
 * duration during any in-kernel event, and then returns to the previously
 * active mode.
 *
 * Usage example: kp_set_mode_rollback(3, 55);
 */
void kp_set_mode_rollback(unsigned int level, unsigned int duration_ms)
{
#ifdef CONFIG_AUTO_KPROFILES
	if (!screen_on) {
		kp_dbg("Screen is off, skipping mode change.\n");
		return;
	}
#endif

	if (!auto_kp) {
		kp_dbg("Auto Kprofiles is disabled, skipping mode change.\n");
		return;
	}

	mutex_lock(&kp_set_mode_rb_lock);
	if (unlikely(level > 3)) {
		kp_err("Invalid mode requested, skipping mode change.\n");
		return;
	}

	kp_override_mode = level;
	kp_override = true;
	kp_trigger_mode_change_event();
	msleep(duration_ms);
	kp_override = false;
	kp_trigger_mode_change_event();
	mutex_unlock(&kp_set_mode_rb_lock);
}
EXPORT_SYMBOL(kp_set_mode_rollback);

static __always_inline int __kp_set_mode(unsigned int level)
{
	if (unlikely(level > 3))
		return -EINVAL;

	kp_mode = level;
	return 0;
}

/**
 * kp_set_mode - Change profile to a given mode
 * @level: The profile mode level to set (0-3)
 *
 * This function changes the profile to the specified mode during any
 * in-kernel event.
 *
 * Usage example: kp_set_mode(3);
 */
void kp_set_mode(unsigned int level)
{
	int ret = 0;

#ifdef CONFIG_AUTO_KPROFILES
	if (!screen_on) {
		kp_dbg("Screen is off, skipping mode change.\n");
		return;
	}
#endif

	if (!auto_kp) {
		kp_dbg("Auto Kprofiles is disabled, skipping mode change.\n");
		return;
	}

	spin_lock(&kp_set_mode_lock);
	ret = __kp_set_mode(level);
	if (ret) {
		kp_err("Invalid mode requested, skipping mode change.\n");
		return;
	}

	kp_trigger_mode_change_event();
	spin_unlock(&kp_set_mode_lock);
}
EXPORT_SYMBOL(kp_set_mode);

/**
 * kp_active_mode - Get the currently active profile mode
 *
 * This function returns a number from 0 to 3 depending on the active profile mode.
 * The returned value can be used in conditions to disable/enable or tune kernel
 * features according to the profile mode.
 *
 * Return:
 * The currently active profile mode (0-3)
 *
 * Usage example:
 *
 * switch (kp_active_mode()) {
 * case 1:
 *     // Things to be done when battery profile is active
 *     break;
 * case 2:
 *     // Things to be done when balanced profile is active
 *     break;
 * case 3:
 *     // Things to be done when performance profile is active
 *     break;
 * default:
 *     // Things to be done when kprofiles is disabled
 *     break;
 * }
 */
int kp_active_mode(void)
{
#ifdef CONFIG_AUTO_KPROFILES
	if (!screen_on && auto_kp)
		return 1;
#endif

	if (kp_override)
		return kp_override_mode;

	if (unlikely(kp_mode > 3)) {
		kp_mode = 0;
		kp_trigger_mode_change_event();
		kp_err("Invalid value passed, falling back to level 0\n");
	}

	return kp_mode;
}
EXPORT_SYMBOL(kp_active_mode);

/**
 * kp_trigger_mode_change_event - Trigger a mode change event
 *
 * This function triggers a mode change event by calling the blocking notifier
 * chain for kp_mode_notifier. It informs all registered listeners about the
 * change in the profile mode.
 */
static __always_inline void kp_trigger_mode_change_event(void)
{
	unsigned int current_mode = kp_active_mode();
	blocking_notifier_call_chain(&kp_mode_notifier, KP_MODE_CHANGE,
				     (void *)(uintptr_t)current_mode);
}

/**
 * kp_notifier_register_client - Register a notifier client for profile mode changes
 * @nb: The notifier block to register
 *
 * This function registers a notifier client to receive notifications about profile mode changes.
 *
 * Return:
 * 0 on success, or an error code on failure.
 */
int kp_notifier_register_client(struct notifier_block *nb)
{
	return blocking_notifier_chain_register(&kp_mode_notifier, nb);
}
EXPORT_SYMBOL(kp_notifier_register_client);

/**
 * kp_notifier_unregister_client - Unregister a notifier client for profile mode changes
 * @nb: The notifier block to unregister
 *
 * This function unregisters a previously registered notifier client for profile mode changes.
 *
 * Return:
 * 0 on success, or an error code on failure.
 */
int kp_notifier_unregister_client(struct notifier_block *nb)
{
	return blocking_notifier_chain_unregister(&kp_mode_notifier, nb);
}
EXPORT_SYMBOL(kp_notifier_unregister_client);

unsigned int kp_game_get_raw_mode(void)
{
	return READ_ONCE(kp_mode);
}

void kp_game_restore_silent(unsigned int level)
{
	__kp_set_mode(level);
}

void kp_game_apply_mode(unsigned int level)
{
#ifdef CONFIG_AUTO_KPROFILES
	if (!READ_ONCE(screen_on))
		return;
#endif
	if (__kp_set_mode(level))
		return;
	kp_trigger_mode_change_event();
}

#ifdef CONFIG_AUTO_KPROFILES
static inline int kp_display_notifier_callback(struct notifier_block *self,
					       unsigned long event, void *data)
{
	struct kp_events *evdata = data;
	unsigned int blank;

	if (event != KP_EVENT_BLANK)
		return 0;

	if (evdata && evdata->data) {
		blank = *(int *)(evdata->data);
		switch (blank) {
		case KP_BLANK_POWERDOWN:
			if (!screen_on)
				break;
			kp_game_on_screen_off();
			screen_on = false;
			kp_trigger_mode_change_event();
			break;
		case KP_BLANK_UNBLANK:
			if (screen_on)
				break;
			screen_on = true;
			kp_trigger_mode_change_event();
			break;
		default:
			break;
		}
	}

	return NOTIFY_OK;
}

static struct notifier_block kp_display_notifier_block = {
	.notifier_call = kp_display_notifier_callback,
};

static inline int kp_register_display_notifier(void)
{
	int ret = 0;

#ifdef CONFIG_AUTO_KPROFILES_MSM_DRM
	ret = msm_drm_register_client(&kp_display_notifier_block);
#elif defined(CONFIG_AUTO_KPROFILES_MI_DRM)
	ret = mi_drm_register_client(&kp_display_notifier_block);
#elif defined(CONFIG_AUTO_KPROFILES_FB)
	ret = fb_register_client(&kp_display_notifier_block);
#endif

	return ret;
}

static inline void kp_unregister_display_notifier(void)
{
#ifdef CONFIG_AUTO_KPROFILES_MSM_DRM
	msm_drm_unregister_client(&kp_display_notifier_block);
#elif defined(CONFIG_AUTO_KPROFILES_MI_DRM)
	mi_drm_unregister_client(&kp_display_notifier_block);
#elif defined(CONFIG_AUTO_KPROFILES_FB)
	fb_unregister_client(&kp_display_notifier_block);
#endif
}

#else
static inline int kp_register_display_notifier(void)
{
	return 0;
}
static inline void kp_unregister_display_notifier(void)
{
}
#endif

static inline ssize_t kp_mode_show(struct kobject *kobj,
				   struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%u\n", kp_mode);
}

static inline ssize_t kp_mode_store(struct kobject *kobj,
				    struct kobj_attribute *attr,
				    const char *buf, size_t count)
{
	unsigned int new_mode;
	int ret;

	ret = kstrtouint(buf, 10, &new_mode);
	if (ret)
		return ret;

	ret = __kp_set_mode(new_mode);
	if (ret) {
		kp_err("User changed mode is invalid, skipping mode change.\n");
		return ret;
	}

	/* Sysfs writes (tile/app) must fire the same event as kp_set_mode(). */
	kp_trigger_mode_change_event();

	return count;
}

static struct kobj_attribute kp_mode_attribute =
	__ATTR(kp_mode, 0664, kp_mode_show, kp_mode_store);

/*
 * KProfiles -> CPU governor mapping.
 *
 * Disabled leaves the ROM's default governor in place. The other modes
 * select their governor explicitly, so a transition such as
 * Performance -> Balanced cannot leave the previous governor active.
 *
 * All transitions must be deterministic: a toggle from Performance
 * (vorpal) to any lower mode has to restore the ROM default governor.
 * Modes 0/1 use the ROM default (schedutil); Balanced uses vorpal without gaming mode.
 * Screen-off is handled separately in kp_switch_governors().
 *
 *   0 (Disabled)   -> schedutil (ROM default)
 *   1 (Battery)    -> schedutil (ROM default, smooth)
 *   2 (Balanced)   -> vorpal (gaming mode off)
 *   3 (Performance)-> vorpal
 */
#ifdef CONFIG_CPU_FREQ
static const char *kp_governor_map[] = {
	[0] = "schedutil",
	[1] = "schedutil",
	[2] = "vorpal",
	[3] = "vorpal",
};

static void kp_switch_governors(unsigned int mode)
{
	unsigned int cpu;
	const char *gov;

	if (mode >= ARRAY_SIZE(kp_governor_map))
		return;

#ifdef CONFIG_CPU_FREQ_GOV_VORPAL
	/*
	 * Vorpal's gaming band is a separate switch from the governor name.
	 * Drive it from KProfiles so the QS tile alone is enough: Performance
	 * enables the floors/warmup, every other mode releases them.
	 */
	vorpal_set_gaming_mode(mode == 3 ? 1 : 0);
#endif

	/*
	 * Disabled/Battery/Balanced: leave the governor alone. The ROM's
	 * default (e.g. reflex, schedutil, ...) is whatever the device tree
	 * or init script sets at boot.
	 */
	gov = kp_governor_map[mode];
#ifdef CONFIG_AUTO_KPROFILES
	/*
	 * Screen-off always drops to powersave regardless of the selected
	 * profile. Battery itself stays on the ROM governor while the screen
	 * is on (no 300 MHz lock), but standby still saves power.
	 */
	if (!screen_on && auto_kp)
		gov = "powersave";
#endif
	if (!gov)
		return;

	for_each_cpu(cpu, cpu_possible_mask) {
		struct cpufreq_policy *pol;

		if (!cpu_online(cpu))
			continue;

		pol = cpufreq_cpu_get(cpu);
		if (!pol || !pol->governor)
			continue;

		if (strcmp(pol->governor->name, gov))
			cpufreq_switch_governor(cpu, gov);

		cpufreq_cpu_put(pol);
	}
}

static int kp_governor_event(struct notifier_block *nb,
			     unsigned long action, void *data)
{
	kp_switch_governors((unsigned long)data);
	return NOTIFY_OK;
}

static struct notifier_block kp_governor_nb = {
	.notifier_call = kp_governor_event,
};

int kp_governor_register(void)
{
	return blocking_notifier_chain_register(&kp_mode_notifier,
						 &kp_governor_nb);
}

void kp_governor_unregister(void)
{
	blocking_notifier_chain_unregister(&kp_mode_notifier, &kp_governor_nb);
}
#endif /* CONFIG_CPU_FREQ */

static ssize_t kp_active_show(struct kobject *kobj,
			      struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%u\n", kp_active_mode());
}

static struct kobj_attribute kp_active_attribute =
	__ATTR(kp_active, 0444, kp_active_show, NULL);

#ifdef CONFIG_AUTO_KPROFILES
static ssize_t kp_screen_show(struct kobject *kobj,
			      struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%u\n",
			 READ_ONCE(screen_on) ? 1 : 0);
}

static struct kobj_attribute kp_screen_attribute =
	__ATTR(kp_screen, 0444, kp_screen_show, NULL);
#endif

static struct attribute *kp_attrs[] = {
	&kp_mode_attribute.attr,
	NULL,
};

static struct attribute_group kp_attr_group = {
	.attrs = kp_attrs,
};

static int __init kp_init(void)
{
	int ret = 0;

	kp_kobj = kobject_create_and_add("kprofiles", kernel_kobj);
	if (!kp_kobj) {
		kp_err("Failed to create Kprofiles kobject\n");
		return -ENOMEM;
	}

	ret = sysfs_create_group(kp_kobj, &kp_attr_group);
	if (ret) {
		kp_err("Failed to create sysfs attributes for Kprofiles\n");
		kobject_put(kp_kobj);
		return ret;
	}

	ret = kp_register_display_notifier();
	if (ret) {
		kp_err("Failed to register Kprofiles display notifier, err: %d\n",
		       ret);
		sysfs_remove_group(kp_kobj, &kp_attr_group);
		kobject_put(kp_kobj);
		return ret;
	}

#ifdef CONFIG_CPU_FREQ
	if (kp_governor_register())
		kp_err("Failed to register KProfiles governor client\n");
#endif

	if (kp_game_init(kp_kobj))
		kp_err("Failed to initialize Kprofiles game detector\n");

	kp_info("Kprofiles " KPROFILES_VERSION
		" loaded successfully. For further details, visit https://github.com/dakkshesh07/Kprofiles/blob/main/README.md\n");
	kp_info("Copyright (C) 2021-2023 Dakkshesh <dakkshesh5@gmail.com>.\n");

	return ret;
}
module_init(kp_init);

#ifdef CONFIG_CPU_FREQ
/*
 * The notifier only fires on transitions. Apply the mode that is already
 * selected at boot (or restored by init) once cpufreq and the governors
 * are ready, so a persisted Performance mode still gets Vorpal + gaming.
 */
static int __init kp_apply_initial_governor(void)
{
	kp_switch_governors(kp_active_mode());
	return 0;
}
late_initcall(kp_apply_initial_governor);
#endif

static void __exit kp_exit(void)
{
#ifdef CONFIG_CPU_FREQ
	kp_governor_unregister();
#endif
	kp_unregister_display_notifier();
	kp_game_exit(kp_kobj);
	sysfs_remove_group(kp_kobj, &kp_attr_group);
	kobject_put(kp_kobj);
}
module_exit(kp_exit);

MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("KernelSpace Profiles");
MODULE_AUTHOR("Dakkshesh <dakkshesh5@gmail.com>");
MODULE_VERSION(KPROFILES_VERSION);
