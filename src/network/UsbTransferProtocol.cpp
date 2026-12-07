#include "UsbTransferProtocol.h"

#include <HiddenItems.h>
#include <strings.h>

#include <cstdio>
#include <cstring>

#include "ProtectedPaths.h"

namespace usbtransfer {

namespace {
// Four bits at a time: 64 bytes of table instead of 1 KB.
constexpr uint32_t CRC_NIBBLE[16] = {0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4,
                                     0x4DB26158, 0x5005713C, 0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C,
                                     0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C};

void putU16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}

void putU32(uint8_t* p, uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

uint32_t getU32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
         static_cast<uint32_t>(p[3]) << 24;
}

bool segmentIs(const char* seg, size_t len, const char* name) {
  return strlen(name) == len && memcmp(seg, name, len) == 0;
}

// FAT names ignore case, so "/xtcache" is the same folder as "/XTCache".
bool isHiddenName(const char* seg, size_t len) {
  for (const char* hidden : FsHelpers::HIDDEN_ITEMS) {
    if (strlen(hidden) == len && strncasecmp(seg, hidden, len) == 0) return true;
  }
  return false;
}
}  // namespace

uint32_t crc32(uint32_t crc, const uint8_t* data, size_t len) {
  crc = ~crc;
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    crc = (crc >> 4) ^ CRC_NIBBLE[crc & 0x0F];
    crc = (crc >> 4) ^ CRC_NIBBLE[crc & 0x0F];
  }
  return ~crc;
}

size_t encodeFrame(uint8_t* out, Type type, uint8_t seq, const uint8_t* payload, uint16_t len) {
  out[0] = MAGIC0;
  out[1] = MAGIC1;
  out[2] = static_cast<uint8_t>(type);
  out[3] = seq;
  putU16(out + 4, len);
  if (len) memcpy(out + HEADER_SIZE, payload, len);
  putU32(out + HEADER_SIZE + len, crc32(0, out + 2, HEADER_SIZE - 2 + len));
  return HEADER_SIZE + len + CRC_SIZE;
}

FrameParser::Result FrameParser::feed(const uint8_t* data, size_t len, size_t& used) {
  used = 0;
  while (used < len) {
    const uint8_t b = data[used++];
    switch (state) {
      case State::Magic0:
        if (b == MAGIC0) state = State::Magic1;
        break;
      case State::Magic1:
        state = b == MAGIC1 ? State::Body : (b == MAGIC0 ? State::Magic1 : State::Magic0);
        have = 0;
        need = 4;  // type, seq, length
        break;
      case State::Body:
        buf[have++] = b;
        if (have == 4) {
          payloadLen = static_cast<uint16_t>(buf[2] | buf[3] << 8);
          need = 4 + static_cast<size_t>(payloadLen) + CRC_SIZE;
          if (payloadLen > MAX_PAYLOAD || need > cap) {
            state = State::Magic0;
            return Result::BadFrame;
          }
        }
        if (have == need) {
          state = State::Magic0;
          const uint32_t expected = getU32(buf + 4 + payloadLen);
          return crc32(0, buf, 4 + payloadLen) == expected ? Result::Frame : Result::BadFrame;
        }
        break;
    }
  }
  return Result::None;
}

PathCheck checkPath(const char* path, const size_t len, const bool allowRoot) {
  if (len == 0 || len > MAX_PATH || path[0] != '/') return PathCheck::Invalid;
  if (len == 1) return allowRoot ? PathCheck::Ok : PathCheck::Invalid;
  for (size_t i = 0; i < len; i++) {
    const auto c = static_cast<uint8_t>(path[i]);
    if (c < 0x20 || c == 0x7F || c == '\\') return PathCheck::Invalid;
  }
  // Every segment after the leading '/' must be a plain name.
  for (size_t start = 1; start <= len;) {
    const char* end = static_cast<const char*>(memchr(path + start, '/', len - start));
    const size_t segLen = (end ? static_cast<size_t>(end - path) : len) - start;
    const char* seg = path + start;
    if (segLen == 0 || segmentIs(seg, segLen, ".") || segmentIs(seg, segLen, "..")) return PathCheck::Invalid;
    if (isHiddenName(seg, segLen)) return PathCheck::Protected;
    start += segLen + 1;
  }
  char terminated[MAX_PATH + 1];
  memcpy(terminated, path, len);
  terminated[len] = '\0';
  if (protectedpaths::isSensitivePath(terminated)) return PathCheck::Protected;
  return PathCheck::Ok;
}

