// SPDX-License-Identifier: GPL-2.0
/*
 * SDL 手柄探针。
 *
 * 用途：
 *   - 列出 SDL 看到的所有手柄（GUID、名称、是否能被当作标准手柄）
 *   - 同时读取指定 evdev 设备的原始事件
 *   - 打印 SDL 的按键/hat/轴事件，方便对比映射是否正确
 *   - 打印 SDL 实际使用的映射表（排查 GUID 映射问题）
 *
 * 用法：
 *   ./joyprobe [evdev设备] [秒数]
 *   ./joyprobe /dev/input/event0 120
 *
 * 注意：只需要 SDL 的 joystick 子系统，不需要图形界面（fbcon 也能跑）。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <SDL2/SDL.h>
#include <linux/input.h>

static double now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
	const char *dev = argc > 1 ? argv[1] : "/dev/input/event0";
	double seconds = argc > 2 ? atof(argv[2]) : 120.0;

	SDL_Init(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER);
	printf("NUM_JOYSTICKS=%d\n", SDL_NumJoysticks());

	/* 打印每个手柄的 GUID / 名称 / 是否为标准手柄 */
	for (int i = 0; i < SDL_NumJoysticks(); i++) {
		char g[33];
		SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(i), g, sizeof(g));
		printf("JOY idx=%d name='%s' guid=%s isgc=%d\n", i,
		       SDL_JoystickNameForIndex(i), g, SDL_IsGameController(i));
	}

	/* 打开第一个手柄，并打印 SDL 使用的映射表 */
	SDL_GameController *gc = NULL;
	if (SDL_NumJoysticks() > 0) {
		gc = SDL_GameControllerOpen(0);
		if (gc) {
			char *m = SDL_GameControllerMapping(gc);
			printf("GC_OPEN ok name='%s'\n", SDL_GameControllerName(gc));
			printf("MAPPING=%s\n", m ? m : "(null)");
			SDL_free(m);
			printf("GC buttons=%d axes=%d\n",
			       SDL_JoystickNumButtons(SDL_GameControllerGetJoystick(gc)),
			       SDL_JoystickNumAxes(SDL_GameControllerGetJoystick(gc)));
		} else {
			printf("GC_OPEN failed: %s\n", SDL_GetError());
		}
	}
	fflush(stdout);

	/* 同时抓原始 evdev 事件，便于对比“内核上报”和“SDL 映射后”的差异 */
	int fd = open(dev, O_RDONLY | O_NONBLOCK);
	if (fd < 0)
		perror("open input");

	double end = now() + seconds;
	while (now() < end) {
		struct input_event ev;

		if (fd >= 0) {
			while (read(fd, &ev, sizeof(ev)) == sizeof(ev)) {
				if (ev.type == EV_KEY)
					printf("RAW t=%.3f KEY code=%u val=%d\n",
					       now(), ev.code, ev.value);
				else if (ev.type == EV_ABS)
					printf("RAW t=%.3f ABS code=%u val=%d\n",
					       now(), ev.code, ev.value);
			}
		}

		SDL_Event e;
		while (SDL_PollEvent(&e)) {
			if (e.type == SDL_CONTROLLERBUTTONDOWN ||
			    e.type == SDL_CONTROLLERBUTTONUP)
				printf("SDL t=%.3f C_BUTTON b=%d down=%d\n",
				       now(), e.cbutton.button,
				       e.type == SDL_CONTROLLERBUTTONDOWN);
			else if (e.type == SDL_JOYBUTTONDOWN || e.type == SDL_JOYBUTTONUP)
				printf("SDL t=%.3f J_BUTTON b=%d down=%d\n",
				       now(), e.jbutton.button,
				       e.type == SDL_JOYBUTTONDOWN);
			else if (e.type == SDL_JOYHATMOTION)
				printf("SDL t=%.3f J_HAT h=%d val=%d\n",
				       now(), e.jhat.hat, e.jhat.value);
			else if (e.type == SDL_CONTROLLERAXISMOTION)
				printf("SDL t=%.3f C_AXIS a=%d val=%d\n",
				       now(), e.caxis.axis, e.caxis.value);
		}
		fflush(stdout);
		usleep(3000);
	}
	return 0;
}
