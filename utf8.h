#pragma once

#include <utf8proc.h>

// Source positions are byte offsets. Only terminal layout uses cell counts.
// Keep the original encoding (including decomposed accents) on every edit.
namespace utf8 {
static int decode(const char *s, int len, int32_t *cp) {
  return utf8proc_iterate((const utf8proc_uint8_t *)s, len, cp);
}

static int encode(int32_t cp, char out[4]) {
  return utf8proc_encode_char(cp, (utf8proc_uint8_t *)out);
}

static bool valid(const char *s, int len) {
  for (int i = 0; i < len;) {
    int32_t cp;
    int n = decode(s + i, len - i, &cp);
    if (n < 1) return false;
    i += n;
  }
  return true;
}

// Advance one extended grapheme cluster. Combining marks and joined emoji
// share the base's cells. Terminals generally use two cells for flags,
// keycaps and emoji presentation. A raw tab is one cell in TeX-edit.
static int next(const char *s, int len, int start, int *cells = NULL) {
  if (start >= len) return len;
  if ((unsigned char)s[start] < 128 &&
      (start + 1 == len || (unsigned char)s[start + 1] < 128)) {
    if (cells) *cells = 1;
    return start + 1;
  }
  int32_t prev, state = 0;
  int n = decode(s + start, len - start, &prev);
  if (n < 1) {
    // Invalid bytes in an old file are displayed as replacement characters.
    // Preserve each original byte until the user actually deletes it.
    if (cells) *cells = 1;
    return start + 1;
  }
  int width = prev < 128 ? 1 : utf8proc_charwidth(prev);
  int end = start + n;
  while (end < len) {
    int32_t cp;
    n = decode(s + end, len - end, &cp);
    if (n < 1 || utf8proc_grapheme_break_stateful(prev, cp, &state)) break;
    int w = utf8proc_charwidth(cp);
    if (w > width) width = w;
    if (cp == 0xfe0f || cp == 0x20e3 || (cp >= 0x1f1e6 && cp <= 0x1f1ff))
      width = 2;
    prev = cp;
    end += n;
  }
  if (cells) *cells = width;
  return end;
}

// Segment forwards because a break can depend on earlier code points.
static int previous(const char *s, int at) {
  if (at <= 0) return 0;
  if ((unsigned char)s[at - 1] < 128 &&
      (at == 1 || (unsigned char)s[at - 2] < 128)) return at - 1;
  int i = 0;
  for (;;) {
    int end = next(s, at, i);
    if (end == at) return i;
    i = end;
  }
}

// A splice can join the two neighbouring clusters, e.g. when inserting
// a base immediately before a combining mark. Snap to the new right edge.
static int ceilBoundary(const char *s, int len, int at) {
  if (at <= 0 || at >= len) return at;
  if ((unsigned char)s[at] < 128 && (unsigned char)s[at - 1] < 128) return at;
  int i = 0;
  while (i < at) i = next(s, len, i);
  return i;
}

static int columns(const char *s, int len) {
  int col = 0;
  for (int i = 0; i < len;) {
    int width;
    i = next(s, len, i, &width);
    col += width;
  }
  return col;
}

// If a column falls inside a wide glyph, place the cursor before it.
static int byteAtColumn(const char *s, int len, int col) {
  int i = 0;
  while (i < len && col > 0) {
    int width;
    int end = next(s, len, i, &width);
    if (width > col) break;
    col -= width;
    i = end;
  }
  return i;
}
}
