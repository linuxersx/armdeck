/*
 * armdeck-switchp — 发布真实 057E:2009 Switch Pro（uhid）。
 *
 * 读取物理手柄 evdev；Air Mini 还会合并 mtk-gamepad 的摇杆/扳机。
 * 按公开的 Nintendo Switch 协议实现 USB 握手、子命令 ACK 和 0x30 报文；
 * IMU 来自 KPA 的 MC3416 IIO 或 QCOM 的 libssc。
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <dlfcn.h>
#include <glib.h>
#include <glib-object.h>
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
static int auxfd = -1;
static int ffid = -1;
static uint8_t seq;
static int streaming;
static uint8_t last_reply[64];
static uint8_t btn3, btn4, btn5;
static int hatx, haty;
static int stick12[4] = { 2048, 2048, 2048, 2048 };
static int rumble_on;
static int verbose = 1;
static int swap_ab;
static int swap_xy;
static int iio_x = -1, iio_y = -1, iio_z = -1;
static unsigned long rep_count;
static pthread_mutex_t ssc_lock = PTHREAD_MUTEX_INITIALIZER;
static float ssc_acc[3], ssc_gyro[3];
static int ssc_ok;

struct axis_range {
    int code;
    int min, max;
    int raw;
    int present;
    int center;
    int dz;
};
static struct axis_range axes[] = {
    { ABS_X, 0, 0, 0, 0, 0, 0 },
    { ABS_Y, 0, 0, 0, 0, 0, 0 },
    { ABS_RX, 0, 0, 0, 0, 0, 0 },
    { ABS_RY, 0, 0, 0, 0, 0, 0 },
    { ABS_Z, 0, 0, 0, 0, 0, 0 },
    { ABS_RZ, 0, 0, 0, 0, 0, 0 },
};
static struct axis_range *find_axis(int code)
{
    for (size_t i = 0; i < sizeof(axes) / sizeof(axes[0]); i++)
        if (axes[i].code == code)
            return &axes[i];
    return NULL;
}

/* rsinput 驱动提供 axis_*_center 模块参数，可以直接在驱动里把物理零点
 * 搬到 0，这样它的 70 计数死区也围绕真实零点生效。返回 -99999 表示
 * 当前不是 rsinput 设备（没有该 sysfs 接口）。 */
static const char *stick_center_params[4] = {
    "/sys/module/rsinput/parameters/axis_leftx_center",
    "/sys/module/rsinput/parameters/axis_lefty_center",
    "/sys/module/rsinput/parameters/axis_rightx_center",
    "/sys/module/rsinput/parameters/axis_righty_center",
};

static int sysfs_read_int(const char *path)
{
    FILE *f = fopen(path, "r");
    int v;

    if (!f)
        return -99999;
    if (fscanf(f, "%d", &v) != 1)
        v = -99999;
    fclose(f);
    return v;
}

