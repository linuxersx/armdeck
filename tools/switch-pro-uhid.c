/*
 * DEPRECATED: 已被 tools/switchp.c（armdeck-switchp.service）取代。
 * 保留仅作早期协议验证记录，不要再打包这个文件。
 *
 * switch-pro-uhid — 原型：用 uhid 造一个 057E:2009 的 Switch Pro Controller，
 * 按公开的 Nintendo Switch 协议文档实现 USB 握手、子命令 ACK、0x30 输入报文。
 *
 * Phase 2: 读取物理 evdev 手柄（默认 /dev/input/event0）的按键/十字键，
 * 填进 0x30 报文；解析 rumble 输出并转发到物理手柄 FF。
 * IMU 目前发 0（KPA 没有 IMU；QCOM 后面接 libssc）。
 *
 * 这不是 InputPlumber 的一部分，先单独验证内核 hid-nintendo / Steam。
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <linux/input.h>
#include <linux/uhid.h>

static const unsigned char rdesc[] = {
    0x05, 0x01, 0x15, 0x00, 0x09, 0x04, 0xA1, 0x01,
    0x85, 0x30, 0x05, 0x01, 0x05, 0x09, 0x19, 0x01,
    0x29, 0x0A, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01,
    0x95, 0x0A, 0x55, 0x00, 0x65, 0x00, 0x81, 0x02,
    0x05, 0x09, 0x19, 0x0B, 0x29, 0x0E, 0x15, 0x00,
    0x25, 0x01, 0x75, 0x01, 0x95, 0x04, 0x81, 0x02,
    0x75, 0x01, 0x95, 0x02, 0x81, 0x03,
    0x0B, 0x01, 0x00, 0x01, 0x00, 0xA1, 0x00,
    0x0B, 0x30, 0x00, 0x01, 0x00,
    0x0B, 0x31, 0x00, 0x01, 0x00,
    0x0B, 0x32, 0x00, 0x01, 0x00,
    0x0B, 0x35, 0x00, 0x01, 0x00,
    0x15, 0x00, 0x27, 0xFF, 0xFF, 0x00, 0x00,
    0x75, 0x10, 0x95, 0x04, 0x81, 0x02, 0xC0,
    0x0B, 0x39, 0x00, 0x01, 0x00, 0x15, 0x00, 0x25, 0x07,
    0x35, 0x00, 0x46, 0x3B, 0x01, 0x65, 0x14, 0x75, 0x04,
    0x95, 0x01, 0x81, 0x02,
    0x05, 0x09, 0x19, 0x0F, 0x29, 0x12, 0x15, 0x00,
    0x25, 0x01, 0x75, 0x01, 0x95, 0x04, 0x81, 0x02,
    0x75, 0x08, 0x95, 0x34, 0x81, 0x03,
    0x06, 0x00, 0xFF, 0x85, 0x21, 0x09, 0x01,
    0x75, 0x08, 0x95, 0x3F, 0x81, 0x03,
    0x85, 0x81, 0x09, 0x02, 0x75, 0x08, 0x95, 0x3F, 0x81, 0x03,
    0x85, 0x01, 0x09, 0x03, 0x75, 0x08, 0x95, 0x3F, 0x91, 0x83,
    0x85, 0x10, 0x09, 0x04, 0x75, 0x08, 0x95, 0x3F, 0x91, 0x83,
    0x85, 0x80, 0x09, 0x05, 0x75, 0x08, 0x95, 0x3F, 0x91, 0x83,
    0x85, 0x82, 0x09, 0x06, 0x75, 0x08, 0x95, 0x3F, 0x91, 0x83,
    0xC0,
};

static int ufd = -1;
static int evfd = -1;
static int ffid = -1;
static uint8_t seq;
static int streaming;
static uint8_t last_reply[64];
static uint8_t btn3, btn4, btn5;
static int hatx, haty;
static int rumble_on;
static int verbose = 1;
static int iio_x = -1, iio_y = -1, iio_z = -1;
static unsigned long rep_count;
static double iio_scale = 1.0;

static void send_input(const uint8_t *data, size_t len)
{
    struct uhid_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = UHID_INPUT2;
    ev.u.input2.size = (uint16_t)len;
    memcpy(ev.u.input2.data, data, len);
    if (write(ufd, &ev, sizeof(ev)) < 0)
        perror("write UHID_INPUT2");
}

static void send_usb_ack(uint8_t cmd)
{
    uint8_t r[64];
    memset(r, 0, sizeof(r));
    r[0] = 0x81;
    r[1] = cmd;
    send_input(r, 2);
}

static void send_subcmd_ack(uint8_t sub, const uint8_t *data, size_t len,
                            uint8_t ack)
{
    uint8_t r[64];
    memset(r, 0, sizeof(r));
    r[0] = 0x21;
    r[1] = seq++;
    r[2] = 0x80;
    r[12] = 0x00;
    r[13] = ack;
    r[14] = sub;
    if (len > 34)
        len = 34;
    memcpy(r + 15, data, len);
    send_input(r, 49);
    memcpy(last_reply, r, 49);
}

static void handle_subcmd(const uint8_t *d, size_t size)
{
    if (size < 11)
        return;
    uint8_t sub = d[10];

    switch (sub) {
    case 0x02: {
        uint8_t info[12] = {
            0x03, 0x48, 0x03, 0x02,
            0x72, 0x98, 0x49, 0x7f, 0x03, 0x00,
            0x01, 0x01,
        };
        send_subcmd_ack(sub, info, sizeof(info), 0x82);
        break;
    }
    case 0x03:
        send_subcmd_ack(sub, (const uint8_t[]){0x00}, 1, 0x80);
        if (size >= 12 && d[11] == 0x30)
            streaming = 1;
        break;
    case 0x40:
    case 0x41:
    case 0x48:
    case 0x30:
    case 0x31:
    case 0x38:
    case 0x50:
        send_subcmd_ack(sub, (const uint8_t[]){0x00}, 1, 0x80);
        break;
    case 0x10: {
        uint8_t out[34];
        memset(out, 0, sizeof(out));
        if (size >= 16) {
            out[0] = d[11]; out[1] = d[12]; out[2] = d[13];
            out[3] = d[14]; out[4] = d[15];
        }
        /* 0x6020: IMU factory calibration. 返回默认 scale，避免内核
         * 把全 0 当成有效校准导致 IMU 数值恒为 0。 */
        if (out[0] == 0x20 && out[1] == 0x60 && out[4] >= 0x18) {
            static const uint8_t imu_cal[24] = {
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x40, 0x00, 0x40, 0x00, 0x40,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x3b, 0x34, 0x3b, 0x34, 0x3b, 0x34,
            };
            memcpy(out + 5, imu_cal, sizeof(imu_cal));
        }
        send_subcmd_ack(sub, out, 34, 0x90);
        break;
    }
    default:
        send_subcmd_ack(sub, (const uint8_t[]){0x03}, 1, 0x80);
        break;
    }
}

