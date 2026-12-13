// SPDX-License-Identifier: GPL-2.0
/*
 * Kprofiles automatic game detector via top-app cgroup + sysfs
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/string.h>
#include <linux/mm.h>
#include <linux/jiffies.h>
#include <linux/sched/task.h>
#include <linux/workqueue.h>
#include <linux/sysfs.h>
#include <linux/kobject.h>
#include <linux/kprofiles_game.h>

#define MAX_GAME_NAME_LEN 128
#define MAX_GAME_ENTRIES  256

/* Helpers internos expuestos por drivers/misc/kprofiles/main.c */
extern unsigned int kp_game_get_raw_mode(void);
extern void kp_game_apply_mode(unsigned int level);
extern void kp_game_restore_silent(unsigned int level);

struct kp_game_entry {
	struct list_head list;
	char name[MAX_GAME_NAME_LEN];
};

static LIST_HEAD(game_list);
static DEFINE_MUTEX(game_lock);
static unsigned int game_count;

static bool game_auto_enabled = true;
static bool game_active;
static unsigned int prev_kp_mode;
static struct task_struct *active_game_task;

struct kp_check_work {
	struct delayed_work dwork;
	struct task_struct *task;
	bool is_top_app;
};

static const char * const default_games[] = {
	"com.CarXTech.highWay",
	"com.YoStar.AetherGazer",
	"com.activision.callofduty.shooter",
	"com.activision.callofduty.warzone",
	"com.blitzteam.battleprime",
	"com.blizzard.diablo.immortal",
	"com.clashoftitansandroid.india",
	"com.dts.freefiremax",
	"com.dts.freefireth",
	"com.ea.game.nfs14_row",
	"com.ea.games.r3_row",
	"com.ea.gp.apexlegendsmobilefps",
	"com.ea.gp.fifamobile",
	"com.epicgames.fortnite",
	"com.gamedevltd.destinywarfare",
	"com.gameloft.android.ANMP.GloftA8HM",
	"com.gameloft.android.ANMP.GloftA9HM",
	"com.garena.game.codm",
	"com.garena.game.df",
	"com.garena.game.ffi",
	"com.garena.game.kgid",
	"com.garena.game.kgms",
	"com.garena.game.kgph",
	"com.garena.game.kgth",
	"com.garena.game.kgtw",
	"com.garena.game.kgvn",
	"com.garena.game.kgvntest",
	"com.garena.game.mho",
	"com.kurogame.wutheringwaves.global",
	"com.levelinfinite.aov",
	"com.levelinfinite.hotta.gp",
	"com.levelinfinite.sgameGlobal",
	"com.madfingergames.legends",
	"com.miraclegames.farlight84",
	"com.mobile.legends",
	"com.mobile.legends.usa",
	"com.mobilelegends.mi",
	"com.moonton.mobilelegends.huawei",
	"com.moonton.mobilelegends.samsung",
	"com.moonton.mobilelegends.ymzg",
	"com.nekki.shadowfight",
	"com.nekki.shadowfight3",
	"com.nekki.shadowfightarena",
	"com.netease.lztgglobal",
	"com.netease.newspike",
	"com.netease.yysls",
	"com.ngame.allstar.eu",
	"com.pearlabyss.blackdesertm",
	"com.pearlabyss.blackdesertm.gl",
	"com.pikpok.dr2.play",
	"com.proxima.dfm",
	"com.proximabeta.mf.uamo",
	"com.pubg.imobile",
	"com.pubg.krmobile",
	"com.pubg.newstate",
	"com.rekoo.pubgm",
	"com.riotgames.league.teamfighttactics",
	"com.riotgames.league.teamfighttacticstw",
	"com.riotgames.league.teamfighttacticsvn",
	"com.riotgames.league.wildrift",
	"com.riotgames.league.wildrifttw",
	"com.riotgames.league.wildriftvn",
	"com.supercell.brawlstars",
	"com.supercell.clashofclans",
	"com.supercell.clashroyale",
	"com.supercell.squad",
	"com.tencent.KiHan",
	"com.tencent.aovindia",
	"com.tencent.aovjp",
	"com.tencent.ig",
	"com.tencent.lolm",
	"com.tencent.mhadv",
	"com.tencent.ngame.chty",
	"com.tencent.ngjp",
	"com.tencent.tmgp.cf",
	"com.tencent.tmgp.cod",
	"com.tencent.tmgp.gnyx",
	"com.tencent.tmgp.kr.codm",
	"com.tencent.tmgp.pubgmhd",
	"com.tencent.tmgp.sgame",
	"com.vng.codmvn",
	"com.vng.mlbbvn",
	"com.vng.pubgmobile",
	"jp.konami.pesam",
};