static int sysfs_write_int(const char *path, int v)
{
    FILE *f = fopen(path, "w");
    int rc = 0;

    if (!f)
        return -1;
    if (fprintf(f, "%d\n", v) < 0)
        rc = -1;
    if (fclose(f) != 0)
        rc = -1;
    return rc;
}
static int stick_index(int code)
{
    switch (code) {
    case ABS_X:  return 0;
    case ABS_Y:  return 1;
    case ABS_RX: return 2;
    case ABS_RY: return 3;
    default:     return -1;
    }
}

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
        /* 0x603d/0x6046: 左右摇杆工厂校准。全 0 会被内核判为无效并
         * 退回 center=2000 的默认值，而我们的中位是 2048，结果两个
         * 摇杆都恒偏 (2048-2000)*32767/1500 = +1048（上/右漂移）。
         * 返回 center=2048、上下各 1500 的对称校准。 */
        if (out[0] == 0x3d && out[1] == 0x60) {
            static const uint8_t left_cal[9] = {
                0xdc, 0xc5, 0x5c,   /* max above x/y = 1500 */
                0x00, 0x08, 0x80,   /* center x/y = 2048 */
                0xdc, 0xc5, 0x5c,   /* min below x/y = 1500 */
            };
            memcpy(out + 5, left_cal, sizeof(left_cal));
        } else if (out[0] == 0x46 && out[1] == 0x60) {
            static const uint8_t right_cal[9] = {
                0x00, 0x08, 0x80,   /* center x/y = 2048 */
                0xdc, 0xc5, 0x5c,   /* min below x/y = 1500 */
                0xdc, 0xc5, 0x5c,   /* max above x/y = 1500 */
            };
            memcpy(out + 5, right_cal, sizeof(right_cal));
        }
        /* 0x6020：IMU 工厂校准。返回默认 scale，避免内核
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

static void ssc_on_acc(void *obj, float x, float y, float z, void *user)
{
    (void)obj; (void)user;
    pthread_mutex_lock(&ssc_lock);
    ssc_acc[0] = x; ssc_acc[1] = y; ssc_acc[2] = z;
    ssc_ok = 1;
    pthread_mutex_unlock(&ssc_lock);
}

static void ssc_on_gyro(void *obj, float x, float y, float z, void *user)
{
    (void)obj; (void)user;
    pthread_mutex_lock(&ssc_lock);
    ssc_gyro[0] = x; ssc_gyro[1] = y; ssc_gyro[2] = z;
    ssc_ok = 1;
    pthread_mutex_unlock(&ssc_lock);
}

typedef void *(*ssc_new_sync_fn)(void *cancellable, GError **error);
typedef gboolean (*ssc_open_sync_fn)(void *self, void *cancellable, GError **error);
typedef void (*ssc_set_rate_fn)(void *self, gfloat rate);

struct ssc_ctx {
    ssc_new_sync_fn acc_new, gyro_new;
    ssc_open_sync_fn acc_open, gyro_open;
    ssc_set_rate_fn set_rate;
    void *acc, *gyro;
    int attempts;
};

static gboolean ssc_try_open(gpointer data)
{
    struct ssc_ctx *c = data;
    GError *err = NULL;

    if (!c->acc) {
        c->acc = c->acc_new(NULL, &err);
        if (c->acc) {
            g_signal_connect(c->acc, "measurement",
                             G_CALLBACK(ssc_on_acc), NULL);
            c->set_rate(c->acc, 200.0f);
            if (!c->acc_open(c->acc, NULL, &err)) {
                if (c->attempts == 0)
                    fprintf(stderr, "ssc: accel open failed: %s\n",
                            err ? err->message : "?");
                /* libssc 在 open 失败后仍可能持有 report callback，
                 * 不能 unref（会变成悬空指针）；宁可泄漏一个对象。 */
                g_clear_error(&err);
                c->acc = NULL;
            } else {
                fprintf(stderr, "ssc: accel opened\n");
            }
        }
        g_clear_error(&err);
    }
    err = NULL;
    if (!c->gyro) {
        c->gyro = c->gyro_new(NULL, &err);
        if (c->gyro) {
            g_signal_connect(c->gyro, "measurement",
                             G_CALLBACK(ssc_on_gyro), NULL);
            c->set_rate(c->gyro, 200.0f);
            if (!c->gyro_open(c->gyro, NULL, &err)) {
                if (c->attempts == 0)
                    fprintf(stderr, "ssc: gyro open failed: %s\n",
                            err ? err->message : "?");
                g_clear_error(&err);
                c->gyro = NULL;
            } else {
                fprintf(stderr, "ssc: gyro opened\n");
            }
        }
        g_clear_error(&err);
    }
    c->attempts++;
    if (c->acc && c->gyro)
        return G_SOURCE_REMOVE;
    /* SSC 可能在 armdeck-ssc/hexagonrpcd 完全就绪前还不可用，一直重试。 */
    return G_SOURCE_CONTINUE;
}

static int has_ssc_hw(void)
{
    char buf[512] = {0};
    int fd = open("/sys/firmware/devicetree/base/compatible",
                  O_RDONLY | O_CLOEXEC);
    ssize_t n;

    if (fd < 0)
        return 0;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return 0;
    for (char *p = buf; p < buf + n; p += strlen(p) + 1) {
        if (strstr(p, "qcom,") || strstr(p, "qcs,") ||
            strstr(p, "ayn,"))
            return 1;
    }
    return 0;
}