static int read_int_file(const char *path)
{
    char buf[32];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n;

    if (fd < 0)
        return 0;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buf[n] = 0;
    return atoi(buf);
}

static void imu_init(void)
{
    char path[128];

    for (int i = 0; i < 16; i++) {
        char name[64] = {0};
        int fd;

        snprintf(path, sizeof(path),
                 "/sys/bus/iio/devices/iio:device%d/name", i);
        fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            continue;
        if (read(fd, name, sizeof(name) - 1) > 0 &&
            strstr(name, "mc3416")) {
            close(fd);
            snprintf(path, sizeof(path),
                     "/sys/bus/iio/devices/iio:device%d/in_accel_x_raw", i);
            iio_x = open(path, O_RDONLY | O_CLOEXEC);
            snprintf(path, sizeof(path),
                     "/sys/bus/iio/devices/iio:device%d/in_accel_y_raw", i);
            iio_y = open(path, O_RDONLY | O_CLOEXEC);
            snprintf(path, sizeof(path),
                     "/sys/bus/iio/devices/iio:device%d/in_accel_z_raw", i);
            iio_z = open(path, O_RDONLY | O_CLOEXEC);
            snprintf(path, sizeof(path),
                     "/sys/bus/iio/devices/iio:device%d/in_accel_scale", i);
            {
                char buf[32];
                int sfd = open(path, O_RDONLY | O_CLOEXEC);

                if (sfd >= 0) {
                    ssize_t n = read(sfd, buf, sizeof(buf) - 1);

                    close(sfd);
                    if (n > 0) {
                        buf[n] = 0;
                        iio_scale = atof(buf);
                    }
                }
            }
            fprintf(stderr, "imu: mc3416 iio:device%d scale=%g\n",
                    i, iio_scale);
            return;
        }
        close(fd);
    }
}

