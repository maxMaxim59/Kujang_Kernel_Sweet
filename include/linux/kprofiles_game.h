/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_KPROFILES_GAME_H
#define _LINUX_KPROFILES_GAME_H

#include <linux/sched.h>
#include <linux/kobject.h>

#ifdef CONFIG_KPROFILES
void kp_game_notify_cgroup(struct task_struct *task, bool is_top_app);
void kp_game_on_screen_off(void);
int kp_game_init(struct kobject *kp_kobj);
void kp_game_exit(struct kobject *kp_kobj);
#else
static inline void kp_game_notify_cgroup(struct task_struct *task, bool is_top_app) {}
static inline void kp_game_on_screen_off(void) {}
static inline int kp_game_init(struct kobject *kp_kobj) { return 0; }
static inline void kp_game_exit(struct kobject *kp_kobj) {}
#endif

#endif /* _LINUX_KPROFILES_GAME_H */