static gpointer ssc_thread(gpointer arg)
{
    void *h;
    struct ssc_ctx *c;
    GMainLoop *loop;
    gboolean retry;

    (void)arg;
    h = dlopen("libssc.so.2", RTLD_NOW);
    if (!h)
        return NULL;

    c = g_new0(struct ssc_ctx, 1);
    c->acc_new = (ssc_new_sync_fn)dlsym(h, "ssc_sensor_accelerometer_new_sync");
    c->gyro_new = (ssc_new_sync_fn)dlsym(h, "ssc_sensor_gyroscope_new_sync");
    c->acc_open = (ssc_open_sync_fn)dlsym(h, "ssc_sensor_accelerometer_open_sync");
    c->gyro_open = (ssc_open_sync_fn)dlsym(h, "ssc_sensor_gyroscope_open_sync");
    c->set_rate = (ssc_set_rate_fn)dlsym(h, "ssc_sensor_set_sample_rate");
    if (!c->acc_new || !c->gyro_new || !c->acc_open || !c->gyro_open ||
        !c->set_rate) {
        fprintf(stderr, "ssc: libssc symbols missing\n");
        g_free(c);
        return NULL;
    }

    /*
     * 不能用私有 GMainContext 并 push_thread_default()：libssc 的
     * *_new_sync/open_sync 在这种环境下会死循环（Odin3 上实测一个线程
     * 92% CPU、整机 90°C+，fake-dozed 时也不停）。本进程主线程只跑
     * poll()，不碰 GLib，所以这里直接让专用线程运行默认主上下文。
     */
    loop = g_main_loop_new(NULL, FALSE);

    retry = ssc_try_open(c);
    if (retry == G_SOURCE_CONTINUE)
        g_timeout_add_seconds_full(G_PRIORITY_DEFAULT, 2, ssc_try_open,
                                   c, NULL);
    g_main_loop_run(loop);
    return NULL;
}

static void imu_sample(int16_t out[6])
{
    double ax, ay, az;

    memset(out, 0, 12);
    pthread_mutex_lock(&ssc_lock);
    if (ssc_ok) {
        /* libssc：加速度 m/s²，陀螺仪 rad/s */
        ax = ssc_acc[0] / 9.80665;
        ay = ssc_acc[1] / 9.80665;
        az = ssc_acc[2] / 9.80665;
        out[0] = (int16_t)(ax * 4096);
        out[1] = (int16_t)(ay * 4096);
        out[2] = (int16_t)(az * 4096);
        out[3] = (int16_t)(ssc_gyro[0] * 57.2958 * 16.384);
        out[4] = (int16_t)(ssc_gyro[1] * 57.2958 * 16.384);
        out[5] = (int16_t)(ssc_gyro[2] * 57.2958 * 16.384);
        pthread_mutex_unlock(&ssc_lock);
        return;
    }
    pthread_mutex_unlock(&ssc_lock);
    if (iio_x < 0)
        return;
    ax = read_fd_int(iio_x) * iio_scale / 9.80665;
    ay = read_fd_int(iio_y) * iio_scale / 9.80665;
    az = read_fd_int(iio_z) * iio_scale / 9.80665;
    /* LSM6DS3 ±8g：4096 LSB/g */
    out[0] = (int16_t)(ax * 4096);
    out[1] = (int16_t)(ay * 4096);
    out[2] = (int16_t)(az * 4096);
}

