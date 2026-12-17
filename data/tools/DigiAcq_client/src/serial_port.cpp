#include "serial_port.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <devguid.h>
#  include <setupapi.h>
#endif

namespace da {

#if defined(_WIN32)

SerialPort::~SerialPort() { close(); }

namespace {

std::string normalizePortName(const std::string& portName) {
  // CreateFile needs the \\.\COMn form once the index reaches COM10.
  if (portName.rfind("\\\\.\\", 0) == 0) return portName;
  return "\\\\.\\" + portName;
}

std::string lastErrorMessage(unsigned long code) {
  char* text = nullptr;
  const unsigned long flags = FORMAT_MESSAGE_ALLOCATE_BUFFER |
                              FORMAT_MESSAGE_FROM_SYSTEM |
                              FORMAT_MESSAGE_IGNORE_INSERTS;
  const unsigned long length = FormatMessageA(
      flags, nullptr, code, 0, reinterpret_cast<char*>(&text), 0, nullptr);
  std::string message = (length != 0 && text != nullptr) ? std::string(text, length)
                                                        : std::string("unknown error");
  if (text != nullptr) LocalFree(text);
  while (!message.empty() && (message.back() == '\n' || message.back() == '\r')) {
    message.pop_back();
  }
  return message;
}

}  // namespace

std::vector<ComPortInfo> listComPorts() {
  std::vector<ComPortInfo> ports;

  // GUID_DEVCLASS_PORTS is the class the board's USB CDC link registers under.
  // This is how an operator finds the COM number instead of guessing it.
  HDEVINFO deviceInfo =
      SetupDiGetClassDevsA(&GUID_DEVCLASS_PORTS, nullptr, nullptr, DIGCF_PRESENT);
  if (deviceInfo == INVALID_HANDLE_VALUE) return ports;

  SP_DEVINFO_DATA infoData = {};
  infoData.cbSize = sizeof(infoData);
  for (DWORD index = 0; SetupDiEnumDeviceInfo(deviceInfo, index, &infoData); ++index) {
    HKEY key = SetupDiOpenDevRegKey(deviceInfo, &infoData, DICS_FLAG_GLOBAL, 0, DIREG_DEV,
                                    KEY_READ);
    if (key == INVALID_HANDLE_VALUE) continue;

    char portName[64] = {0};
    DWORD size = sizeof(portName);
    DWORD valueType = 0;
    const LONG status = RegQueryValueExA(key, "PortName", nullptr, &valueType,
                                         reinterpret_cast<LPBYTE>(portName), &size);
    RegCloseKey(key);
    if (status != ERROR_SUCCESS || portName[0] == '\0') continue;

    // Friendly name, e.g. "USB Serial Device (COM36)".
    char friendly[256] = {0};
    DWORD friendlySize = sizeof(friendly);
    DWORD propertyType = 0;
    if (!SetupDiGetDeviceRegistryPropertyA(deviceInfo, &infoData, SPDRP_FRIENDLYNAME,
                                           &propertyType, reinterpret_cast<PBYTE>(friendly),
                                           sizeof(friendly), &friendlySize)) {
      friendly[0] = '\0';
    }

    ComPortInfo info;
    info.device = portName;
    info.description = friendly[0] != '\0' ? friendly : "(no description)";
    ports.push_back(info);
  }
  SetupDiDestroyDeviceInfoList(deviceInfo);

  // Sort COM2 before COM10.
  std::sort(ports.begin(), ports.end(), [](const ComPortInfo& a, const ComPortInfo& b) {
    const int na = std::atoi(a.device.c_str() + 3);
    const int nb = std::atoi(b.device.c_str() + 3);
    return na != nb ? na < nb : a.device < b.device;
  });
  return ports;
}

bool SerialPort::open(const std::string& portName, int baud, std::string* error) {
  close();

  const std::string path = normalizePortName(portName);
  HANDLE handle = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    if (error) *error = path + ": " + lastErrorMessage(GetLastError());
    return false;
  }

  DCB dcb = {};
  dcb.DCBlength = sizeof(dcb);
  if (!GetCommState(handle, &dcb)) {
    if (error) *error = path + ": GetCommState failed";
    CloseHandle(handle);
    return false;
  }
  dcb.BaudRate = static_cast<DWORD>(baud);
  dcb.ByteSize = 8;
  dcb.Parity = NOPARITY;
  dcb.StopBits = ONESTOPBIT;
  dcb.fBinary = TRUE;
  // The CDC link carries binary samples; any flow control would corrupt them.
  dcb.fOutxCtsFlow = FALSE;
  dcb.fOutxDsrFlow = FALSE;
  dcb.fDtrControl = DTR_CONTROL_DISABLE;
  dcb.fDsrSensitivity = FALSE;
  dcb.fOutX = FALSE;
  dcb.fInX = FALSE;
  dcb.fRtsControl = RTS_CONTROL_DISABLE;
  if (!SetCommState(handle, &dcb)) {
    if (error) *error = path + ": SetCommState failed (" + lastErrorMessage(GetLastError()) + ")";
    CloseHandle(handle);
    return false;
  }

  // 100 ms, matching serial.Serial(timeout=0.1).
  COMMTIMEOUTS timeouts = {};
  timeouts.ReadIntervalTimeout = MAXDWORD;  // return immediately with what arrived
  timeouts.ReadTotalTimeoutMultiplier = 0;
  timeouts.ReadTotalTimeoutConstant = 100;
  timeouts.WriteTotalTimeoutMultiplier = 0;
  timeouts.WriteTotalTimeoutConstant = 100;
  SetCommTimeouts(handle, &timeouts);

  SetupComm(handle, 64 * 1024, 64 * 1024);
  PurgeComm(handle, PURGE_RXCLEAR | PURGE_TXCLEAR);

  handle_ = handle;
  return true;
}

void SerialPort::close() {
  if (handle_ != nullptr) {
    CloseHandle(static_cast<HANDLE>(handle_));
    handle_ = nullptr;
  }
}

bool SerialPort::isOpen() const { return handle_ != nullptr; }

size_t SerialPort::bytesAvailable() const {
  if (handle_ == nullptr) return 0;
  COMSTAT status = {};
  DWORD errors = 0;
  if (!ClearCommError(static_cast<HANDLE>(handle_), &errors, &status)) return 0;
  return status.cbInQue;
}

size_t SerialPort::read(uint8_t* buffer, size_t size) {
  if (handle_ == nullptr || buffer == nullptr || size == 0) return 0;
  DWORD read = 0;
  if (!ReadFile(static_cast<HANDLE>(handle_), buffer, static_cast<DWORD>(size), &read, nullptr)) {
    return 0;
  }
  return static_cast<size_t>(read);
}

#else  // !_WIN32

std::vector<ComPortInfo> listComPorts() { return {}; }

SerialPort::~SerialPort() {}
bool SerialPort::open(const std::string&, int, std::string* error) {
  if (error) *error = "serial port is only implemented on Windows";
  return false;
}
void SerialPort::close() {}
bool SerialPort::isOpen() const { return false; }
size_t SerialPort::bytesAvailable() const { return 0; }
size_t SerialPort::read(uint8_t*, size_t) { return 0; }

#endif

}  // namespace da
