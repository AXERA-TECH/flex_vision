// IMU CDC packet parser: CRC-8 + grouped records.
//
// Ported 1:1 from PacketParser/crc8 in python_ref/imu_acm_receiver.py.
// Wire layout: 0xAA 0x55 | payload_len (u16 LE) | payload | crc8
//   payload is a whole number of 20-byte records
//   record: timestamp_ns (u64 LE), acc xyz (int16 LE), gyro xyz (int16 LE)
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace da {

struct ImuGroup {
  uint64_t timestampRaw = 0;
  int16_t acc[3] = {0, 0, 0};
  int16_t gyro[3] = {0, 0, 0};
};

inline constexpr size_t kImuSampleSize = 20;
inline constexpr size_t kImuMaxPayload = 4096;

// CRC-8, polynomial 0x07, initial value 0x00.
uint8_t crc8(const uint8_t* data, size_t size);

class PacketParser {
 public:
  // Feeds bytes and appends every complete, CRC-valid record to `out`.
  void feed(const uint8_t* data, size_t size, std::vector<ImuGroup>* out);

  long long packets() const { return packets_; }
  long long crcErrors() const { return crcErrors_; }
  long long formatErrors() const { return formatErrors_; }

 private:
  std::vector<uint8_t> buffer_;
  long long packets_ = 0;
  long long crcErrors_ = 0;
  long long formatErrors_ = 0;
};

}  // namespace da