static int norm_axis(int code);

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

    {
        int lx = stick12[0], ly = stick12[1];
        int rx = stick12[2], ry = stick12[3];
        struct axis_range *lz = find_axis(ABS_Z);
        struct axis_range *rz = find_axis(ABS_RZ);

        r[6] = lx & 0xff;
        r[7] = ((lx >> 8) & 0x0f) | ((ly & 0x0f) << 4);
        r[8] = (ly >> 4) & 0xff;
        r[9] = rx & 0xff;
        r[10] = ((rx >> 8) & 0x0f) | ((ry & 0x0f) << 4);
        r[11] = (ry >> 4) & 0xff;
        if (lz && lz->present &&
            lz->raw > lz->min + (lz->max - lz->min) / 8)
            r[5] |= 0x80;   /* ZL */
        if (rz && rz->present &&
            rz->raw > rz->min + (rz->max - rz->min) / 8)
            r[3] |= 0x80;   /* ZR */
    }
    /* 3 帧 IMU：加速度 xyz + 陀螺仪 xyz，每帧 12 字节 */
    {
        int16_t imu[6];

        imu_sample(imu);
        if (getenv("SPU_IMU_TEST"))
            imu[0] = (int16_t)((seq & 0x3f) * 400);
        for (int f = 0; f < 3; f++) {
            imu[0] += f;    /* 避免三帧完全相同被 input core 去重 */
            memcpy(r + 13 + f * 12, imu, 12);
        }
        if (verbose >= 2 && ++rep_count % 120 == 0)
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

    if (wr < 0)
        fprintf(stderr, "ff_set on=%d: %s\n", on, strerror(errno));
    rumble_on = on;
}

static void handle_rumble(const uint8_t *data)
{
    static const uint8_t neutral[8] = {0x00, 0x01, 0x40, 0x40,
                                       0x00, 0x01, 0x40, 0x40};
    static const uint8_t zero[8] = {0};
    int on = memcmp(data, neutral, 8) != 0 && memcmp(data, zero, 8) != 0;

    if (verbose >= 2)
        fprintf(stderr, "rumble %s data %02x %02x %02x %02x %02x %02x %02x %02x\n",
                on ? "ON" : "off", data[0], data[1], data[2], data[3],
                data[4], data[5], data[6], data[7]);
    ff_set(on);
}

static bool compat_has(const char *needle)
{
    char buf[1024];
    int fd = open("/sys/firmware/devicetree/base/compatible",
                  O_RDONLY | O_CLOEXEC);
    ssize_t n;

    if (fd < 0)
        return false;
    n = read(fd, buf, sizeof(buf));
    close(fd);
    if (n <= 0)
        return false;
    for (char *p = buf; p < buf + n; p += strlen(p) + 1) {
        if (!strcmp(p, needle))
            return true;
    }
    return false;
}

/*
 * rsinput 按物理位置上报 BTN_SOUTH/EAST/NORTH/WEST，而虚拟 Switch 报文
 * 需要按“丝的按键标签”填 A/B/X/Y。不同机型的按键布局不同：
 *   - Odin3 / Odin3 Portal / Odin2 / Thor：任天堂布局，只需交换 A/B；
 *   - Odin2 Portal（以及 Odin2 Mini）：Xbox 布局，A 在下/B 在右/X 在左/Y 在上，
 *     需要交换 X/Y 把物理位置映射成 Switch 标签，A/B 不交换。
 */
static void detect_pad_layout(void)
{
    if (compat_has("ayn,odin2portal") || compat_has("ayn,odin2mini")) {
        swap_ab = 0;
        swap_xy = 1;
    } else if (compat_has("ayn,odin2") || compat_has("ayn,odin3") ||
               compat_has("ayn,odin3portal") || compat_has("ayn,thor")) {
        swap_ab = 1;
        swap_xy = 0;
    }
}

/*
 * 物理截图键（Odin3 的 BTN_BACK、KPA/Air Mini 的 BTN_TRIGGER_HAPPY3）
 * 仍写进虚拟 Switch Pro 的 Capture 位；内核 hid-nintendo 已改为把
 * JC_BTN_CAP 上报为 KEY_RECORD，太极 hotkeyd 可直接识别，不再需要
 * 额外的 ArmDeck Switch Share uinput 设备。
 */