static bool kp_game_exists_locked(const char *pkg)
{
	struct kp_game_entry *e;

	list_for_each_entry(e, &game_list, list) {
		if (!strcmp(e->name, pkg))
			return true;
	}
	return false;
}

static int kp_game_add_locked(const char *pkg)
{
	struct kp_game_entry *e;

	if (!pkg || !pkg[0] || strlen(pkg) >= MAX_GAME_NAME_LEN)
		return -EINVAL;
	if (kp_game_exists_locked(pkg))
		return 0;
	if (game_count >= MAX_GAME_ENTRIES)
		return -ENOSPC;

	e = kzalloc(sizeof(*e), GFP_KERNEL);
	if (!e)
		return -ENOMEM;

	strlcpy(e->name, pkg, sizeof(e->name));
	list_add_tail(&e->list, &game_list);
	game_count++;
	return 0;
}

static int kp_game_del_locked(const char *pkg)
{
	struct kp_game_entry *e, *tmp;

	list_for_each_entry_safe(e, tmp, &game_list, list) {
		if (!strcmp(e->name, pkg)) {
			list_del(&e->list);
			kfree(e);
			game_count--;
			return 0;
		}
	}
	return -ENOENT;
}

static void kp_game_clear_locked(void)
{
	struct kp_game_entry *e, *tmp;

	list_for_each_entry_safe(e, tmp, &game_list, list) {
		list_del(&e->list);
		kfree(e);
	}
	game_count = 0;
}

static void kp_game_drop_active_locked(void)
{
	if (active_game_task) {
		put_task_struct(active_game_task);
		WRITE_ONCE(active_game_task, NULL);
	}
	game_active = false;
}

static void kp_game_work_fn(struct work_struct *w)
{
	struct kp_check_work *cw =
		container_of(to_delayed_work(w), struct kp_check_work, dwork);
	struct task_struct *task = cw->task;
	bool is_top_app = cw->is_top_app;
	char cmdline[MAX_GAME_NAME_LEN];
	char *colon, *pkg;
	int len;
	bool matched;

	kfree(cw);

	/* Salida de top-app: solo restaurar si el que salió es el juego activo */
	if (!is_top_app) {
		unsigned int restore = 0;
		bool should_restore = false;

		mutex_lock(&game_lock);
		if (game_active && active_game_task == task) {
			restore = prev_kp_mode;
			kp_game_drop_active_locked();
			should_restore = true;
		}
		mutex_unlock(&game_lock);

		put_task_struct(task);
		if (should_restore) {
			pr_info("kprofiles_game: game left top-app -> kp_mode=%u\n",
				restore);
			kp_game_apply_mode(restore);
		}
		return;
	}

	/* Entrada a top-app */
	len = get_cmdline(task, cmdline, sizeof(cmdline) - 1);
	if (len <= 0) {
		put_task_struct(task);
		return;
	}
	cmdline[len] = '\0';

	colon = strchr(cmdline, ':');
	if (colon)
		*colon = '\0';
	pkg = strim(cmdline);

	if (!pkg[0] || !strchr(pkg, '.') ||
	    !strcmp(pkg, "com.android.systemui") ||
	    !strcmp(pkg, "system_server")) {
		put_task_struct(task);
		return;
	}

	mutex_lock(&game_lock);
	if (!game_auto_enabled) {
		mutex_unlock(&game_lock);
		put_task_struct(task);
		return;
	}

	matched = kp_game_exists_locked(pkg);
	if (matched) {
		if (!game_active) {
			unsigned int prev = kp_game_get_raw_mode();

			prev_kp_mode = prev;
			game_active = true;
			get_task_struct(task);
			WRITE_ONCE(active_game_task, task);
			mutex_unlock(&game_lock);
			put_task_struct(task);
			pr_info("kprofiles_game: entered %s -> kp_mode=3 (prev=%u)\n",
				pkg, prev);
			kp_game_apply_mode(3);
			return;
		} else if (active_game_task != task) {
			if (active_game_task)
				put_task_struct(active_game_task);
			get_task_struct(task);
			WRITE_ONCE(active_game_task, task);
		}
	} else if (game_active && active_game_task) {
		/* Si el juego activo murió sin pasar por cpuset_attach, limpiar */
		if ((active_game_task->flags & PF_EXITING) ||
		    !pid_alive(active_game_task)) {
			unsigned int restore = prev_kp_mode;

			kp_game_drop_active_locked();
			mutex_unlock(&game_lock);
			put_task_struct(task);
			pr_info("kprofiles_game: active game exited -> kp_mode=%u\n",
				restore);
			kp_game_apply_mode(restore);
			return;
		}
	}
	mutex_unlock(&game_lock);
	put_task_struct(task);
}

