#include <gtest/gtest.h>

#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "UsbTransferProtocol.h"

using namespace usbtransfer;

namespace {

// In-memory card: files by path, folders as a set of paths.
class MemoryStore final : public FileStore {
 public:
  std::map<std::string, std::string> files;
  std::map<std::string, bool> dirs{{"/", true}};
  std::vector<std::string> written;
  std::string openPath;
  bool failWrites = false;
  std::vector<std::pair<std::string, std::pair<uint32_t, bool>>> listing;
  size_t listPos = 0;

  bool openWrite(const char* path) override {
    openPath = path;
    files[openPath].clear();
    return true;
  }
  bool write(const uint8_t* data, size_t len) override {
    if (failWrites) return false;
    files[openPath].append(reinterpret_cast<const char*>(data), len);
    return true;
  }
  bool closeWrite() override {
    openPath.clear();
    return true;
  }
  void remove(const char* path) override { files.erase(path); }
  bool exists(const char* path) override { return files.count(path) || dirs.count(path); }
  bool isDirectory(const char* path) override { return dirs.count(path) > 0; }
  bool replace(const char* from, const char* to) override {
    files[to] = files[from];
    files.erase(from);
    return true;
  }
  bool makeDirs(const char* path) override {
    dirs[path] = true;
    return true;
  }
  bool openDir(const char* path) override {
    listPos = 0;
    return dirs.count(path) > 0;
  }
  bool nextEntry(char* name, size_t cap, uint32_t& size, bool& isDir) override {
    if (listPos >= listing.size()) return false;
    const auto& e = listing[listPos++];
    snprintf(name, cap, "%s", e.first.c_str());
    size = e.second.first;
    isDir = e.second.second;
    return true;
  }
  void closeDir() override {}
  void fileWritten(const char* path) override { written.emplace_back(path); }
};

struct Reply {
  Type type;
  uint8_t seq;
  std::vector<uint8_t> payload;
};

class CaptureSink final : public FrameSink {
 public:
  std::vector<Reply> replies;
  void send(const uint8_t* frame, size_t len) override {
    std::vector<uint8_t> body(MAX_FRAME);
    FrameParser parser(body.data(), body.size());
    size_t used = 0;
    ASSERT_EQ(parser.feed(frame, len, used), FrameParser::Result::Frame);
    ASSERT_EQ(used, len);
    replies.push_back({parser.type(), parser.seq(), {parser.payload(), parser.payload() + parser.length()}});
  }
  const Reply& last() const { return replies.back(); }
};

uint32_t u32(const std::vector<uint8_t>& p, size_t at = 0) {
  uint32_t v = 0;
  for (int i = 3; i >= 0; i--) v = v << 8 | p[at + i];
  return v;
}

std::vector<uint8_t> withU32(uint32_t v, const std::string& tail) {
  std::vector<uint8_t> out{static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v >> 16),
                           static_cast<uint8_t>(v >> 24)};
  out.insert(out.end(), tail.begin(), tail.end());
  return out;
}

struct Fixture {
  MemoryStore store;
  CaptureSink sink;
  Session session{store, sink};
  uint8_t seq = 0;

  const Reply& send(Type type, const std::vector<uint8_t>& payload) {
    session.handle(type, ++seq, payload.data(), static_cast<uint16_t>(payload.size()));
    return sink.last();
  }
  const Reply& hello() { return send(Type::Hello, {PROTOCOL_VERSION}); }
};

}  // namespace

TEST(UsbTransfer, Crc32MatchesZlib) {
  const char* text = "123456789";
  EXPECT_EQ(crc32(0, reinterpret_cast<const uint8_t*>(text), 9), 0xCBF43926u);
  // Incremental use gives the same result.
  const uint32_t part = crc32(0, reinterpret_cast<const uint8_t*>(text), 4);
  EXPECT_EQ(crc32(part, reinterpret_cast<const uint8_t*>(text) + 4, 5), 0xCBF43926u);
}