static void handle_phys_key(uint16_t code, int value)
{
    int press = value != 0;
    /* 0x30 字节 3（右侧）：Y=0x01 X=0x02 B=0x04 A=0x08 R=0x40 ZR=0x80 */
    /* 0x30 字节 5（左侧）：下=0x01 上=0x02 右=0x04 左=0x08 L=0x40 ZL=0x80 */
    switch (code) {
    case BTN_SOUTH: {
        uint8_t bit = swap_ab ? 0x04 : 0x08; /* Odin: SOUTH=B, 否则 A */
        if (press) btn3 |= bit; else btn3 &= ~bit;
        break;
    }
    case BTN_EAST: {
        uint8_t bit = swap_ab ? 0x08 : 0x04; /* Odin: EAST=A, 否则 B */
        if (press) btn3 |= bit; else btn3 &= ~bit;
        break;
    }
    case BTN_NORTH: {
        uint8_t bit = swap_xy ? 0x01 : 0x02; /* Xbox: top=Y，任天堂: top=X */
        if (press) btn3 |= bit; else btn3 &= ~bit;
        break;
    }
    case BTN_WEST: {
        uint8_t bit = swap_xy ? 0x02 : 0x01; /* Xbox: left=X，任天堂: left=Y */
        if (press) btn3 |= bit; else btn3 &= ~bit;
        break;
    }
    case BTN_TL:    if (press) btn5 |= 0x40; else btn5 &= ~0x40; break; /* L */
    case BTN_TR:    if (press) btn3 |= 0x40; else btn3 &= ~0x40; break; /* R */
    case BTN_TL2:   if (press) btn5 |= 0x80; else btn5 &= ~0x80; break; /* ZL */
    case BTN_TR2:   if (press) btn3 |= 0x80; else btn3 &= ~0x80; break; /* ZR */
    case BTN_SELECT: if (press) btn4 |= 0x01; else btn4 &= ~0x01; break; /* Minus */
    case BTN_START:  if (press) btn4 |= 0x02; else btn4 &= ~0x02; break; /* Plus */
    case BTN_MODE:   if (press) btn4 |= 0x10; else btn4 &= ~0x10; break; /* Home */
    case BTN_THUMBL: if (press) btn4 |= 0x08; else btn4 &= ~0x08; break;
    case BTN_THUMBR: if (press) btn4 |= 0x04; else btn4 &= ~0x04; break;
    case BTN_TRIGGER_HAPPY3:
        if (press) btn4 |= 0x20; else btn4 &= ~0x20; /* Capture */
        break;
    case BTN_BACK:
        if (press) btn4 |= 0x20; else btn4 &= ~0x20; /* Capture */
        break;
    case BTN_DPAD_UP:    if (press) haty = -1; else if (haty < 0) haty = 0; break;
    case BTN_DPAD_DOWN:  if (press) haty = 1;  else if (haty > 0) haty = 0; break;
    case BTN_DPAD_LEFT:  if (press) hatx = -1; else if (hatx < 0) hatx = 0; break;
    case BTN_DPAD_RIGHT: if (press) hatx = 1;  else if (hatx > 0) hatx = 0; break;
    default: break;
    }
}

static void handle_phys_abs(uint16_t code, int value)
{
    struct axis_range *a = find_axis(code);
    int idx = stick_index(code);

    if (code == ABS_HAT0X) hatx = value;
    else if (code == ABS_HAT0Y) haty = value;
    if (a)
        a->raw = value;
    if (idx >= 0) {
        int v = norm_axis(code);

        /* 标准 Linux ABS_Y：向上为负；0x30 报文向上是增大。 */
        if (idx == 1 || idx == 3) {
            v = 4096 - v;
            if (v > 4095)
                v = 4095;
        }
        stick12[idx] = v;
    }
    /* Air Mini 合并后的 mtk-gamepad 在 ANALOG 模式只发 ABS_BRAKE/GAS。 */
    if (code == ABS_BRAKE) {
        if (value > 64)
            btn5 |= 0x80;   /* ZL */
        else if (value < 40)
            btn5 &= ~0x80;
    } else if (code == ABS_GAS) {
        if (value > 64)
            btn3 |= 0x80;   /* ZR */
        else if (value < 40)
            btn3 &= ~0x80;
    }
}