void Session::reply(Type type, uint8_t seq, const uint8_t* payload, uint16_t len) {
  const size_t n = encodeFrame(tx, type, seq, payload, len);
  if (n <= CACHED_REPLY_MAX) {
    memcpy(lastReply, tx, n);
    lastReplyLen = n;
  } else {
    lastReplyLen = 0;
  }
  sink.send(tx, n);
}

void Session::replyErr(uint8_t seq, ErrorCode code, const char* message) {
  uint8_t payload[64];
  payload[0] = static_cast<uint8_t>(code);
  const size_t msgLen = strnlen(message, sizeof(payload) - 1);
  memcpy(payload + 1, message, msgLen);
  reply(Type::Err, seq, payload, static_cast<uint16_t>(1 + msgLen));
}

void Session::replyOffset(Type type, uint8_t seq) {
  uint8_t payload[4];
  putU32(payload, received_);
  reply(type, seq, payload, sizeof(payload));
}

void Session::fail(uint8_t seq, ErrorCode code, const char* message) {
  abortFile();
  status_ = Status::Error;
  replyErr(seq, code, message);
}

void Session::abortFile() {
  if (!fileOpen) return;
  fileOpen = false;
  store.closeWrite();
  store.remove(partPath);
}

bool Session::readPath(const uint8_t* data, size_t len, bool allowRoot, uint8_t seq, char* out) {
  switch (checkPath(reinterpret_cast<const char*>(data), len, allowRoot)) {
    case PathCheck::Invalid:
      replyErr(seq, ErrorCode::BadPath, "invalid path");
      return false;
    case PathCheck::Protected:
      replyErr(seq, ErrorCode::Protected, "protected path");
      return false;
    case PathCheck::Ok:
      break;
  }
  memcpy(out, data, len);
  out[len] = '\0';
  return true;
}

void Session::handle(Type type, uint8_t seq, const uint8_t* payload, uint16_t len) {
  // A repeated request whose reply was lost: answer it again without acting twice.
  if (type != Type::Data && type != Type::List && lastReplyLen > 0 && seq == lastSeq && type == lastType) {
    sink.send(lastReply, lastReplyLen);
    return;
  }
  lastSeq = seq;
  lastType = type;
  switch (type) {
    case Type::Hello:
      onHello(seq, payload, len);
      break;
    case Type::Put:
      onPut(seq, payload, len);
      break;
    case Type::Data:
      onData(seq, payload, len);
      break;
    case Type::End:
      onEnd(seq, payload, len);
      break;
    case Type::Mkdir:
      onMkdir(seq, payload, len);
      break;
    case Type::List:
      onList(seq, payload, len);
      break;
    case Type::Abort:
      abortFile();
      if (status_ == Status::Receiving) status_ = Status::Connected;
      replyOk(seq);
      break;
    case Type::Bye:
      abortFile();
      status_ = Status::Done;
      replyOk(seq);
      break;
    default:
      replyErr(seq, ErrorCode::BadRequest, "unknown command");
      break;
  }
}

void Session::badFrame() {
  // Not cached: the request it answers is unknown.
  uint8_t payload[4];
  putU32(payload, received_);
  sink.send(tx, encodeFrame(tx, Type::Nak, 0, payload, sizeof(payload)));
  lastReplyLen = 0;
}

void Session::onHello(uint8_t seq, const uint8_t* payload, uint16_t len) {
  if (len < 1 || payload[0] != PROTOCOL_VERSION) {
    replyErr(seq, ErrorCode::Version, "unsupported protocol version");
    return;
  }
  abortFile();
  status_ = Status::Connected;
  uint8_t out[3];
  out[0] = PROTOCOL_VERSION;
  putU16(out + 1, static_cast<uint16_t>(MAX_CHUNK));
  reply(Type::Ok, seq, out, sizeof(out));
}

void Session::onPut(uint8_t seq, const uint8_t* payload, uint16_t len) {
  abortFile();
  if (len < 5) {
    replyErr(seq, ErrorCode::BadRequest, "short PUT");
    return;
  }
  char target[MAX_PATH + 1];
  if (!readPath(payload + 4, len - 4, false, seq, target)) return;
  if (store.isDirectory(target)) {
    replyErr(seq, ErrorCode::BadPath, "a folder has this name");
    return;
  }
  memcpy(path, target, sizeof(path));
  snprintf(partPath, sizeof(partPath), "%s.part", path);
  size_ = getU32(payload);
  received_ = 0;
  crc = 0;
  if (!store.openWrite(partPath)) {
    fail(seq, ErrorCode::Io, "cannot create file");
    return;
  }
  fileOpen = true;
  status_ = Status::Receiving;
  replyOk(seq);
}

