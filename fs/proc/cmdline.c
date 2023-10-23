// SPDX-License-Identifier: GPL-2.0
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include "internal.h"
#if defined(CONFIG_INITRAMFS_IGNORE_SKIP_FLAG) || \
	defined(CONFIG_PROC_CMDLINE_APPEND_ANDROID_FORCE_NORMAL_BOOT)
#include <linux/string.h>
#include <asm/setup.h>

#define INITRAMFS_STR_FIND "skip_initramf"
#endif

#ifdef CONFIG_INITRAMFS_IGNORE_SKIP_FLAG
#define INITRAMFS_STR_REPLACE "want_initramf"
#define INITRAMFS_STR_LEN (sizeof(INITRAMFS_STR_FIND) - 1)
#endif

#ifdef CONFIG_PROC_CMDLINE_APPEND_ANDROID_FORCE_NORMAL_BOOT
#define ANDROID_FORCE_NORMAL_BOOT_STR " androidboot.force_normal_boot=1"
#endif

#if defined(CONFIG_INITRAMFS_IGNORE_SKIP_FLAG) || \
	defined(CONFIG_PROC_CMDLINE_APPEND_ANDROID_FORCE_NORMAL_BOOT)
static char proc_command_line[COMMAND_LINE_SIZE];

static void __init proc_command_line_init(void)
{
#ifdef CONFIG_INITRAMFS_IGNORE_SKIP_FLAG
	char *offset_addr;
#endif
#ifdef CONFIG_PROC_CMDLINE_APPEND_ANDROID_FORCE_NORMAL_BOOT
	size_t cur_len;
#endif

	strscpy(proc_command_line, saved_command_line, COMMAND_LINE_SIZE);

#ifdef CONFIG_INITRAMFS_IGNORE_SKIP_FLAG
	offset_addr = strstr(proc_command_line, INITRAMFS_STR_FIND);
	if (offset_addr)
		memcpy(offset_addr, INITRAMFS_STR_REPLACE, INITRAMFS_STR_LEN);
#endif

#ifdef CONFIG_PROC_CMDLINE_APPEND_ANDROID_FORCE_NORMAL_BOOT
	if (strstr(saved_command_line, INITRAMFS_STR_FIND)) {
		cur_len = strlen(proc_command_line);
		if (cur_len + sizeof(ANDROID_FORCE_NORMAL_BOOT_STR) <=
		    COMMAND_LINE_SIZE)
			memcpy(proc_command_line + cur_len,
			       ANDROID_FORCE_NORMAL_BOOT_STR,
			       sizeof(ANDROID_FORCE_NORMAL_BOOT_STR));
	}
#endif
}
#endif

static int cmdline_proc_show(struct seq_file *m, void *v)
{
#if defined(CONFIG_INITRAMFS_IGNORE_SKIP_FLAG) || \
	defined(CONFIG_PROC_CMDLINE_APPEND_ANDROID_FORCE_NORMAL_BOOT)
	seq_puts(m, proc_command_line);
#else
	seq_puts(m, saved_command_line);
#endif
	seq_putc(m, '\n');
	return 0;
}

static int __init proc_cmdline_init(void)
{
	struct proc_dir_entry *pde;

#if defined(CONFIG_INITRAMFS_IGNORE_SKIP_FLAG) || \
	defined(CONFIG_PROC_CMDLINE_APPEND_ANDROID_FORCE_NORMAL_BOOT)
	proc_command_line_init();
#endif
	pde = proc_create_single("cmdline", 0, NULL, cmdline_proc_show);
	pde_make_permanent(pde);
#if defined(CONFIG_INITRAMFS_IGNORE_SKIP_FLAG) || \
	defined(CONFIG_PROC_CMDLINE_APPEND_ANDROID_FORCE_NORMAL_BOOT)
	pde->size = strlen(proc_command_line) + 1;
#else
	pde->size = saved_command_line_len + 1;
#endif
	return 0;
}
fs_initcall(proc_cmdline_init);
