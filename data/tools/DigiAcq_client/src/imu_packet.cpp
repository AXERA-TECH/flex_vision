#include "imu_packet.h"

#include <cstring>

namespace da {
namespace {

constexpr uint8_t kHeader0 = 0xAA;
constexpr uint8_t kHeader1 = 0x55;

uint16_t readLe16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint64_t readLe64(const uint8_t* p) {
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(p[i]) << (8 * i);
  return v;
}

int16_t readLeI16(const uint8_t* p) {
  return static_cast<int16_t>(static_cast<uint16_t>(p[0]) |
                              (static_cast<uint16_t>(p[1]) << 8));
}

}  // namespace

uint8_t crc8(const uint8_t* data, size_t size) {
  uint8_t crc = 0;
  for (size_t i = 0; i < size; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc & 0x80) ? static_cast<uint8_t>((crc << 1) ^ 0x07)
                         : static_cast<uint8_t>(crc << 1);
    }
  }
  return crc;
}

void PacketParser::feed(const uint8_t* data, size_t size, std::vector<ImuGroup>* out) {
  buffer_.insert(buffer_.end(), data, data + size);

  while (true) {
    // Locate the 2-byte header; keep a trailing 0xAA in case the next feed
    // completes the pair (Python: buffer[-1:] == PACKET_HEADER[:1]).
    size_t headerPos = buffer_.size();
    for (size_t i = 0; i + 1 < buffer_.size(); ++i) {
      if (buffer_[i] == kHeader0 && buffer_[i + 1] == kHeader1) {
        headerPos = i;
        break;
      }
    }
    if (headerPos == buffer_.size()) {
      if (!buffer_.empty() && buffer_.back() == kHeader0) {
        buffer_.erase(buffer_.begin(), buffer_.end() - 1);
      } else {
        buffer_.clear();
      }
      return;
    }
    if (headerPos > 0) buffer_.erase(buffer_.begin(), buffer_.begin() + headerPos);
    if (buffer_.size() < 4) return;

    const size_t payloadLength = readLe16(buffer_.data() + 2);
    if (payloadLength == 0 || payloadLength > kImuMaxPayload ||
        payloadLength % kImuSampleSize != 0) {
      ++formatErrors_;
      buffer_.erase(buffer_.begin());  // resync one byte at a time
      continue;
    }

    const size_t packetSize = 2 + 2 + payloadLength + 1;
    if (buffer_.size() < packetSize) return;
    const uint8_t expected = crc8(buffer_.data() + 2, 2 + payloadLength);
    if (expected != buffer_[4 + payloadLength]) {
      ++crcErrors_;
      buffer_.erase(buffer_.begin());
      continue;
    }

    const uint8_t* payload = buffer_.data() + 4;
    for (size_t offset = 0; offset + kImuSampleSize <= payloadLength;
         offset += kImuSampleSize) {
      const uint8_t* record = payload + offset;
      ImuGroup group;
      group.timestampRaw = readLe64(record);
      group.acc[0] = readLeI16(record + 8);
      group.acc[1] = readLeI16(record + 10);
      group.acc[2] = readLeI16(record + 12);
      group.gyro[0] = readLeI16(record + 14);
      group.gyro[1] = readLeI16(record + 16);
      group.gyro[2] = readLeI16(record + 18);
      if (out != nullptr) out->push_back(group);
    }
    buffer_.erase(buffer_.begin(), buffer_.begin() + packetSize);
    ++packets_;
  }
}

}  // namespace da