static int read_fd_int(int fd)
{
    char buf[32];
    ssize_t n;

    if (fd < 0)
        return 0;
    if (lseek(fd, 0, SEEK_SET) < 0)
        return 0;
    n = read(fd, buf, sizeof(buf) - 1);
    if (n <= 0)
        return 0;
    buf[n] = 0;
    return atoi(buf);
}

static void imu_sample(int16_t out[6])
{
    double ax, ay, az;

    memset(out, 0, 12);
    if (iio_x < 0)
        return;
    ax = read_fd_int(iio_x) * iio_scale / 9.80665;
    ay = read_fd_int(iio_y) * iio_scale / 9.80665;
    az = read_fd_int(iio_z) * iio_scale / 9.80665;
    /* LSM6DS3 ±8g: 4096 LSB/g */
    out[0] = (int16_t)(ax * 4096);
    out[1] = (int16_t)(ay * 4096);
    out[2] = (int16_t)(az * 4096);
}

static void send_report_30(void)
{
    uint8_t r[49];
    memset(r, 0, sizeof(r));
    r[0] = 0x30;
    r[1] = seq++;
    r[2] = 0x80;
    r[3] = btn3;
    r[4] = btn4;
    r[5] = btn5;
    if (haty < 0) r[5] |= 0x02; /* up */
    if (haty > 0) r[5] |= 0x01; /* down */
    if (hatx < 0) r[5] |= 0x08; /* left */
    if (hatx > 0) r[5] |= 0x04; /* right */

    /* neutral sticks 0x800 */
    r[6] = 0x00; r[7] = 0x08; r[8] = 0x80;
    r[9] = 0x00; r[10] = 0x08; r[11] = 0x80;
    /* 3 IMU frames: acc xyz + gyro xyz, 12 bytes each */
    {
        int16_t imu[6];

        imu_sample(imu);
        if (getenv("SPU_IMU_TEST"))
            imu[0] = (int16_t)((seq & 0x3f) * 400);
        for (int f = 0; f < 3; f++) {
            imu[0] += f;    /* 避免三帧完全相同被 input core 去重 */
            memcpy(r + 13 + f * 12, imu, 12);
        }
        if (++rep_count % 120 == 0)
            fprintf(stderr, "rep=%lu imu0=%d imu2=%d\n",
                    rep_count, imu[0], imu[2]);
    }
    send_input(r, sizeof(r));
}

static void ff_set(int on)
{
    struct input_event ie;
    if (evfd < 0 || ffid < 0 || on == rumble_on)
        return;
    memset(&ie, 0, sizeof(ie));
    ie.type = EV_FF;
    ie.code = (uint16_t)ffid;
    ie.value = on;
    ssize_t wr = write(evfd, &ie, sizeof(ie));

    fprintf(stderr, "ff_set on=%d id=%d wr=%zd errno=%d\n",
            on, ffid, wr, wr < 0 ? errno : 0);
    rumble_on = on;
}

