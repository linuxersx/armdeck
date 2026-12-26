/*
 * armdeck-reboot-syscall - raw reboot(2) helper for ArmDeck.
 *
 * systemd deliberately does not pass the reboot argument to reboot(2)
 * (it only forwards it to a VM/container supervisor), so
 * `systemctl reboot bootloader` cannot reach the Qualcomm ABL.  This
 * helper performs the syscall directly:
 *
 *   reboot(LINUX_REBOOT_CMD_RESTART2, "bootloader")
 *
 * which the ABL maps to FASTBOOT_MODE (and "recovery" to RECOVERY_MODE).
 * It is also used by the initramfs fallback where systemctl does not exist.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <linux/reboot.h>

static int raw_reboot(int cmd, const char *arg)
{
	return (int)syscall(SYS_reboot, LINUX_REBOOT_MAGIC1,
			    LINUX_REBOOT_MAGIC2, cmd, arg);
}

int main(int argc, char **argv)
{
	const char *target = argc > 1 ? argv[1] : "reboot";
	int cmd;

	if (!strcmp(target, "reboot") || !strcmp(target, "plain") ||
	    !strcmp(target, "normal"))
		cmd = LINUX_REBOOT_CMD_RESTART;
	else if (!strcmp(target, "poweroff"))
		cmd = LINUX_REBOOT_CMD_POWER_OFF;
	else if (!strcmp(target, "bootloader") || !strcmp(target, "fastboot") ||
		 !strcmp(target, "recovery") || !strcmp(target, "sideload"))
		cmd = LINUX_REBOOT_CMD_RESTART2;
	else {
		fprintf(stderr,
			"usage: %s reboot|poweroff|bootloader|fastboot|recovery|sideload\n",
			argv[0]);
		return 2;
	}

	sync();
	if (raw_reboot(cmd, cmd == LINUX_REBOOT_CMD_RESTART2 ? target : NULL) == 0)
		return 0;

	perror("reboot");
	return 1;
}
