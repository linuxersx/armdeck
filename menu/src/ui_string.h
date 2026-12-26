/**
  @file ui_string.h

  极小字符串/UTF-8 工具。故意不依赖 libc/EDK2：
    - 固件里调用方的字符串函数各不相同（AsciiStr* / str*）；
    - ui_core.c 只需要长度、拷贝和一个 UTF-8 解码器，自己带更省事。

  全部是 static inline，头文件可以被多个 .c 包含而不产生重复符号。
  UiUtf8Next() 对任何坏字节序列都至少前进 1 字节并返回 U+FFFD，
  这样调用方的 while 循环永远不会卡住。
**/

#ifndef UI_STRING_H
#define UI_STRING_H

#include <stdint.h>

/* 字节长度；NULL 返回 0。 */
static inline int
UiStrLen (const char *str)
{
  int n = 0;

  if (str == 0) {
    return 0;
  }
  while (str[n] != '\0') {
    n++;
  }
  return n;
}

/**
  拷贝字符串，最多写 cap-1 个字节并补 NUL。cap <= 0 时什么都不做。
  返回写入的字节数（不含 NUL）。src 为 NULL 时写成空串。
**/
static inline int
UiStrCpy (char *dst, int cap, const char *src)
{
  int i = 0;

  if ((dst == 0) || (cap <= 0)) {
    return 0;
  }
  if (src != 0) {
    while ((src[i] != '\0') && (i + 1 < cap)) {
      dst[i] = src[i];
      i++;
    }
  }
  dst[i] = '\0';
  return i;
}

/**
  解码一个 UTF-8 字符，返回消耗的字节数（>= 1；坏序列返回 1 且
  *code = U+FFFD）。cursor 必须指向以 NUL 结尾的缓冲区。
**/
static inline uint32_t
UiUtf8Next (const char **cursor, uint32_t *code)
{
  const uint8_t *p;
  uint32_t       c;
  uint32_t       value;
  uint32_t       need;
  uint32_t       i;

  if ((cursor == 0) || (*cursor == 0)) {
    if (code != 0) {
      *code = 0;
    }
    return 0;
  }

  p = (const uint8_t *)*cursor;
  c = p[0];

  if (c < 0x80) {
    *code    = c;
    *cursor += 1;
    return 1;
  } else if ((c & 0xE0) == 0xC0) {
    need  = 1;
    value = c & 0x1F;
  } else if ((c & 0xF0) == 0xE0) {
    need  = 2;
    value = c & 0x0F;
  } else if ((c & 0xF8) == 0xF0) {
    need  = 3;
    value = c & 0x07;
  } else {
    *code    = 0xFFFD;
    *cursor += 1;
    return 1;
  }

  for (i = 1; i <= need; i++) {
    if ((p[i] & 0xC0) != 0x80) {
      *code    = 0xFFFD;
      *cursor += 1;
      return 1;
    }
    value = (value << 6) | (p[i] & 0x3F);
  }

  *code    = value;
  *cursor += need + 1;
  return need + 1;
}

#endif /* UI_STRING_H */
