#!/bin/sh
# 构建 tools 目录下的 C 工具（Python 脚本无需构建）。
#
#   ./build-all.sh
#
# 依赖：
#   gptest_tui  : 只需 libc
#   joyprobe    : SDL2 开发包（pkg-config sdl2）
#   gptest_glfw : GLFW3 开发包
#
# 缺依赖时对应工具会被跳过，不影响其他工具。
set -u
cd "$(dirname "$0")"

build() {
	name="$1"
	shift
	if "$@" 2>/tmp/build-$name.log; then
		echo "OK   $name"
	else
		echo "SKIP $name（见 /tmp/build-$name.log）"
	fi
}

build gptest_tui  cc -O2 -Wall -o gptest_tui gptest_tui.c

if pkg-config --exists sdl2 2>/dev/null; then
	build joyprobe cc -O2 -Wall -o joyprobe joyprobe.c $(pkg-config --cflags --libs sdl2)
else
	echo "SKIP joyprobe（缺少 SDL2 开发包）"
fi

if pkg-config --exists glfw3 2>/dev/null; then
	build gptest_glfw cc -O2 -Wall -o gptest_glfw gptest_glfw.c $(pkg-config --cflags --libs glfw3)
else
	echo "SKIP gptest_glfw（缺少 GLFW3 开发包）"
fi

echo
echo "可用工具："
ls -1 gptest_tui joyprobe gptest_glfw 2>/dev/null || true
