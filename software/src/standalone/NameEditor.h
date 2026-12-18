#pragma once
// Shared by the standalone images (Tape, Breaks): naming a saved tape or
// project with the encoders. The left encoder moves along the name, the right
// one changes the letter; the app decides what Z and the left push do.

#include <ctype.h>
#include <stdio.h>
#include <string.h>

namespace sa {

static constexpr const char *kNameChars = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_";

// Trim spaces at both ends; an empty name becomes `fallback`
inline void TidyName(char *name, const char *fallback) {
  size_t l = strlen(name);
  while (l && name[l - 1] == ' ') name[--l] = 0;
  size_t s = 0;
  while (name[s] == ' ') ++s;
  if (s) memmove(name, name + s, l - s + 1);
  if (!name[0]) strcpy(name, fallback);
}

// index of c in kNameChars (unknown ones as a space)
inline int NameCharIndex(char c) {
  const char *p = c ? strchr(kNameChars, toupper((unsigned char)c)) : nullptr;
  return p ? (int)(p - kNameChars) : 0;
}

// "<prefix> 1", "<prefix> 2" ... : the first that `taken(name)` says is free
template <typename Taken>
void FreshName(const char *prefix, char *out, size_t n, Taken taken) {
  for (int i = 1; i < 1000; ++i) {
    snprintf(out, n, "%s %d", prefix, i);
    if (!taken(out)) return;
  }
}

struct NameEditor {
  static constexpr int kLen = 12;
  bool open = false;
  char text[kLen + 1];
  int pos = 0;

  void Begin(const char *initial) {
    snprintf(text, sizeof(text), "%s", initial);
    for (size_t i = strlen(text); i < (size_t)kLen; ++i) text[i] = ' ';
    text[kLen] = 0;
    pos = 0;
    open = true;
  }

  void Turn(bool left, int delta) {
    if (left) {
      pos = pos + delta < 0 ? 0 : pos + delta >= kLen ? kLen - 1 : pos + delta;
    } else {
      const int n = (int)strlen(kNameChars);
      int c = (NameCharIndex(text[pos]) + delta) % n;
      if (c < 0) c += n;
      text[pos] = kNameChars[c];
    }
  }

  // the name, tidied (`fallback` if it's empty); closes the editor
  void Take(char *out, size_t n, const char *fallback) {
    snprintf(out, n, "%s", text);
    TidyName(out, fallback);
    open = false;
  }

  // the editor's page body: the name with the letter being changed inverted
  // (`g` is the app's graphics)
  template <typename G>
  void Draw(G &g) const {
    g.setPrintPos(2, 14);
    g.print("Name:");
    for (int i = 0; i < kLen; ++i) {
      const int x = 2 + i * 10, y = 30;
      g.setPrintPos(x + 2, y);
      g.print(text[i] == ' ' ? '.' : text[i]);
      if (i == pos) g.invertRect(x, y - 2, 10, 11);
    }
    g.setPrintPos(2, 55);
    g.print("Z: save  L: cancel");
  }
};

}  // namespace sa