TEST(UsbTransfer, ParserSkipsNoiseAndRejectsCorruption) {
  uint8_t frame[64];
  const uint8_t payload[] = {1, 2, 3};
  const size_t n = encodeFrame(frame, Type::Mkdir, 7, payload, 3);
  std::vector<uint8_t> stream = {'x', 'M', 'y', '[', '1', ']'};  // log noise, including a lone 'M'
  stream.insert(stream.end(), frame, frame + n);
  std::vector<uint8_t> body(MAX_FRAME);
  FrameParser parser(body.data(), body.size());
  size_t used = 0;
  ASSERT_EQ(parser.feed(stream.data(), stream.size(), used), FrameParser::Result::Frame);
  EXPECT_EQ(used, stream.size());
  EXPECT_EQ(parser.type(), Type::Mkdir);
  EXPECT_EQ(parser.seq(), 7);
  ASSERT_EQ(parser.length(), 3);
  EXPECT_EQ(memcmp(parser.payload(), payload, 3), 0);

  frame[HEADER_SIZE + 1] ^= 0x40;  // flip a payload bit
  EXPECT_EQ(parser.feed(frame, n, used), FrameParser::Result::BadFrame);

  // A length past MAX_PAYLOAD is rejected from the header alone.
  const uint8_t huge[] = {'M', 'T', 0x03, 1, 0xFF, 0xFF};
  EXPECT_EQ(parser.feed(huge, sizeof(huge), used), FrameParser::Result::BadFrame);
  EXPECT_FALSE(parser.midFrame());
}

TEST(UsbTransfer, PathRules) {
  const auto check = [](const char* p, bool root = false) { return checkPath(p, strlen(p), root); };
  EXPECT_EQ(check("/books/a.epub"), PathCheck::Ok);
  EXPECT_EQ(check("/fonts/Noto Sans/regular.cpfont"), PathCheck::Ok);
  EXPECT_EQ(check("/"), PathCheck::Invalid);
  EXPECT_EQ(check("/", true), PathCheck::Ok);
  EXPECT_EQ(check("books/a.epub"), PathCheck::Invalid);
  EXPECT_EQ(check("/books/../a.epub"), PathCheck::Invalid);
  EXPECT_EQ(check("/books/./a.epub"), PathCheck::Invalid);
  EXPECT_EQ(check("/books//a.epub"), PathCheck::Invalid);
  EXPECT_EQ(check("/books/"), PathCheck::Invalid);
  EXPECT_EQ(check("/a\\b"), PathCheck::Invalid);
  EXPECT_EQ(check("/a\nb"), PathCheck::Invalid);
  EXPECT_EQ(check("/System Volume Information/x"), PathCheck::Protected);
  EXPECT_EQ(check("/system volume information/x"), PathCheck::Protected);
  EXPECT_EQ(check("/xtcache/a.bin"), PathCheck::Protected);
  EXPECT_EQ(check("/.crosspoint/wifi.json"), PathCheck::Protected);
  EXPECT_EQ(check("/.CROSSPOINT/WIFI.JSON"), PathCheck::Protected);
  EXPECT_EQ(check("/.crosspoint"), PathCheck::Ok);  // its folder; only the stores are refused
  EXPECT_EQ(check("/CROSSP~1/wifi.json"), PathCheck::Protected);
  EXPECT_EQ(check("/.crosspoint/settings.json"), PathCheck::Ok);
  std::string longPath = "/" + std::string(MAX_PATH, 'a');
  EXPECT_EQ(check(longPath.c_str()), PathCheck::Invalid);
}

