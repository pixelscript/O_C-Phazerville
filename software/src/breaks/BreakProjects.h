#pragma once
// Breaks: named projects. A project is a session file (the slots' samples and
// every setting, as SETTINGS.TXT) saved as /BREAKS/PROJECTS/<name>.TXT. This
// lists them and keeps their names tidy; the app writes and reads the files.

#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include "../standalone/NameEditor.h"

namespace breaks {

static constexpr const char *kProjectDir = "/BREAKS/PROJECTS";

class BreakProjects {
public:
  static constexpr int kMax = 64;      // projects listed
  static constexpr int kNameMax = 24;  // stored names (the editor makes up to 12)

  int count() const { return count_; }
  const char *name(int i) const { return names_[i]; }

  // List the .TXT files in the projects folder, by name
  void Scan() {
    count_ = 0;
    if (!SDcard_Ready) return;
    File d = SD.open(kProjectDir);
    if (!d) return;
    while (count_ < kMax) {
      File f = d.openNextFile();
      if (!f) break;
      const char *n = f.name();
      const size_t l = strlen(n);
      if (n[0] != '.' && !f.isDirectory() && l > 4 && l - 4 <= (size_t)kNameMax &&
          !strcasecmp(n + l - 4, ".TXT")) {
        memcpy(names_[count_], n, l - 4);
        names_[count_][l - 4] = 0;
        ++count_;
      }
      f.close();
    }
    d.close();
    for (int i = 1; i < count_; ++i)
      for (int j = i; j > 0 && strcasecmp(names_[j], names_[j - 1]) < 0; --j) {
        char t[kNameMax + 1];
        memcpy(t, names_[j], sizeof(t));
        memcpy(names_[j], names_[j - 1], sizeof(t));
        memcpy(names_[j - 1], t, sizeof(t));
      }
  }

  int Find(const char *name) const {
    for (int i = 0; i < count_; ++i)
      if (!strcasecmp(names_[i], name)) return i;
    return -1;
  }

  static void PathOf(const char *name, char *out, size_t n) {
    snprintf(out, n, "%s/%s.TXT", kProjectDir, name);
  }

  // Make the folder (and /BREAKS) if needed
  static bool MakeDir() {
    if (!SD.exists("/BREAKS")) SD.mkdir("/BREAKS");
    if (!SD.exists(kProjectDir)) SD.mkdir(kProjectDir);
    return SD.exists(kProjectDir);
  }

  // Trim spaces at both ends; an empty name becomes "PROJECT"
  static void Tidy(char *name) { sa::TidyName(name, "PROJECT"); }

  // A name not taken yet: PROJECT 1, PROJECT 2, ...
  void FreshName(char *out, size_t n) const {
    sa::FreshName("PROJECT", out, n, [this](const char *x) { return Find(x) >= 0; });
  }


private:
  char names_[kMax][kNameMax + 1];
  int count_ = 0;
};

}  // namespace breaks
