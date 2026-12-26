// SPDX-License-Identifier: MIT
/* 将 Steam 的亮度请求按机型参数转换为面板 raw brightness。
 * 参数：value source_dir target_dir gamma input_min output_min output_max
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int read_max(const char *dir, long *out)
{
    char path[512];
    FILE *f;
    long v;

    snprintf(path, sizeof(path), "%s/max_brightness", dir);
    f = fopen(path, "r");
    if (!f)
        return -1;
    if (fscanf(f, "%ld", &v) != 1 || v <= 0) {
        fclose(f);
        return -1;
    }
    fclose(f);
    *out = v;
    return 0;
}

int main(int argc, char **argv)
{
    long value, smax, tmax, minimum, top, result;
    double gamma, input_min, output_min, output_max;
    double source_min, lower, setting, position;
    char *end;

    if (argc < 4 || argc > 8) {
        fprintf(stderr, "usage: %s value source_dir target_dir [gamma input_min output_min output_max]\n", argv[0]);
        return 2;
    }
    errno = 0;
    value = strtol(argv[1], &end, 10);
    if (errno || *end || value < 0) {
        fprintf(stderr, "invalid backlight value\n");
        return 1;
    }
    if (read_max(argv[2], &smax) || read_max(argv[3], &tmax)) {
        fprintf(stderr, "invalid backlight range\n");
        return 1;
    }
    gamma = argc >= 5 ? atof(argv[4]) : 1.0;
    input_min = argc >= 6 ? atof(argv[5]) : 0.0;
    output_min = argc >= 7 ? atof(argv[6]) : 0.0;
    output_max = argc >= 8 ? atof(argv[7]) : 1.0;
    if (value > smax || gamma <= 0 || input_min < 0 || input_min >= 1 ||
        output_min < 0 || output_max <= 0 || output_max > 1 || output_min > output_max) {
        fprintf(stderr, "invalid backlight parameters\n");
        return 1;
    }
    minimum = (long)(output_min * tmax);
    if ((double)minimum < output_min * tmax)
        minimum++;
    top = (long)(output_max * tmax);
    if (top < minimum)
        top = minimum;
    if (gamma == 1.0 && input_min == 0) {
        result = value * top / smax;
        if (result < minimum)
            result = minimum;
        printf("%ld\n", result);
        return 0;
    }
    source_min = (long)(input_min * smax);
    if (value <= source_min) {
        printf("%ld\n", minimum);
        return 0;
    }
    if (value == smax) {
        printf("%ld\n", top);
        return 0;
    }
    lower = pow(source_min / (double)smax, 1.0 / gamma);
    if (lower >= 1.0) {
        fprintf(stderr, "backlight gamma leaves no usable range\n");
        return 1;
    }
    setting = pow(value / (double)smax, 1.0 / gamma);
    position = (setting - lower) / (1.0 - lower);
    result = minimum + (long)(position * (top - minimum) + 0.5);
    if (result > top)
        result = top;
    printf("%ld\n", result);
    return 0;
}
