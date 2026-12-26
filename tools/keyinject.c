// 通过 /dev/uinput 注入 Super+S，触发 gamescope 内置截图（验证合成内容是否为黑）
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>

static void emit(int fd, int type, int code, int val)
{
    struct input_event ev = { 0 };
    ev.type = type;
    ev.code = code;
    ev.value = val;
    write(fd, &ev, sizeof(ev));
}

int main(void)
{
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        perror("open /dev/uinput");
        return 1;
    }

    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_EVBIT, EV_SYN);
    ioctl(fd, UI_SET_KEYBIT, KEY_LEFTMETA);
    ioctl(fd, UI_SET_KEYBIT, KEY_S);

    struct uinput_setup usetup;
    memset(&usetup, 0, sizeof(usetup));
    usetup.id.bustype = BUS_USB;
    usetup.id.vendor = 0x1234;
    usetup.id.product = 0x5678;
    strcpy(usetup.name, "konkr-keyinject");
    ioctl(fd, UI_DEV_SETUP, &usetup);
    if (ioctl(fd, UI_DEV_CREATE) < 0) {
        perror("UI_DEV_CREATE");
        return 1;
    }
    sleep(2);

    emit(fd, EV_KEY, KEY_LEFTMETA, 1);
    emit(fd, EV_SYN, SYN_REPORT, 0);
    usleep(100000);
    emit(fd, EV_KEY, KEY_S, 1);
    emit(fd, EV_SYN, SYN_REPORT, 0);
    usleep(100000);
    emit(fd, EV_KEY, KEY_S, 0);
    emit(fd, EV_SYN, SYN_REPORT, 0);
    usleep(100000);
    emit(fd, EV_KEY, KEY_LEFTMETA, 0);
    emit(fd, EV_SYN, SYN_REPORT, 0);

    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    puts("injected Super+S");
    return 0;
}