TEST(UsbTransfer, PutDataEndWritesAndRenames) {
  Fixture f;
  ASSERT_EQ(f.hello().type, Type::Ok);
  EXPECT_EQ(f.session.status(), Session::Status::Connected);
  f.store.files["/books/a.epub"] = "old";
  const std::string content = "hello world, this is a book";
  ASSERT_EQ(f.send(Type::Put, withU32(content.size(), "/books/a.epub")).type, Type::Ok);
  EXPECT_TRUE(f.store.files.count("/books/a.epub.part"));
  EXPECT_EQ(f.session.status(), Session::Status::Receiving);

  auto r = f.send(Type::Data, withU32(0, content.substr(0, 10)));
  ASSERT_EQ(r.type, Type::Ack);
  EXPECT_EQ(u32(r.payload), 10u);
  // A repeated chunk (its ACK was lost) is acknowledged without writing twice.
  r = f.send(Type::Data, withU32(0, content.substr(0, 10)));
  ASSERT_EQ(r.type, Type::Ack);
  EXPECT_EQ(u32(r.payload), 10u);
  // A chunk from the future asks for the right offset.
  r = f.send(Type::Data, withU32(20, content.substr(20)));
  ASSERT_EQ(r.type, Type::Nak);
  EXPECT_EQ(u32(r.payload), 10u);
  r = f.send(Type::Data, withU32(10, content.substr(10)));
  ASSERT_EQ(r.type, Type::Ack);
  EXPECT_EQ(f.session.received(), content.size());

  const uint32_t crc = crc32(0, reinterpret_cast<const uint8_t*>(content.data()), content.size());
  ASSERT_EQ(f.send(Type::End, withU32(crc, "")).type, Type::Ok);
  EXPECT_EQ(f.store.files["/books/a.epub"], content);
  EXPECT_FALSE(f.store.files.count("/books/a.epub.part"));
  ASSERT_EQ(f.store.written.size(), 1u);
  EXPECT_EQ(f.store.written[0], "/books/a.epub");
  EXPECT_EQ(f.session.filesDone(), 1);
}

TEST(UsbTransfer, RepeatedRequestGetsCachedReply) {
  Fixture f;
  f.hello();
  const auto put = withU32(3, "/a.txt");
  f.session.handle(Type::Put, 9, put.data(), put.size());
  f.session.handle(Type::Data, 10, withU32(0, "abc").data(), 7);
  const auto end = withU32(crc32(0, reinterpret_cast<const uint8_t*>("abc"), 3), "");
  f.session.handle(Type::End, 11, end.data(), end.size());
  ASSERT_EQ(f.sink.last().type, Type::Ok);
  // The host lost the END reply and sends END again: same answer, no second rename.
  f.session.handle(Type::End, 11, end.data(), end.size());
  EXPECT_EQ(f.sink.last().type, Type::Ok);
  EXPECT_EQ(f.session.filesDone(), 1);
}

TEST(UsbTransfer, ChecksumAndSizeErrorsDropThePart) {
  Fixture f;
  f.hello();
  f.send(Type::Put, withU32(3, "/a.txt"));
  f.send(Type::Data, withU32(0, "abc"));
  auto r = f.send(Type::End, withU32(1234, ""));
  ASSERT_EQ(r.type, Type::Err);
  EXPECT_EQ(r.payload[0], static_cast<uint8_t>(ErrorCode::Checksum));
  EXPECT_FALSE(f.store.files.count("/a.txt.part"));
  EXPECT_FALSE(f.store.files.count("/a.txt"));
  EXPECT_EQ(f.session.status(), Session::Status::Error);

  f.send(Type::Put, withU32(2, "/b.txt"));
  r = f.send(Type::Data, withU32(0, "abc"));
  ASSERT_EQ(r.type, Type::Err);
  EXPECT_EQ(r.payload[0], static_cast<uint8_t>(ErrorCode::Size));
  EXPECT_FALSE(f.store.files.count("/b.txt.part"));

  f.send(Type::Put, withU32(3, "/c.txt"));
  f.store.failWrites = true;
  r = f.send(Type::Data, withU32(0, "abc"));
  EXPECT_EQ(r.payload[0], static_cast<uint8_t>(ErrorCode::Io));
}

