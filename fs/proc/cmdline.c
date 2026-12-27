// SPDX-License-Identifier: GPL-2.0
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/string.h>
#include <asm/setup.h>

#ifdef CONFIG_PROC_BEGONIA_CMDLINE
#define BEGONIA_SKU " androidboot.product.hardware.sku=begonia"
static char begonia_cmdline[COMMAND_LINE_SIZE + sizeof(BEGONIA_SKU)];

/* Android init aborts if asked to switch an enforcing-only kernel. */
static void __init begonia_selinux_cmdline(char *cmdline)
{
	static const char permissive[] = "androidboot.selinux=permissive";
	static const char enforcing[] = "androidboot.selinux=enforcing";
	char *arg = cmdline;

	if (!IS_ENABLED(CONFIG_SECURITY_SELINUX) ||
	    IS_ENABLED(CONFIG_SECURITY_SELINUX_DEVELOP))
		return;

	while ((arg = strstr(arg, permissive))) {
		char *end = arg + strlen(permissive);

		if ((arg == cmdline || arg[-1] == ' ') && (!*end || *end == ' ')) {
			memcpy(arg, enforcing, strlen(enforcing));
			arg += strlen(enforcing);
			memmove(arg, end, strlen(end) + 1);
		} else {
			arg = end;
		}
	}
}
#endif

static int cmdline_proc_show(struct seq_file *m, void *v)
{
#ifdef CONFIG_PROC_BEGONIA_CMDLINE
	seq_puts(m, begonia_cmdline);
#else
	seq_puts(m, saved_command_line);
#endif
	seq_putc(m, '\n');
	return 0;
}

static int __init proc_cmdline_init(void)
{
#ifdef CONFIG_PROC_BEGONIA_CMDLINE
	const char *hwc = strstr(saved_command_line, "androidboot.hwc=India");

	strscpy(begonia_cmdline, saved_command_line, sizeof(begonia_cmdline));
	begonia_selinux_cmdline(begonia_cmdline);
	/* every variant except the Indian one reports the begonia SKU */
	if (!hwc || (hwc[21] && hwc[21] != ' '))
		strlcat(begonia_cmdline, BEGONIA_SKU, sizeof(begonia_cmdline));
#endif
	proc_create_single("cmdline", 0, NULL, cmdline_proc_show);
	return 0;
}
fs_initcall(proc_cmdline_init);
