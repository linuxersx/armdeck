// SPDX-License-Identifier: GPL-2.0
/*
 * GLFW 手柄探针。
 *
 * 用途：验证 GLFW 实际读到的 GUID、是否被识别为标准手柄，
 * 以及加载外置映射文件后按键编号是否变化。
 * 适合排查 wiliwili 这类使用 GLFW 的程序（需要图形会话：
 * Wayland 或 X11，fbcon 下跑不了）。
 *
 * 用法：
 *   ./gptest_glfw [映射文件]
 *   ./gptest_glfw ~/.config/wiliwili/gamecontrollerdb.txt
 *
 * 不传映射文件时只用 GLFW 内置库。
 */
#include <GLFW/glfw3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* 读取整个文件（用于加载 gamecontrollerdb） */
static char *slurp(const char *path)
{
	FILE *f = fopen(path, "rb");
	long n;
	char *b;

	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	rewind(f);
	b = malloc((size_t)n + 1);
	if (!b) {
		fclose(f);
		return NULL;
	}
	if (fread(b, 1, (size_t)n, f) != (size_t)n) {
		free(b);
		fclose(f);
		return NULL;
	}
	b[n] = 0;
	fclose(f);
	return b;
}

int main(int argc, char **argv)
{
	const char *db = argc > 1 ? argv[1] : NULL;

	if (!glfwInit()) {
		printf("glfwInit 失败（需要图形会话）\n");
		return 1;
	}

	/* 可选：加载外置 SDL/GLFW 格式映射库 */
	if (db) {
		char *m = slurp(db);
		printf("mapping update (%s): %d\n", db,
		       m ? glfwUpdateGamepadMappings(m) : -1);
		free(m);
	}

	/* 列出所有手柄 */
	for (int i = 0; i < 16; i++) {
		const char *g = glfwGetJoystickGUID(i);
		if (!g)
			continue;
		int gc = glfwJoystickIsGamepad(i);
		printf("id=%d guid=%s name=%s gamepad=%d gname=%s\n",
		       i, g, glfwGetJoystickName(i), gc,
		       gc ? glfwGetGamepadName(i) : "-");
	}

	/* 轮询 20 秒，打印按键变化 */
	for (int t = 0; t < 100; t++) {
		glfwPollEvents();
		for (int i = 0; i < 16; i++) {
			GLFWgamepadstate s;
			static unsigned char prev[16][15];
			if (!glfwJoystickIsGamepad(i) ||
			    !glfwGetGamepadState(i, &s))
				continue;
			for (int b = 0; b < 15; b++) {
				if (s.buttons[b] != prev[i][b]) {
					printf("id=%d btn=%d val=%d\n",
					       i, b, s.buttons[b]);
					prev[i][b] = s.buttons[b];
				}
			}
		}
		usleep(200000);
	}
	glfwTerminate();
	return 0;
}