void kp_game_notify_cgroup(struct task_struct *task, bool is_top_app)
{
	struct kp_check_work *cw;
	unsigned long delay;

	if (!READ_ONCE(game_auto_enabled) || !task || !task->mm)
		return;

	if (task->pid != task->tgid)
		return;

	/* Fast-path: al salir de top-app, solo importa si es el juego activo */
	if (!is_top_app && task != READ_ONCE(active_game_task))
		return;

	cw = kmalloc(sizeof(*cw), GFP_ATOMIC);
	if (!cw)
		return;

	get_task_struct(task);
	cw->task = task;
	cw->is_top_app = is_top_app;
	INIT_DELAYED_WORK(&cw->dwork, kp_game_work_fn);
	delay = is_top_app ? msecs_to_jiffies(100) : 0;
	schedule_delayed_work(&cw->dwork, delay);
}
EXPORT_SYMBOL_GPL(kp_game_notify_cgroup);

void kp_game_on_screen_off(void)
{
	unsigned int restore;
	bool was_active;

	mutex_lock(&game_lock);
	was_active = game_active;
	restore = prev_kp_mode;
	kp_game_drop_active_locked();
	mutex_unlock(&game_lock);

	if (was_active)
		kp_game_restore_silent(restore);
}

static ssize_t game_auto_show(struct kobject *kobj,
			      struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%u\n",
			 READ_ONCE(game_auto_enabled) ? 1 : 0);
}

static ssize_t game_auto_store(struct kobject *kobj,
			       struct kobj_attribute *attr,
			       const char *buf, size_t count)
{
	bool val;

	if (kstrtobool(buf, &val))
		return -EINVAL;

	mutex_lock(&game_lock);
	game_auto_enabled = val;
	if (!val && game_active) {
		unsigned int restore = prev_kp_mode;

		kp_game_drop_active_locked();
		mutex_unlock(&game_lock);
		kp_game_apply_mode(restore);
		return count;
	}
	mutex_unlock(&game_lock);
	return count;
}

static ssize_t game_active_show(struct kobject *kobj,
				struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%u\n",
			 READ_ONCE(game_active) ? 1 : 0);
}

static ssize_t game_list_show(struct kobject *kobj,
			      struct kobj_attribute *attr, char *buf)
{
	struct kp_game_entry *e;
	ssize_t len = 0;

	mutex_lock(&game_lock);
	list_for_each_entry(e, &game_list, list) {
		if (len >= PAGE_SIZE - MAX_GAME_NAME_LEN)
			break;
		len += scnprintf(buf + len, PAGE_SIZE - len, "%s\n", e->name);
	}
	mutex_unlock(&game_lock);
	return len;
}

static ssize_t game_list_store(struct kobject *kobj,
			       struct kobj_attribute *attr,
			       const char *buf, size_t count)
{
	char tmp[MAX_GAME_NAME_LEN + 2];
	char *p;
	int ret = 0;

	if (count == 0 || count >= sizeof(tmp))
		return -EINVAL;

	memcpy(tmp, buf, count);
	tmp[count] = '\0';
	p = strim(tmp);
	if (!p[0])
		return -EINVAL;

	mutex_lock(&game_lock);
	if (!strcmp(p, "clear")) {
		kp_game_clear_locked();
	} else if (p[0] == '-') {
		ret = kp_game_del_locked(p + 1);
	} else if (p[0] == '+') {
		ret = kp_game_add_locked(p + 1);
	} else {
		ret = kp_game_add_locked(p);
	}
	mutex_unlock(&game_lock);

	return ret ? ret : count;
}

static struct kobj_attribute game_auto_attr =
	__ATTR(game_auto, 0644, game_auto_show, game_auto_store);
static struct kobj_attribute game_active_attr =
	__ATTR(game_active, 0444, game_active_show, NULL);
static struct kobj_attribute game_list_attr =
	__ATTR(game_list, 0644, game_list_show, game_list_store);

static struct attribute *kp_game_attrs[] = {
	&game_auto_attr.attr,
	&game_active_attr.attr,
	&game_list_attr.attr,
	NULL,
};

static const struct attribute_group kp_game_attr_group = {
	.attrs = kp_game_attrs,
};

int kp_game_init(struct kobject *kp_kobj)
{
	size_t i;

	if (!kp_kobj)
		return -EINVAL;

	mutex_lock(&game_lock);
	for (i = 0; i < ARRAY_SIZE(default_games); i++)
		kp_game_add_locked(default_games[i]);
	mutex_unlock(&game_lock);

	return sysfs_create_group(kp_kobj, &kp_game_attr_group);
}

void kp_game_exit(struct kobject *kp_kobj)
{
	if (kp_kobj)
		sysfs_remove_group(kp_kobj, &kp_game_attr_group);

	mutex_lock(&game_lock);
	kp_game_drop_active_locked();
	kp_game_clear_locked();
	mutex_unlock(&game_lock);
}
