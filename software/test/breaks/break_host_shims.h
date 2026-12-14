// Host stand-ins for the Teensy SD library and AudioBreakDeck, so BreakFiles.h
// can be tested on a desktop (the fake SD card is the Tape tests'
// one). Files live in memory.
#pragma once

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include "../../src/breaks/BreakEngine.h"

#define DMAMEM
#define FILE_READ 0
#define FILE_WRITE 1
template <typename T> static T constrain(T v, T lo, T hi) { return v < lo ? lo : (v > hi ? hi : v); }

struct FakeFs {
  std::map<std::string, std::shared_ptr<std::vector<uint8_t>>> files;
  std::set<std::string> dirs = {"/"};
};
inline FakeFs &Fs() { static FakeFs fs; return fs; }

class File {
public:
  File() {}
  File(const std::string &path, std::shared_ptr<std::vector<uint8_t>> data, bool dir)
      : path_(path), data_(data), dir_(dir) {}
  explicit operator bool() const { return dir_ || data_ != nullptr; }
  const char *name() {
    name_ = path_.substr(path_.find_last_of('/') + 1);
    return name_.c_str();
  }
  bool isDirectory() const { return dir_; }
  void close() { data_.reset(); dir_ = false; }
  size_t write(const void *buf, size_t n) {
    const uint8_t *b = (const uint8_t *)buf;
    data_->insert(data_->end(), b, b + n);
    return n;
  }
  int read(void *buf, size_t n) {
    const size_t left = data_->size() - pos_;
    if (n > left) n = left;
    memcpy(buf, data_->data() + pos_, n);
    pos_ += n;
    return (int)n;
  }
  bool seek(uint64_t p) { pos_ = (size_t)p; return pos_ <= data_->size(); }
  uint64_t position() const { return pos_; }
  int available() const { return data_ ? (int)(data_->size() - pos_) : 0; }
  size_t readBytesUntil(char t, char *buf, size_t n) {
    size_t i = 0;
    while (i < n && pos_ < data_->size()) {
      const char c = (char)(*data_)[pos_++];
      if (c == t) break;
      buf[i++] = c;
    }
    return i;
  }
  void print(const char *s) { write(s, strlen(s)); }
  void printf(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    write(buf, (size_t)n);
  }
  File openNextFile() {
    // children of this directory, in name order
    std::set<std::string> kids;
    const std::string prefix = path_ + "/";
    for (auto &d : Fs().dirs)
      if (d.rfind(prefix, 0) == 0 && d.find('/', prefix.size()) == std::string::npos) kids.insert(d);
    for (auto &f : Fs().files)
      if (f.first.rfind(prefix, 0) == 0 && f.first.find('/', prefix.size()) == std::string::npos) kids.insert(f.first);
    size_t i = 0;
    for (auto &k : kids) {
      if (i++ == iter_) {
        ++iter_;
        if (Fs().dirs.count(k)) return File(k, nullptr, true);
        return File(k, Fs().files[k], false);
      }
    }
    return File();
  }

private:
  std::string path_, name_;
  std::shared_ptr<std::vector<uint8_t>> data_;
  bool dir_ = false;
  size_t pos_ = 0;
  size_t iter_ = 0;
};

struct FakeSD {
  bool exists(const char *p) { return Fs().files.count(p) || Fs().dirs.count(p); }
  bool mkdir(const char *p) { return Fs().dirs.insert(p).second; }
  bool remove(const char *p) { return Fs().files.erase(p) > 0; }
  File open(const char *p, int mode = FILE_READ) {
    if (Fs().dirs.count(p)) return File(p, nullptr, true);
    if (mode == FILE_WRITE) {
      auto &f = Fs().files[p];
      if (!f) f = std::make_shared<std::vector<uint8_t>>();
      File file(p, f, false);
      file.seek(f->size());
      return file;
    }
    if (!Fs().files.count(p)) return File();
    return File(p, Fs().files[p], false);
  }
};
static FakeSD SD;

// The deck: commands go straight into the engine
class AudioBreakDeck {
public:
  breaks::BreakEngine e;
  bool Post(breaks::CommandType type, int track, int32_t arg = 0) {
    e.Apply(breaks::Command{type, (uint8_t)track, arg});
    return true;
  }
  const breaks::BreakEngine &engine() const { return e; }
};
