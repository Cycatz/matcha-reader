#pragma once

#include <cstddef>
#include <cstdint>

// USB Transfer: framed file upload over the USB serial port. Wire format and
// commands are documented in docs/usb-transfer.md. Nothing here touches
// hardware, so the protocol is unit-tested on the host.
namespace usbtransfer {

constexpr uint8_t PROTOCOL_VERSION = 1;
constexpr uint8_t MAGIC0 = 'M';
constexpr uint8_t MAGIC1 = 'T';
constexpr size_t HEADER_SIZE = 6;  // magic (2), type, seq, payload length (u16 LE)
constexpr size_t CRC_SIZE = 4;
constexpr size_t MAX_CHUNK = 4096;             // file bytes in one DATA frame
constexpr size_t MAX_PAYLOAD = 4 + MAX_CHUNK;  // DATA: offset (u32 LE) + bytes
constexpr size_t MAX_PATH = 255;               // bytes of UTF-8, without a terminator
constexpr size_t PART_SUFFIX_LEN = 5;          // ".part"
constexpr size_t LIST_PAGE_BYTES = 1024;       // entry bytes in one LIST reply
constexpr size_t MAX_FRAME = HEADER_SIZE + MAX_PAYLOAD + CRC_SIZE;

enum class Type : uint8_t {
  Hello = 0x01,
  Put = 0x02,
  Data = 0x03,
  End = 0x04,
  Mkdir = 0x05,
  List = 0x06,
  Bye = 0x07,
  Abort = 0x08,
  Ok = 0x81,
  Err = 0x82,
  Ack = 0x83,
  Nak = 0x84,
};

enum class ErrorCode : uint8_t {
  BadRequest = 1,
  BadPath = 2,
  Protected = 3,
  Io = 4,
  NoFile = 5,
  Size = 6,
  Checksum = 7,
  Version = 8,
};

// zlib-compatible CRC-32 (IEEE). Start with crc = 0 and feed the result back in.
uint32_t crc32(uint32_t crc, const uint8_t* data, size_t len);

// Writes one frame to out, which must hold HEADER_SIZE + len + CRC_SIZE bytes.
// Returns the frame size.
size_t encodeFrame(uint8_t* out, Type type, uint8_t seq, const uint8_t* payload, uint16_t len);

// Reassembles frames from a byte stream. Bytes before a magic are skipped, so
// the parser resynchronises after noise or a lost byte.
class FrameParser {
 public:
  enum class Result { None, Frame, BadFrame };

  // buffer holds the frame body: type, seq, length, payload and CRC.
  FrameParser(uint8_t* buffer, size_t capacity) : buf(buffer), cap(capacity) {}

  // Consumes bytes up to the end of one frame. `used` is how many were taken;
  // feed the rest again. A complete frame stays readable until the next feed().
  Result feed(const uint8_t* data, size_t len, size_t& used);
  void reset() { state = State::Magic0; }
  bool midFrame() const { return state != State::Magic0; }

  Type type() const { return static_cast<Type>(buf[0]); }
  uint8_t seq() const { return buf[1]; }
  uint16_t length() const { return payloadLen; }
  const uint8_t* payload() const { return buf + 4; }