static void handle_rumble(const uint8_t *data)
{
    static const uint8_t neutral[8] = {0x00, 0x01, 0x40, 0x40,
                                       0x00, 0x01, 0x40, 0x40};
    static const uint8_t zero[8] = {0};
    int on = memcmp(data, neutral, 8) != 0 && memcmp(data, zero, 8) != 0;

    fprintf(stderr, "rumble %s data %02x %02x %02x %02x %02x %02x %02x %02x\n",
            on ? "ON" : "off", data[0], data[1], data[2], data[3],
            data[4], data[5], data[6], data[7]);
    ff_set(on);
}

static void handle_phys_key(uint16_t code, int value)
{
    int press = value != 0;
    /* 0x30 byte3 (right): Y=0x01 X=0x02 B=0x04 A=0x08 R=0x40 ZR=0x80 */
    /* 0x30 byte5 (left): down=0x01 up=0x02 right=0x04 left=0x08 L=0x40 ZL=0x80 */
    switch (code) {
    case BTN_SOUTH: if (press) btn3 |= 0x08; else btn3 &= ~0x08; break; /* A */
    case BTN_EAST:  if (press) btn3 |= 0x04; else btn3 &= ~0x04; break; /* B */
    case BTN_NORTH: if (press) btn3 |= 0x02; else btn3 &= ~0x02; break; /* X */
    case BTN_WEST:  if (press) btn3 |= 0x01; else btn3 &= ~0x01; break; /* Y */
    case BTN_TL:    if (press) btn5 |= 0x40; else btn5 &= ~0x40; break; /* L */
    case BTN_TR:    if (press) btn3 |= 0x40; else btn3 &= ~0x40; break; /* R */
    case BTN_TL2:   if (press) btn5 |= 0x80; else btn5 &= ~0x80; break; /* ZL */
    case BTN_TR2:   if (press) btn3 |= 0x80; else btn3 &= ~0x80; break; /* ZR */
    case BTN_SELECT: if (press) btn4 |= 0x01; else btn4 &= ~0x01; break; /* Minus */
    case BTN_START:  if (press) btn4 |= 0x02; else btn4 &= ~0x02; break; /* Plus */
    case BTN_MODE:   if (press) btn4 |= 0x10; else btn4 &= ~0x10; break; /* Home */
    case BTN_THUMBL: if (press) btn4 |= 0x08; else btn4 &= ~0x08; break;
    case BTN_THUMBR: if (press) btn4 |= 0x04; else btn4 &= ~0x04; break;
    case BTN_TRIGGER_HAPPY3: if (press) btn4 |= 0x20; else btn4 &= ~0x20; break; /* Capture */
    default: break;
    }
}

static void handle_phys_abs(uint16_t code, int value)
{
    if (code == ABS_HAT0X) hatx = value;
    else if (code == ABS_HAT0Y) haty = value;
}

static int setup_ff(void)
{
    struct ff_effect e;
    memset(&e, 0, sizeof(e));
    e.type = FF_RUMBLE;
    e.id = -1;
    e.u.rumble.strong_magnitude = 0xffff;
    e.u.rumble.weak_magnitude = 0xffff;
    e.replay.length = 60000;
    if (ioctl(evfd, EVIOCSFF, &e) < 0) {
        perror("EVIOCSFF");
        return -1;
    }
    ffid = e.id;
    return 0;
}

