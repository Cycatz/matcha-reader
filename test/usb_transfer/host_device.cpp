// Host stand-in for the reader's USB Transfer screen: runs the firmware's protocol Session on a
// pseudo-terminal, with a folder as the SD card. test/test_usb_transfer.py drives it with
// tools/usb_transfer/send_to_reader.py. Optional faults: flip a bit in every Nth received byte,
// and write log-like noise between replies, as the SDK's display driver does on the real port.
#include <dirent.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "UsbTransferProtocol.h"

using namespace usbtransfer;

namespace {
std::string root;

std::string real(const char* path) { return root + path; }

class PosixStore final : public FileStore {
 public:
  FILE* file = nullptr;
  DIR* dir = nullptr;
  std::string dirPath;

  bool openWrite(const char* path) override { return (file = fopen(real(path).c_str(), "wb")) != nullptr; }
  bool write(const uint8_t* data, size_t len) override { return fwrite(data, 1, len, file) == len; }
  bool closeWrite() override {
    const bool ok = file && fclose(file) == 0;
    file = nullptr;
    return ok;
  }
  void remove(const char* path) override { ::remove(real(path).c_str()); }
  bool exists(const char* path) override {
    struct stat st;
    return stat(real(path).c_str(), &st) == 0;
  }
  bool isDirectory(const char* path) override {
    struct stat st;
    return stat(real(path).c_str(), &st) == 0 && S_ISDIR(st.st_mode);
  }
  bool replace(const char* from, const char* to) override { return rename(real(from).c_str(), real(to).c_str()) == 0; }
  bool makeDirs(const char* path) override {
    std::string p = real(path);
    for (size_t i = root.size() + 1; i <= p.size(); i++) {
      if (i == p.size() || p[i] == '/') {
        const std::string part = p.substr(0, i);
        if (mkdir(part.c_str(), 0755) != 0 && errno != EEXIST) return false;
      }
    }
    return true;
  }
  bool openDir(const char* path) override {
    dirPath = real(path);
    return (dir = opendir(dirPath.c_str())) != nullptr;
  }
  bool nextEntry(char* name, size_t cap, uint32_t& size, bool& isDir) override {
    while (dirent* e = readdir(dir)) {
      if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
      struct stat st;
      stat((dirPath + "/" + e->d_name).c_str(), &st);
      snprintf(name, cap, "%s", e->d_name);
      isDir = S_ISDIR(st.st_mode);
      size = isDir ? 0 : static_cast<uint32_t>(st.st_size);
      return true;
    }
    return false;
  }
  void closeDir() override {
    closedir(dir);
    dir = nullptr;
  }
  void fileWritten(const char* path) override { fprintf(stderr, "WRITTEN %s\n", path); }
};

class FdSink final : public FrameSink {
 public:
  int fd = -1;
  int noiseEvery = 0;
  int count = 0;
  void send(const uint8_t* frame, size_t len) override {
    if (noiseEvery && ++count % noiseEvery == 0) {
      const char noise[] = "[1234]   Wait complete: MT fast refresh (412 ms)\n";
      ::write(fd, noise, sizeof(noise) - 1);
    }
    while (len > 0) {
      const ssize_t n = ::write(fd, frame, len);
      if (n <= 0) return;
      frame += n;
      len -= static_cast<size_t>(n);
    }
  }
};
}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: %s <fd> <root> [corruptEvery] [noiseEvery]\n", argv[0]);
    return 2;
  }
  const int fd = atoi(argv[1]);
  root = argv[2];
  const long corruptEvery = argc > 3 ? atol(argv[3]) : 0;
  PosixStore store;
  FdSink sink;
  sink.fd = fd;
  sink.noiseEvery = argc > 4 ? atoi(argv[4]) : 0;
  Session session(store, sink);
  static uint8_t frame[MAX_FRAME];
  FrameParser parser(frame, sizeof(frame));
  uint8_t buf[512];
  long total = 0;
  for (;;) {
    // As the firmware does: a frame cut off for 500 ms is dropped.
    pollfd pfd{fd, POLLIN, 0};
    if (poll(&pfd, 1, 500) == 0) {
      parser.reset();
      continue;
    }
    const ssize_t n = read(fd, buf, sizeof(buf));
    if (n <= 0) break;
    for (ssize_t i = 0; i < n; i++) {
      if (corruptEvery && ++total % corruptEvery == 0) buf[i] ^= 0x10;
    }
    for (size_t off = 0; off < static_cast<size_t>(n);) {
      size_t used = 0;
      const auto r = parser.feed(buf + off, n - off, used);
      off += used;
      if (r == FrameParser::Result::Frame) {
        session.handle(parser.type(), parser.seq(), parser.payload(), parser.length());
        if (parser.type() == Type::Bye) fprintf(stderr, "BYE files=%u\n", session.filesDone());
      } else if (r == FrameParser::Result::BadFrame) {
        fprintf(stderr, "BADFRAME\n");
        session.badFrame();
      }
    }
  }
  return 0;
}
