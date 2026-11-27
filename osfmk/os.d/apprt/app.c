/* apprt app - validate the bundle, load its entry, run it on the xvm. */

#include "apprt.h"
#include "size_fmt.h"
#include "../compat.h"
#include "../xvm/vm.h"
#include "init_ram_getty.h"

struct app_task_data {
	char path[APPRT_PATH_MAX];
	u32  console;
};

static struct app_task_data g_app_task_data[PROC_MAX_TASKS];
static u32 g_app_task_count;

int apprt_app_run(const char *appdir)
{
	struct app_config cfg;
	const u8 *img;
	u32 sz;
	s32 r;

	if (apprt_valid_dir(appdir) != 0) {
		klibc.printf("apprt: %s: not a valid app bundle\n", appdir);
		return -1;
	}
	if (apprt_read_config(appdir, &cfg) != 0)
		return -1;
	if (apprt_load_xa(cfg.main_path, &img, &sz) != 0)
		return -1;

	{
		char size[24];

		size_string(sz, size, sizeof(size));
		klibc.printf("apprt: running %s (%s mode, %s)\n",
			     cfg.main_path, cfg.mode, size);
	}
	r = xvm_exec(img, sz);
	if (r == XVM_ERR)
		klibc.printf("apprt: %s: bad image\n", appdir);
	return (int)r;
}

static void app_task_main(void)
{
	struct app_task_data *data = (struct app_task_data *)g_cur_task->arg;

	g_cur_task->console = data->console;
	(void)apprt_app_run(data->path);
	task_exit(0);
}

/* Start a validated bundle in its own task.  The caller keeps running (the
 * XC shell stays interactive); the child inherits the caller's console. */
int apprt_app_spawn(const char *appdir)
{
	struct app_task_data *data;
	struct task *t;
	const char *base;
	char name[TASK_NAME_MAX];
	u32 i;

	if (apprt_valid_dir(appdir) != 0) {
		klibc.printf("apprt: %s: not a valid app bundle\n",
			     appdir ? appdir : "");
		return -1;
	}
	if (g_app_task_count >= PROC_MAX_TASKS)
		return -1;

	data = &g_app_task_data[g_app_task_count++];
	klibc.strncpy(data->path, appdir, sizeof(data->path) - 1);
	data->path[sizeof(data->path) - 1] = '\0';
	data->console = g_cur_task ? g_cur_task->console : 0;

	base = appdir;
	for (i = 0; appdir[i]; i++)
		if (appdir[i] == '/')
			base = appdir + i + 1;
	klibc.strncpy(name, base, sizeof(name) - 1);
	name[sizeof(name) - 1] = '\0';

	t = task_create(name, app_task_main, data);
	if (!t) {
		g_app_task_count--;
		return -1;
	}
	t->console = data->console;
	klibc.printf("apprt: %s started as pid %u\n", appdir, t->pid);
	return (int)t->pid;
}
