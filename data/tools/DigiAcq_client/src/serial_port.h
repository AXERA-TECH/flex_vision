// Win32 serial port for the IMU CDC link.
//
// Replaces pyserial.  The read strategy is copied from
// imu_acm_receiver.py:492-535: read only what has ALREADY arrived
// (ClearCommError -> cbInQue) and otherwise fall back to a short blocking read.
//
// Why that matters: read(4096) waits for the buffer to fill or for the timeout,
// and a 401 Hz x 20 B stream (8 kB/s) never fills 4096 bytes, so every call
// blocked for the whole timeout and samples reached the UI in ~100 ms chunks -
// a steady 401 Hz stream then measured as ~10 fps and the attitude trailed the
// video by exactly that much.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace da {

// One serial port as reported by SetupAPI.
struct ComPortInfo {
  std::string device;  // "COM36"
  std::string description;
};

// Enumerates the serial ports that exist right now.
//
// The board's CDC link shows up as a COM port whose description usually
// contains "USB Serial" or the vendor name.  Listing them is how an operator
// finds the number to pass to --imu-port instead of guessing.
std::vector<ComPortInfo> listComPorts();

class SerialPort {
 public:
  SerialPort() = default;
  ~SerialPort();

  SerialPort(const SerialPort&) = delete;
  SerialPort& operator=(const SerialPort&) = delete;

  // `portName` accepts "COM36" or "\\\\.\\COM36".
  bool open(const std::string& portName, int baud, std::string* error);
  void close();
  bool isOpen() const;

  // Bytes already queued in the driver, 0 when the port is closed.
  size_t bytesAvailable() const;

  // Reads up to `size` bytes.  Returns 0 on timeout or when the port is closed.
  size_t read(uint8_t* buffer, size_t size);

 private:
  void* handle_ = nullptr;  // HANDLE, kept void* so windows.h stays out of the header
};

}  // namespace da
