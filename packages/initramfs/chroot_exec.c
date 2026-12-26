/*
 * chroot_exec NEWROOT INIT [args...]
 *
 * 把 NEWROOT 变成当前 mount namespace 的根，再 exec INIT。
 *
 * 不能只用 chroot()：内核的 create_user_ns() 会检查
 * current_chrooted()，只要进程的 fs->root 和 mnt_ns->root 不是同一个
 * mount，就返回 -EPERM。用 chroot() 切换根文件系统后，userns 在整个
 * 系统里都会被禁掉（upower 的 PrivateUsers=yes、Flatpak/bwrap、
 * Steam pressure-vessel 全部失败）。
 *
 * 这里用 switch_root 的做法：
 *   chdir(newroot);
 *   mount(".", "/", NULL, MS_MOVE, NULL);  // 新根挂到 /
 *   chroot(".");
 * 这样 fs->root == mnt_ns->root，current_chrooted() 为 false。
 * 如果 MS_MOVE 失败（NEWROOT 不是独立 mount），退回旧的 chroot() 行为，
 * 至少还能启动。
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s NEWROOT INIT [args...]\n", argv[0]);
        return 2;
    }

    if (chdir(argv[1]) != 0) {
        fprintf(stderr, "chdir(%s): %s\n", argv[1], strerror(errno));
        return 1;
    }

    if (mount(".", "/", NULL, MS_MOVE, NULL) != 0) {
        fprintf(stderr, "switch_root: MS_MOVE failed: %s (falling back to chroot)\n",
                strerror(errno));
        if (chroot(".") != 0) {
            fprintf(stderr, "chroot(%s): %s\n", argv[1], strerror(errno));
            return 1;
        }
    } else if (chroot(".") != 0) {
        fprintf(stderr, "chroot(/): %s\n", strerror(errno));
        return 1;
    }

    if (chdir("/") != 0) {
        fprintf(stderr, "chdir(/): %s\n", strerror(errno));
        return 1;
    }

    execv(argv[2], &argv[2]);
    fprintf(stderr, "execv(%s): %s\n", argv[2], strerror(errno));
    return 1;
}