static int uhid_create(void)
{
    struct uhid_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = UHID_CREATE2;
    snprintf((char *)ev.u.create2.name, sizeof(ev.u.create2.name),
             "Nintendo Switch Pro Controller");
    snprintf((char *)ev.u.create2.phys, sizeof(ev.u.create2.phys),
             "usb-0000:00:14.0-1/input0");
    snprintf((char *)ev.u.create2.uniq, sizeof(ev.u.create2.uniq),
             "7c:bb:8a:ea:30:57");
    ev.u.create2.rd_size = sizeof(rdesc);
    memcpy(ev.u.create2.rd_data, rdesc, sizeof(rdesc));
    ev.u.create2.bus = BUS_USB;
    ev.u.create2.vendor = 0x057e;
    ev.u.create2.product = 0x2009;
    ev.u.create2.version = 0x0001;
    return write(ufd, &ev, sizeof(ev));
}

int main(int argc, char **argv)
{
    const char *evpath = argc > 1 ? argv[1] : "/dev/input/event0";
    struct uhid_event ev;
    struct pollfd pfd[2];
    long last_send = 0;

    if (argc > 2)
        verbose = atoi(argv[2]);

    evfd = open(evpath, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (evfd < 0) {
        perror(evpath);
        return 1;
    }
    if (ioctl(evfd, EVIOCGRAB, 1) < 0) {
        perror("EVIOCGRAB (InputPlumber still running?)");
        return 1;
    }
    if (setup_ff() < 0)
        fprintf(stderr, "ff disabled\n");

    ufd = open("/dev/uhid", O_RDWR | O_CLOEXEC);
    if (ufd < 0) {
        perror("/dev/uhid");
        return 1;
    }
    if (uhid_create() < 0) {
        perror("UHID_CREATE2");
        return 1;
    }
    imu_init();
    fprintf(stderr, "switch-pro-uhid: 057e:2009, source %s\n", evpath);

    pfd[0].fd = ufd;
    pfd[0].events = POLLIN;
    pfd[1].fd = evfd;
    pfd[1].events = POLLIN;

    for (;;) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        long now = ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
        int timeout = streaming ? 8 : 200;

        if (poll(pfd, 2, timeout) > 0) {
            if (pfd[0].revents & POLLIN) {
                if (read(ufd, &ev, sizeof(ev)) > 0) {
                    switch (ev.type) {
                    case UHID_OUTPUT: {
                        const uint8_t *d = ev.u.output.data;
                        size_t sz = ev.u.output.size;
                        if (verbose >= 2) {
                            fprintf(stderr, "OUT %02x:", d[0]);
                            for (size_t i = 0; i < sz && i < 16; i++)
                                fprintf(stderr, " %02x", d[i]);
                            fprintf(stderr, "\n");
                        }
                        if (d[0] == 0x80) {
                            if (sz >= 2 && (d[1] == 0x02 || d[1] == 0x03))
                                send_usb_ack(d[1]);
                        } else if (d[0] == 0x01) {
                            if (sz >= 10)
                                handle_rumble(d + 2);
                            handle_subcmd(d, sz);
                        } else if (d[0] == 0x10) {
                            if (sz >= 10)
                                handle_rumble(d + 2);
                        }
                        break;
                    }
                    case UHID_GET_REPORT:
                        if (ev.u.get_report.rnum == 0x02)
                            send_input(last_reply, 49);
                        break;
                    default:
                        break;
                    }
                }
            }
            if (pfd[1].revents & POLLIN) {
                struct input_event ie[32];
                ssize_t n;
                while ((n = read(evfd, ie, sizeof(ie))) > 0) {
                    int cnt = (int)(n / (ssize_t)sizeof(ie[0]));
                    for (int i = 0; i < cnt; i++) {
                        if (ie[i].type == EV_KEY)
                            handle_phys_key(ie[i].code, ie[i].value);
                        else if (ie[i].type == EV_ABS)
                            handle_phys_abs(ie[i].code, ie[i].value);
                    }
                }
            }
        }
        clock_gettime(CLOCK_MONOTONIC, &ts);
        now = ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
        if (streaming && now - last_send >= 8) {
            send_report_30();
            last_send = now;
        }
    }
    return 0;
}