static int norm_axis(int code)
{
    struct axis_range *a = find_axis(code);
    long v, span;
    int rel;

    if (!a || !a->present || a->max <= a->min)
        return 2048;
    rel = a->raw - a->center;
    if (rel > 0) {
        span = (long)a->max - a->center - a->dz;
        if (span <= 0 || rel <= a->dz)
            return 2048;
        v = 2048 + (long)(rel - a->dz) * 2047 / span;
    } else if (rel < 0) {
        span = (long)a->center - a->min - a->dz;
        if (span <= 0 || -rel <= a->dz)
            return 2048;
        v = 2048 - (long)(-rel - a->dz) * 2048 / span;
    } else {
        return 2048;
    }
    if (v < 0) v = 0;
    if (v > 4095) v = 4095;
    return (int)v;
}

/* Air Mini 的摇杆/扳机在独立的 mtk-gamepad（SGM58031 ADC），
 * 这里用旧 gamepad-xboxd 的实测校准值归一化到 12-bit。
 * 注意：0x30 报文里 Y 轴向上是增大，和 uinput 的 ABS_Y 相反，
 * 所以这里不需要旧配置里的 invert。 */
struct aux_axis_cal {
    int code;
    int min, center, max;
};

static const struct aux_axis_cal airmini_cal[] = {
    { ABS_X,   954, 2170, 3143 },
    { ABS_Y,  1111, 2040, 3073 },
    { ABS_RX, 1166, 2119, 3220 },
    { ABS_RY, 1237, 2143, 3121 },
};

static int aux_axis_map(int code, int raw)
{
    const struct aux_axis_cal *c = NULL;
    long out;

    for (size_t i = 0; i < sizeof(airmini_cal) / sizeof(airmini_cal[0]); i++) {
        if (airmini_cal[i].code == code) {
            c = &airmini_cal[i];
            break;
        }
    }
    if (!c || c->max <= c->center || c->center <= c->min)
        return 2048;

    if (raw >= c->center)
        out = 2048 + (long)(raw - c->center) * 2047 /
                        (c->max - c->center);
    else
        out = 2048 - (long)(c->center - raw) * 2048 /
                        (c->center - c->min);

    /* 约 6% 死区，避免 ADC 噪声让 UI 连续导航 */
    if (out > 2048 - 250 && out < 2048 + 250)
        out = 2048;
    if (out < 0)
        out = 0;
    if (out > 4095)
        out = 4095;
    return (int)out;
}

static void handle_aux_abs(uint16_t code, int value)
{
    int idx = stick_index(code);

    if (idx >= 0) {
        stick12[idx] = aux_axis_map(code, value);
        return;
    }
    /* mtk-gamepad 默认 ANALOG 模式只发 ABS_BRAKE/GAS（0..255），
     * 不发 BTN_TL2/TR2；用驱动自己的 64/40 阈值做迟滞。 */
    if (code == ABS_BRAKE) {
        if (value > 64)
            btn5 |= 0x80;   /* ZL */
        else if (value < 40)
            btn5 &= ~0x80;
    } else if (code == ABS_GAS) {
        if (value > 64)
            btn3 |= 0x80;   /* ZR */
        else if (value < 40)
            btn3 &= ~0x80;
    }
}