void Session::onData(uint8_t seq, const uint8_t* payload, uint16_t len) {
  if (!fileOpen) {
    replyErr(seq, ErrorCode::NoFile, "no file open");
    return;
  }
  if (len < 4) {
    replyOffset(Type::Nak, seq);
    return;
  }
  const uint32_t offset = getU32(payload);
  const uint16_t n = len - 4;
  if (offset < received_) {  // a repeat of a chunk already written
    replyOffset(Type::Ack, seq);
    return;
  }
  if (offset > received_) {
    replyOffset(Type::Nak, seq);
    return;
  }
  if (n > size_ - received_) {
    fail(seq, ErrorCode::Size, "more data than announced");
    return;
  }
  if (!store.write(payload + 4, n)) {
    fail(seq, ErrorCode::Io, "SD card write failed");
    return;
  }
  crc = crc32(crc, payload + 4, n);
  received_ += n;
  replyOffset(Type::Ack, seq);
}

void Session::onEnd(uint8_t seq, const uint8_t* payload, uint16_t len) {
  if (!fileOpen) {
    replyErr(seq, ErrorCode::NoFile, "no file open");
    return;
  }
  if (len < 4) {
    replyErr(seq, ErrorCode::BadRequest, "short END");
    return;
  }
  if (received_ != size_) {
    fail(seq, ErrorCode::Size, "file is incomplete");
    return;
  }
  if (getU32(payload) != crc) {
    fail(seq, ErrorCode::Checksum, "file checksum mismatch");
    return;
  }
  fileOpen = false;
  if (!store.closeWrite()) {
    store.remove(partPath);
    status_ = Status::Error;
    replyErr(seq, ErrorCode::Io, "SD card write failed");
    return;
  }
  if (!store.replace(partPath, path)) {
    // The original may already be gone; then the .part copy is the only one left.
    if (store.exists(path)) store.remove(partPath);
    status_ = Status::Error;
    replyErr(seq, ErrorCode::Io, "cannot replace file");
    return;
  }
  filesDone_++;
  status_ = Status::Connected;
  // Reply first: clearing a book's cache can take longer than the host waits for a reply.
  replyOk(seq);
  store.fileWritten(path);
}

void Session::onMkdir(uint8_t seq, const uint8_t* payload, uint16_t len) {
  char dir[MAX_PATH + 1];
  if (!readPath(payload, len, false, seq, dir)) return;
  if (!store.isDirectory(dir) && !store.makeDirs(dir)) {
    replyErr(seq, ErrorCode::Io, "cannot create folder");
    return;
  }
  replyOk(seq);
}

void Session::onList(uint8_t seq, const uint8_t* payload, uint16_t len) {
  if (len < 4) {
    replyErr(seq, ErrorCode::BadRequest, "short LIST");
    return;
  }
  char dir[MAX_PATH + 1];
  if (!readPath(payload + 4, len - 4, true, seq, dir)) return;
  if (!store.openDir(dir)) {
    replyErr(seq, ErrorCode::NoFile, "no such folder");
    return;
  }
  // Reply payload: more flag, then entries of {isDir u8, size u32, nameLen u8, name}.
  // Built in place after the frame header so no second buffer is needed.
  uint8_t* out = tx + HEADER_SIZE;
  size_t used = 1;
  uint32_t index = 0;
  const uint32_t start = getU32(payload);
  bool more = false;
  char name[MAX_PATH + 1];
  uint32_t size = 0;
  bool isDir = false;
  while (store.nextEntry(name, sizeof(name), size, isDir)) {
    if (isHiddenName(name, strlen(name))) continue;
    if (index++ < start) continue;
    const size_t nameLen = strnlen(name, 255);
    if (used + 6 + nameLen > LIST_PAGE_BYTES + 1) {
      more = true;
      break;
    }
    out[used] = isDir ? 1 : 0;
    putU32(out + used + 1, size);
    out[used + 5] = static_cast<uint8_t>(nameLen);
    memcpy(out + used + 6, name, nameLen);
    used += 6 + nameLen;
  }
  store.closeDir();
  out[0] = more ? 1 : 0;
  // The payload is already in place, so write the header and CRC around it.
  tx[0] = MAGIC0;
  tx[1] = MAGIC1;
  tx[2] = static_cast<uint8_t>(Type::Ok);
  tx[3] = seq;
  putU16(tx + 4, static_cast<uint16_t>(used));
  putU32(tx + HEADER_SIZE + used, crc32(0, tx + 2, HEADER_SIZE - 2 + used));
  lastReplyLen = 0;
  sink.send(tx, HEADER_SIZE + used + CRC_SIZE);
}

}  // namespace usbtransfer