 private:
  enum class State { Magic0, Magic1, Body };
  uint8_t* buf;
  size_t cap;
  State state = State::Magic0;
  size_t have = 0;
  size_t need = 0;
  uint16_t payloadLen = 0;
};

enum class PathCheck { Ok, Invalid, Protected };

// Absolute path, no "." or ".." segment, no empty segment, no control
// characters or backslashes, at most MAX_PATH bytes. The root "/" passes only
// with allowRoot. Protected: a filesystem folder (System Volume Information)
// or a credential store the web file manager refuses too. There is no rename
// or delete, so the folders holding a store need no protection of their own.
PathCheck checkPath(const char* path, size_t len, bool allowRoot);

// The SD card as the session sees it. One file is open for writing at a time.
class FileStore {
 public:
  virtual ~FileStore() = default;
  virtual bool openWrite(const char* path) = 0;  // creates or truncates
  virtual bool write(const uint8_t* data, size_t len) = 0;
  virtual bool closeWrite() = 0;
  virtual void remove(const char* path) = 0;
  virtual bool exists(const char* path) = 0;
  virtual bool isDirectory(const char* path) = 0;
  // Moves a finished temporary file over `to`, replacing any file there.
  virtual bool replace(const char* from, const char* to) = 0;
  virtual bool makeDirs(const char* path) = 0;
  virtual bool openDir(const char* path) = 0;
  // Next entry of the open folder; false at the end. name is NUL-terminated.
  virtual bool nextEntry(char* name, size_t cap, uint32_t& size, bool& isDir) = 0;
  virtual void closeDir() = 0;
  // A file arrived complete: drop caches that describe its old content.
  virtual void fileWritten(const char* path) = 0;
};

// Receives a finished reply frame.
class FrameSink {
 public:
  virtual ~FrameSink() = default;
  virtual void send(const uint8_t* frame, size_t len) = 0;
};

// Device side of the protocol: handles one request frame at a time.
class Session {
 public:
  enum class Status : uint8_t { Waiting, Connected, Receiving, Done, Error };

  Session(FileStore& store, FrameSink& sink) : store(store), sink(sink) {}

  void handle(Type type, uint8_t seq, const uint8_t* payload, uint16_t len);
  // A frame failed its CRC or length check: ask for the data again.
  void badFrame();
  // Drops a half-received file (its .part), e.g. when the screen closes.
  void abortFile();

  Status status() const { return status_; }
  // Last path PUT, for the status line ("" before the first).
  const char* currentPath() const { return path; }
  uint32_t received() const { return received_; }
  uint32_t expected() const { return size_; }
  uint16_t filesDone() const { return filesDone_; }

 private:
  void reply(Type type, uint8_t seq, const uint8_t* payload, uint16_t len);
  void replyOk(uint8_t seq) { reply(Type::Ok, seq, nullptr, 0); }
  void replyErr(uint8_t seq, ErrorCode code, const char* message);
  void replyOffset(Type type, uint8_t seq);
  void fail(uint8_t seq, ErrorCode code, const char* message);
  bool readPath(const uint8_t* data, size_t len, bool allowRoot, uint8_t seq, char* out);

  void onHello(uint8_t seq, const uint8_t* payload, uint16_t len);
  void onPut(uint8_t seq, const uint8_t* payload, uint16_t len);
  void onData(uint8_t seq, const uint8_t* payload, uint16_t len);
  void onEnd(uint8_t seq, const uint8_t* payload, uint16_t len);
  void onMkdir(uint8_t seq, const uint8_t* payload, uint16_t len);
  void onList(uint8_t seq, const uint8_t* payload, uint16_t len);

  FileStore& store;
  FrameSink& sink;
  Status status_ = Status::Waiting;
  bool fileOpen = false;
  char path[MAX_PATH + 1] = "";
  char partPath[MAX_PATH + PART_SUFFIX_LEN + 1] = "";
  uint32_t size_ = 0;
  uint32_t received_ = 0;
  uint32_t crc = 0;
  uint16_t filesDone_ = 0;

  // The last reply, resent when the host repeats a request whose reply it lost.
  // LIST and DATA are not cached: LIST is re-run and DATA is matched by offset.
  static constexpr size_t CACHED_REPLY_MAX = 80;
  uint8_t lastReply[CACHED_REPLY_MAX];
  size_t lastReplyLen = 0;
  uint8_t lastSeq = 0;
  Type lastType = Type::Ok;

  // Reply frame: the largest is a LIST page with one more entry than the page holds.
  static constexpr size_t TX_CAPACITY = HEADER_SIZE + 1 + LIST_PAGE_BYTES + 6 + MAX_PATH + CRC_SIZE;
  uint8_t tx[TX_CAPACITY];
};

}  // namespace usbtransfer