TEST(UsbTransfer, RefusesBadAndProtectedPaths) {
  Fixture f;
  f.hello();
  auto r = f.send(Type::Put, withU32(1, "/../x"));
  ASSERT_EQ(r.type, Type::Err);
  EXPECT_EQ(r.payload[0], static_cast<uint8_t>(ErrorCode::BadPath));
  r = f.send(Type::Put, withU32(1, "/.crosspoint/opds.json"));
  EXPECT_EQ(r.payload[0], static_cast<uint8_t>(ErrorCode::Protected));
  r = f.send(Type::Mkdir, {'/', '.', '.'});
  EXPECT_EQ(r.payload[0], static_cast<uint8_t>(ErrorCode::BadPath));
  f.store.dirs["/books"] = true;
  r = f.send(Type::Put, withU32(1, "/books"));
  EXPECT_EQ(r.payload[0], static_cast<uint8_t>(ErrorCode::BadPath));
  EXPECT_EQ(f.send(Type::Data, withU32(0, "x")).type, Type::Err);  // nothing open
  r = f.send(Type::Hello, {99});
  EXPECT_EQ(r.payload[0], static_cast<uint8_t>(ErrorCode::Version));
}

TEST(UsbTransfer, AbortAndByeDropOpenFile) {
  Fixture f;
  f.hello();
  f.send(Type::Put, withU32(10, "/a.txt"));
  f.send(Type::Data, withU32(0, "abc"));
  EXPECT_EQ(f.send(Type::Abort, {}).type, Type::Ok);
  EXPECT_FALSE(f.store.files.count("/a.txt.part"));
  f.send(Type::Put, withU32(10, "/a.txt"));
  EXPECT_EQ(f.send(Type::Bye, {}).type, Type::Ok);
  EXPECT_FALSE(f.store.files.count("/a.txt.part"));
  EXPECT_EQ(f.session.status(), Session::Status::Done);
}

TEST(UsbTransfer, ListPagesEntriesAndHidesSystemFolders) {
  Fixture f;
  f.hello();
  f.store.listing.push_back({"System Volume Information", {0, true}});
  f.store.listing.push_back({"XTCACHE", {0, true}});
  for (int i = 0; i < 40; i++)
    f.store.listing.push_back({"book-" + std::string(40, 'x') + std::to_string(i), {1000u + i, false}});
  f.store.listing.push_back({"sub", {0, true}});
  std::vector<std::string> names;
  uint32_t start = 0;
  for (int page = 0; page < 10; page++) {
    const auto& r = f.send(Type::List, withU32(start, "/"));
    ASSERT_EQ(r.type, Type::Ok);
    ASSERT_LE(r.payload.size(), LIST_PAGE_BYTES + 1);
    size_t at = 1;
    while (at < r.payload.size()) {
      const uint8_t len = r.payload[at + 5];
      names.emplace_back(r.payload.begin() + at + 6, r.payload.begin() + at + 6 + len);
      if (names.back() == "book-" + std::string(40, 'x') + "7") {
        EXPECT_EQ(u32(r.payload, at + 1), 1007u);
        EXPECT_EQ(r.payload[at], 0);
      }
      at += 6 + len;
      start++;
    }
    if (r.payload[0] == 0) break;
  }
  ASSERT_EQ(names.size(), 41u);
  EXPECT_EQ(names.back(), "sub");
  EXPECT_EQ(f.send(Type::List, withU32(0, "/missing")).type, Type::Err);
}

TEST(UsbTransfer, BadFrameAsksForExpectedOffset) {
  Fixture f;
  f.hello();
  f.send(Type::Put, withU32(10, "/a.txt"));
  f.send(Type::Data, withU32(0, "abcd"));
  f.session.badFrame();
  EXPECT_EQ(f.sink.last().type, Type::Nak);
  EXPECT_EQ(u32(f.sink.last().payload), 4u);
}