static void handle_events(int fd, int is_aux)
{
    struct input_event ie[32];
    ssize_t n;

    while ((n = read(fd, ie, sizeof(ie))) > 0) {
        int cnt = (int)(n / (ssize_t)sizeof(ie[0]));

        for (int i = 0; i < cnt; i++) {
            if (ie[i].type == EV_KEY)
                handle_phys_key(ie[i].code, ie[i].value);
            else if (ie[i].type == EV_ABS) {
                if (is_aux)
                    handle_aux_abs(ie[i].code, ie[i].value);
                else
                    handle_phys_abs(ie[i].code, ie[i].value);
            }
        }
    }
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

static const char *known_pads[] = {
    "Konkr KPA Controller",
    "APAMINI Controller",
    "AYN Odin2 Gamepad",
    "AYN Odin3 Gamepad",
    "AYN Odin3 Portal Gamepad",
    "AYANEO Controller",
};

static char *find_gamepad(void)
{
    char path[128], name[128];
    static char dev[64];

    for (int i = 0; i < 32; i++) {
        int fd;

        snprintf(path, sizeof(path),
                 "/sys/class/input/event%d/device/name", i);
        fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            continue;
        memset(name, 0, sizeof(name));
        if (read(fd, name, sizeof(name) - 1) <= 0) {
            close(fd);
            continue;
        }
        close(fd);
        name[strcspn(name, "\n")] = 0;
        for (size_t j = 0; j < sizeof(known_pads) / sizeof(known_pads[0]); j++) {
            if (!strcmp(name, known_pads[j])) {
                snprintf(dev, sizeof(dev), "/dev/input/event%d", i);
                return dev;
            }
        }
    }
    return NULL;
}

static const char *aux_pad_names[] = {
    "mtk-gamepad",
};

static char *find_aux_gamepad(void)
{
    char path[128], name[128];
    static char dev[64];

    for (int i = 0; i < 32; i++) {
        int fd;

        snprintf(path, sizeof(path),
                 "/sys/class/input/event%d/device/name", i);
        fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            continue;
        memset(name, 0, sizeof(name));
        if (read(fd, name, sizeof(name) - 1) <= 0) {
            close(fd);
            continue;
        }
        close(fd);
        name[strcspn(name, "\n")] = 0;
        for (size_t j = 0;
             j < sizeof(aux_pad_names) / sizeof(aux_pad_names[0]); j++) {
            if (!strcmp(name, aux_pad_names[j])) {
                snprintf(dev, sizeof(dev), "/dev/input/event%d", i);
                return dev;
            }
        }
    }
    return NULL;
}

/* 物理手柄已被 grab，但 SDL/Steam 仍会枚举到静默节点。用运行时
 * udev 规则把物理节点标成非 joystick；/run 下的规则在重启后自然消失，
 * ExecStopPost 负责在切 profile 时清理。 */
static void hide_physical_devices(void)
{
    static const char *names[] = {
        "Konkr KPA Controller",
        "APAMINI Controller",
        "mtk-gamepad",
        "AYN Odin2 Gamepad",
        "AYN Odin3 Gamepad",
        "AYN Odin3 Portal Gamepad",
        "AYANEO Controller",
    };
    FILE *f;

    mkdir("/run/udev/rules.d", 0755);
    f = fopen("/run/udev/rules.d/99-armdeck-switchp-hide.rules", "w");
    if (!f)
        return;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        fprintf(f, "ACTION==\"add|change\", SUBSYSTEM==\"input\", "
                   "ATTRS{name}==\"%s\", ENV{ID_INPUT_JOYSTICK}=\"0\"\n",
                names[i]);
    fclose(f);
    chmod("/run/udev/rules.d/99-armdeck-switchp-hide.rules", 0644);
    if (system("udevadm control --reload-rules >/dev/null 2>&1 && "
               "udevadm trigger --subsystem-match=input --action=change "
               ">/dev/null 2>&1") != 0)
        fprintf(stderr, "switchp: udev hide trigger failed\n");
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
             "72:98:49:7f:03:00");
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
    const char *evpath = argc > 1 ? argv[1] : NULL;
    struct uhid_event ev;
    struct pollfd pfd[3];
    int nfds;
    long last_send = 0;

    if (argc > 2)
        verbose = atoi(argv[2]);
    if (!evpath)
        evpath = find_gamepad();
    if (!evpath) {
        fprintf(stderr, "switchp: no supported gamepad found\n");
        return 1;
    }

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

    {
        char *auxpath = find_aux_gamepad();

        if (auxpath && strcmp(auxpath, evpath)) {
            auxfd = open(auxpath, O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (auxfd >= 0 && ioctl(auxfd, EVIOCGRAB, 1) < 0) {
                perror("aux EVIOCGRAB");
                close(auxfd);
                auxfd = -1;
            }
            if (auxfd >= 0)
                fprintf(stderr, "switchp: aux source %s\n", auxpath);
        }
    }

    ufd = open("/dev/uhid", O_RDWR | O_CLOEXEC);
    if (ufd < 0) {
        perror("/dev/uhid");
        return 1;
    }
    if (uhid_create() < 0) {
        perror("UHID_CREATE2");
        return 1;
    }
    hide_physical_devices();
    detect_pad_layout();
    imu_init();
    for (size_t i = 0; i < sizeof(axes) / sizeof(axes[0]); i++) {
        struct input_absinfo ai;

        if (ioctl(evfd, EVIOCGABS(axes[i].code), &ai) == 0 &&
            ai.maximum > ai.minimum) {
            int mid = (ai.minimum + ai.maximum) / 2;
            int half = (ai.maximum - ai.minimum) / 2;

            axes[i].present = 1;
            axes[i].min = ai.minimum;
            axes[i].max = ai.maximum;
            /* 用当前真实值初始化，不能一律取量程中点：
             * AYN 等手柄的扳机 ABS_Z/ABS_RZ 量程是 0..1552，中点会被
             * send_report_30 判成 ZL/ZR 一直按下，Steam 认为引导键按下的
             * 同时还有其它输入（chording），于是丢弃 Guide 键
             *（controller_ui 日志 "Guide button skipped due to chording"）。 */
            axes[i].raw = ai.value;
            if (stick_index(axes[i].code) >= 0) {
                int sidx = stick_index(axes[i].code);
                int off = ai.value - mid;
                int cur = sysfs_read_int(stick_center_params[sidx]);

                /* 摇杆静止时可能有固定偏置（Odin3 实测左 Y -170、
                 * 右 Y +193），超过 Steam 的 chording 门限会让 Guide
                 * 按键一直被丢弃。优先把偏置写进 rsinput 的 center 参数，
                 * 让驱动的死区围绕真实零点；没有 rsinput 接口时退回在
                 * 本进程里按当前值做零点校准（偏得太多，比如开机时手
                 * 正推着摇杆，则保留量程中点作零点）。 */
                axes[i].dz = half * 8 / 100;
                axes[i].center = mid;
                if (cur != -99999 && cur == 0 &&
                    abs(off) > 70 && abs(off) <= half * 35 / 100) {
                    if (sysfs_write_int(stick_center_params[sidx],
                                        mid - ai.value) == 0) {
                        /* 驱动下一帧会输出 0；本地先按零点处理 */
                        axes[i].raw = mid;
                    } else {
                        axes[i].center = ai.value;
                    }
                } else if (cur == -99999 &&
                           abs(off) <= half * 35 / 100) {
                    axes[i].center = ai.value;
                }
            } else {
                axes[i].center = (axes[i].code == ABS_Z ||
                                  axes[i].code == ABS_RZ) ? ai.minimum : mid;
                axes[i].dz = 0;
            }
        }
    }
    /* 摇杆也用当前值 / 校准零点初始化，避免启动后的第一帧仍停在旧的 2048。 */
    for (int idx = 0; idx < 4; idx++) {
        static const int stick_codes[4] = { ABS_X, ABS_Y, ABS_RX, ABS_RY };
        int v = norm_axis(stick_codes[idx]);

        if (idx == 1 || idx == 3) {
            v = 4096 - v;
            if (v > 4095)
                v = 4095;
        }
        stick12[idx] = v;
    }
    if (has_ssc_hw()) {
        pthread_t th;
        if (pthread_create(&th, NULL, ssc_thread, NULL) == 0)
            pthread_detach(th);
    }
    fprintf(stderr, "switch-pro-uhid: 057e:2009, source %s\n", evpath);

    pfd[0].fd = ufd;
    pfd[0].events = POLLIN;
    pfd[1].fd = evfd;
    pfd[1].events = POLLIN;
    nfds = 2;
    if (auxfd >= 0) {
        pfd[2].fd = auxfd;
        pfd[2].events = POLLIN;
        nfds = 3;
    }

    for (;;) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        long now = ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
        /* 不要用固定 8ms 轮询：被按键事件唤醒后如果还等满 8ms，
         * 每个按键都要多等一个完整周期。只等到“下一次该发报文”的时间。 */
        long wait = streaming ? (last_send + 8 - now) : 200;
        if (wait < 0)
            wait = 0;
        if (wait > 200)
            wait = 200;
        int timeout = (int)wait;

        if (poll(pfd, nfds, timeout) > 0) {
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
            if (pfd[1].revents & POLLIN)
                handle_events(evfd, 0);
            if (nfds == 3 && (pfd[2].revents & POLLIN))
                handle_events(auxfd, 1);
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
