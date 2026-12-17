#include "mf_capture.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <sstream>
#include <thread>

#include "constants.h"

#if defined(_WIN32)

// Media Foundation headers, in the order Microsoft documents.
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include <ks.h>
#include <ksmedia.h>

namespace da {
namespace {

// Grace period between interrupting a stalled read and retiring the thread.
//
// 0.6 s is ~18 frame periods at 30 fps: long enough for a driver that really does
// honour Shutdown() to deliver a frame, short enough that the operator sees a
// brief freeze rather than a dead panel.  Non-blocking, so it costs the UI nothing.
constexpr double kRescueGraceS = 0.6;


// RAII guard for AddRef/Release of any MF interface.
template <typename T>
class ComPtr {
 public:
  ComPtr() = default;
  ~ComPtr() { reset(); }
  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;

  T** operator&() { return &ptr_; }
  T* operator->() const { return ptr_; }
  T* get() const { return ptr_; }
  explicit operator bool() const { return ptr_ != nullptr; }

  // Takes ownership of an already-AddRef'd pointer, releasing the old one.
  void adopt(T* ptr) {
    if (ptr != ptr_) {
      reset();
      ptr_ = ptr;
    }
  }

  void reset() {
    if (ptr_ != nullptr) {
      ptr_->Release();
      ptr_ = nullptr;
    }
  }

 private:
  T* ptr_ = nullptr;
};

// One-time MFStartup for the whole process.
bool ensureMediaFoundation() {
  static std::once_flag once;
  static bool ok = false;
  std::call_once(once, []() {
    const HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
    ok = SUCCEEDED(hr);
    if (!ok) {
      std::fprintf(stderr, "mf: MFStartup failed (0x%08lX)\n", static_cast<unsigned long>(hr));
    }
  });
  return ok;
}

struct SubtypeEntry {
  const GUID* guid;
  const char* name;
};

const SubtypeEntry kKnownSubtypes[] = {
    {&MFVideoFormat_MJPG, "MJPG"},   {&MFVideoFormat_YUY2, "YUY2"},
    {&MFVideoFormat_NV12, "NV12"},   {&MFVideoFormat_IYUV, "IYUV"},
    {&MFVideoFormat_YV12, "YV12"},   {&MFVideoFormat_RGB24, "RGB24"},
    {&MFVideoFormat_RGB32, "RGB32"}, {&MFVideoFormat_ARGB32, "ARGB32"},
    {&MFVideoFormat_H264, "H264"},   {&MFVideoFormat_HEVC, "HEVC"},
};

std::string guidToHex(const GUID& guid) {
  char text[64];
  std::snprintf(text, sizeof(text), "{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
                static_cast<unsigned long>(guid.Data1), guid.Data2, guid.Data3, guid.Data4[0],
                guid.Data4[1], guid.Data4[2], guid.Data4[3], guid.Data4[4], guid.Data4[5],
                guid.Data4[6], guid.Data4[7]);
  return text;
}

std::string guidToSubtypeName(const GUID& guid) {
  for (const SubtypeEntry& entry : kKnownSubtypes) {
    if (std::memcmp(&guid, entry.guid, sizeof(GUID)) == 0) return entry.name;
  }
  return guidToHex(guid);
}

GUID subtypeFromName(const char* name) {
  if (name != nullptr) {
    for (const SubtypeEntry& entry : kKnownSubtypes) {
      if (std::strcmp(entry.name, name) == 0) return *entry.guid;
    }
  }
  return MFVideoFormat_MJPG;
}

bool guidEquals(const GUID& a, const GUID& b) { return std::memcmp(&a, &b, sizeof(GUID)) == 0; }

std::string hexPreview(const uint8_t* data, size_t size) {
  if (data == nullptr || size == 0) return "-";
  const size_t shown = size < 8 ? size : 8;
  std::string text;
  char byte[4];
  for (size_t i = 0; i < shown; ++i) {
    std::snprintf(byte, sizeof(byte), "%02X", data[i]);
    if (i != 0) text += ' ';
    text += byte;
  }
  if (size > shown) text += " ...";
  return text;
}

// Reads the frame size, frame rate and bit depth off a media type.
void describeMediaType(IMFMediaType* type, NativeMode* mode) {
  UINT32 w = 0;
  UINT32 h = 0;
  if (SUCCEEDED(MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &w, &h))) {
    mode->width = w;
    mode->height = h;
  }
  UINT32 fpsNum = 0;
  UINT32 fpsDen = 0;
  if (SUCCEEDED(MFGetAttributeRatio(type, MF_MT_FRAME_RATE, &fpsNum, &fpsDen)) && fpsDen != 0) {
    mode->fps = static_cast<double>(fpsNum) / static_cast<double>(fpsDen);
  }
  UINT32 sampleSize = 0;
  if (SUCCEEDED(type->GetUINT32(MF_MT_SAMPLE_SIZE, &sampleSize))) {
    mode->bitDepth = sampleSize;
  }
  GUID subtype = {};
  if (SUCCEEDED(type->GetGUID(MF_MT_SUBTYPE, &subtype))) {
    mode->subtype = guidToSubtypeName(subtype);
  }
}

struct DeviceInfo {
  std::string name;
  std::string symbolicLink;
  // The activation object MFEnumDeviceSources hands back.  THIS is the object
  // that opens a device: MFCreateDeviceSourceActivate does not accept a symbolic
  // link (it fails with 0xC00D36E6 MF_E_ATTRIBUTENOTFOUND), which is why an
  // earlier version listed three devices with zero formats.
  IMFActivate* activate = nullptr;

  DeviceInfo() = default;
  DeviceInfo(const DeviceInfo&) = delete;
  DeviceInfo& operator=(const DeviceInfo&) = delete;
  DeviceInfo(DeviceInfo&& other) noexcept
      : name(std::move(other.name)),
        symbolicLink(std::move(other.symbolicLink)),
        activate(other.activate) {
    other.activate = nullptr;
  }
  DeviceInfo& operator=(DeviceInfo&& other) noexcept {
    if (this != &other) {
      if (activate != nullptr) activate->Release();
      name = std::move(other.name);
      symbolicLink = std::move(other.symbolicLink);
      activate = other.activate;
      other.activate = nullptr;
    }
    return *this;
  }
  ~DeviceInfo() {
    if (activate != nullptr) {
      activate->Release();
      activate = nullptr;
    }
  }
};

// Enumerates video capture devices; keeps the IMFActivate alive because it is
// the only handle that reliably opens the device.
std::vector<DeviceInfo> enumerateVideoDevices() {
  std::vector<DeviceInfo> devices;
  if (!ensureMediaFoundation()) return devices;

  ComPtr<IMFAttributes> attributes;
  if (FAILED(MFCreateAttributes(&attributes, 2))) return devices;
  attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                      MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);

  IMFActivate** activations = nullptr;
  UINT32 count = 0;
  if (FAILED(MFEnumDeviceSources(attributes.get(), &activations, &count))) return devices;

  for (UINT32 i = 0; i < count; ++i) {
    IMFActivate* activate = activations[i];
    if (activate == nullptr) continue;

    DeviceInfo info;
    // Keep the activation object: ownership moves into DeviceInfo.
    info.activate = activate;

    wchar_t* nameBuffer = nullptr;
    UINT32 nameLength = 0;
    if (SUCCEEDED(activate->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &nameBuffer,
                                               &nameLength)) &&
        nameBuffer != nullptr) {
      char utf8[512] = {0};
      WideCharToMultiByte(CP_UTF8, 0, nameBuffer, -1, utf8, sizeof(utf8) - 1, nullptr, nullptr);
      info.name = utf8;
      CoTaskMemFree(nameBuffer);
    }
    if (info.name.empty()) info.name = "(unnamed)";

    wchar_t* linkBuffer = nullptr;
    UINT32 linkLength = 0;
    if (SUCCEEDED(activate->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK,
                                               &linkBuffer, &linkLength)) &&
        linkBuffer != nullptr) {
      char linkUtf8[1024] = {0};
      WideCharToMultiByte(CP_UTF8, 0, linkBuffer, -1, linkUtf8, sizeof(linkUtf8) - 1, nullptr,
                          nullptr);
      info.symbolicLink = linkUtf8;
      CoTaskMemFree(linkBuffer);
    }

    devices.push_back(std::move(info));
  }
  if (activations != nullptr) CoTaskMemFree(activations);
  return devices;
}

// Creates a reader from an activation object, with all processing disabled.
// Outputs raw pointers; the caller adopts them into a ComPtr.
//
// Retries with backoff: a UVC device that was just probed (or that another
// reader released a moment ago) needs a few tens of milliseconds before
// ActivateObject succeeds again.  Without the retry the viewer's own format
// enumeration left the device transiently busy and the capture thread reported
// "cannot activate" forever.
bool openReaderFromActivate(IMFActivate* activate, IMFSourceReader** outReader,
                            IMFMediaSource** outSource) {
  if (activate == nullptr || outReader == nullptr) return false;
  *outReader = nullptr;
  if (outSource != nullptr) *outSource = nullptr;
  if (!ensureMediaFoundation()) return false;

  ComPtr<IMFAttributes> readerAttrs;
  if (FAILED(MFCreateAttributes(&readerAttrs, 2))) return false;
  // Processing OFF so the sample bytes stay native: an MJPG decode would drop
  // the APP15 AXTS segment and a YUY2 -> RGB conversion would drop the RVLD
  // payload.
  readerAttrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, FALSE);
  readerAttrs->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, FALSE);

  HRESULT lastHr = E_FAIL;
  for (int attempt = 0; attempt < 12; ++attempt) {
    IMFMediaSource* rawSource = nullptr;
    lastHr = activate->ActivateObject(__uuidof(IMFMediaSource),
                                      reinterpret_cast<void**>(&rawSource));
    if (FAILED(lastHr) || rawSource == nullptr) {
      if (attempt == 0) {
        std::fprintf(stderr, "mf: ActivateObject hr=0x%08lX\n",
                     static_cast<unsigned long>(lastHr));
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(60));
      continue;
    }

    IMFSourceReader* rawReader = nullptr;
    const HRESULT readerHr =
        MFCreateSourceReaderFromMediaSource(rawSource, readerAttrs.get(), &rawReader);
    if (FAILED(readerHr) || rawReader == nullptr) {
      if (attempt == 0) {
        std::fprintf(stderr, "mf: MFCreateSourceReaderFromMediaSource hr=0x%08lX\n",
                     static_cast<unsigned long>(readerHr));
      }
      rawSource->Shutdown();
      rawSource->Release();
      lastHr = readerHr;
      std::this_thread::sleep_for(std::chrono::milliseconds(60));
      continue;
    }

    *outReader = rawReader;
    if (outSource != nullptr) *outSource = rawSource;
    return true;
  }
  std::fprintf(stderr, "mf: openReaderFromActivate gave up (last hr=0x%08lX)\n",
               static_cast<unsigned long>(lastHr));
  return false;
}

// Resolves a FRESH activation object for a device.
//
// An IMFActivate is single-use in practice: once the media source it produced
// has been shut down, activating the same object again yields a source that
// MFCreateSourceReaderFromMediaSource rejects with MF_E_INVALIDSTREAMNUMBER
// (0xC00D3E85).  Enumerating again gives a new activator, which is what lets the
// same device be probed, then opened, then reopened after a USB hiccup.
IMFActivate* acquireFreshActivate(const std::string& symbolicLink) {
  if (symbolicLink.empty()) return nullptr;
  for (const DeviceInfo& info : enumerateVideoDevices()) {
    if (info.symbolicLink == symbolicLink && info.activate != nullptr) {
      info.activate->AddRef();
      return info.activate;
    }
  }
  return nullptr;
}

// Collects every native mode reachable through one activation object.
struct ModeProbe {
  std::vector<NativeMode> modes;
  long readerHr = 0;
  long firstTypeHr = 0;
};

ModeProbe probeNativeModes(const std::string& symbolicLink) {
  ModeProbe probe;
  IMFActivate* fresh = acquireFreshActivate(symbolicLink);
  if (fresh == nullptr) {
    probe.readerHr = E_FAIL;
    return probe;
  }
  ComPtr<IMFActivate> activate;
  activate.adopt(fresh);

  IMFSourceReader* rawReader = nullptr;
  IMFMediaSource* rawSource = nullptr;
  if (!openReaderFromActivate(activate.get(), &rawReader, &rawSource)) {
    probe.readerHr = E_FAIL;
    return probe;
  }
  ComPtr<IMFSourceReader> reader;
  ComPtr<IMFMediaSource> source;
  reader.adopt(rawReader);
  source.adopt(rawSource);

  for (DWORD index = 0;; ++index) {
    IMFMediaType* rawType = nullptr;
    const HRESULT hr = reader->GetNativeMediaType(
        static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), index, &rawType);
    if (index == 0) probe.firstTypeHr = hr;
    if (FAILED(hr) || rawType == nullptr) break;

    GUID major = {};
    if (SUCCEEDED(rawType->GetGUID(MF_MT_MAJOR_TYPE, &major)) &&
        guidEquals(major, MFMediaType_Video)) {
      NativeMode mode;
      describeMediaType(rawType, &mode);
      if (mode.width > 0 && mode.height > 0) probe.modes.push_back(mode);
    }
    rawType->Release();
  }

  // Release the hardware before returning.  Without this the device stays
  // claimed and the very next ActivateObject on the same device fails - which
  // is exactly why --probe reported "cannot activate the device" after a
  // successful --list-devices.
  reader.reset();
  if (source) source->Shutdown();
  return probe;
}

// True when the device advertises the requested subtype at the requested size.
bool hasNativeMode(const std::vector<NativeMode>& modes, const std::string& subtype,
                   unsigned wantWidth, unsigned wantHeight) {
  for (const NativeMode& mode : modes) {
    if (mode.subtype != subtype) continue;
    if (wantWidth != 0 && mode.width != wantWidth) continue;
    if (wantHeight != 0 && mode.height != wantHeight) continue;
    return true;
  }
  return false;
}

bool nameContains(const std::string& haystack, const std::string& needle) {
  if (needle.empty()) return false;
  return haystack.find(needle) != std::string::npos;
}

}  // namespace

// ---------------------------------------------------------------------------
// Public diagnostic helpers
// ---------------------------------------------------------------------------
std::vector<DeviceListing> listVideoDevices() {
  std::vector<DeviceListing> listings;
  for (const DeviceInfo& info : enumerateVideoDevices()) {
    DeviceListing listing;
    listing.name = info.name;
    listing.symbolicLink = info.symbolicLink;
    const ModeProbe probe = probeNativeModes(info.symbolicLink);
    listing.modes = probe.modes;
    listing.readerHr = probe.readerHr;
    listing.firstTypeHr = probe.firstTypeHr;
    listings.push_back(listing);
  }
  return listings;
}

std::string formatDeviceListings(const std::vector<DeviceListing>& devices) {
  if (devices.empty()) {
    return "device scan: no video capture device responded (is the board plugged in?)";
  }

  auto hex = [](long hr) {
    char text[24];
    std::snprintf(text, sizeof(text), "0x%08lX", static_cast<unsigned long>(hr));
    return std::string(text);
  };

  std::ostringstream out;
  out << "device scan: " << devices.size() << " video capture device(s)\n";
  for (size_t i = 0; i < devices.size(); ++i) {
    const DeviceListing& device = devices[i];
    out << "  [" << i << "] " << device.name << "\n";
    if (device.modes.empty()) {
      out << "      NO NATIVE TYPES";
      if (device.readerHr != 0) out << " (activate hr=" << hex(device.readerHr) << ")";
      if (device.firstTypeHr != 0) out << " (GetNativeMediaType hr=" << hex(device.firstTypeHr) << ")";
      out << "\n      -> the device cannot be opened for raw capture\n";
      continue;
    }
    for (const NativeMode& mode : device.modes) {
      char line[160];
      std::snprintf(line, sizeof(line), "      %-6s %4ux%-4u @ %5.2f fps\n", mode.subtype.c_str(),
                    mode.width, mode.height, mode.fps);
      out << line;
    }
  }
  return out.str();
}

std::string subtypeToString(const std::string& guidBytes) {
  if (guidBytes.size() != sizeof(GUID)) return guidBytes;
  GUID guid = {};
  std::memcpy(&guid, guidBytes.data(), sizeof(GUID));
  return guidToSubtypeName(guid);
}

// ---------------------------------------------------------------------------
// MfCapture
// ---------------------------------------------------------------------------
struct MfCapture::Impl {
  std::thread thread;
  std::atomic<bool> stop{false};
  mutable std::mutex lock;
  std::deque<RawSample> queue;
  RawSample latest;
  bool hasLatest = false;
  long long seq = 0;
  CaptureStats stats;
  NegotiatedFormat negotiated;
  std::string symbolicLink;
  bool opened = false;
  int deviceIndex = -1;
  std::string deviceName;
  std::string subtypeName = "MJPG";
  // Bumped by forceReopen(); the read loop compares it against the value it was
  // started with and rebuilds the reader when they differ.  This is how a stream
  // stuck inside a blocking ReadSample() is rescued without another thread
  // touching the reader (which MF does not allow).
  std::atomic<unsigned long long> reopenRequest{0};
  // Non-blocking rescue state machine: forceReopen() opens a rescue and
  // pollReopen() closes it on a later UI round, so the UI thread never sleeps.
  bool rescueActive = false;
  long long rescueFramesAtStart = 0;
  double rescueDeadline = 0.0;
  // Incremented by forceReopen() when a rescue abandons the reader thread.  A
  // thread whose generation no longer matches is STALE: it must exit without
  // touching the thread handle, because its replacement owns it.
  std::atomic<unsigned long long> generation{0};
  // Cleared when a reader thread starts, set when it leaves its loop, so
  // forceReopen() can tell a self-rebuilding loop from a wedged thread.
  bool readThreadExited = true;
  // AddRef'd handle to the CURRENT media source, so the watchdog can call
  // Shutdown() on it from the UI thread.
  //
  // WHY THIS IS THE ONLY THING THAT WORKS
  // -------------------------------------
  // ReadSample() is synchronous here: a UVC endpoint that stops delivering makes
  // it block forever, and a flag checked AFTER the call never runs.  Measured:
  // depth froze at frame 149, the watchdog fired 18 times, and nothing recovered
  // because the thread never returned to look at the flag.
  //
  // IMFMediaSource::Shutdown() is documented as safe to call at any time and it
  // aborts every pending call on that source, which makes the blocked ReadSample
  // return an error and lets the loop rebuild.  Guarded by `lock` so it cannot
  // race with the capture thread clearing the pointer.
  IMFMediaSource* liveSource = nullptr;
  // Time of the first ReadSample() attempt since the last successful frame, and
  // of the last frame.  Used by the main-thread watchdog.
  double readStarted = 0.0;
};

MfCapture::MfCapture(DeviceSpec spec, size_t historySize)
    : spec_(std::move(spec)), historySize_(historySize), impl_(new Impl()) {}

MfCapture::~MfCapture() { stop(); }

bool MfCapture::open(std::string* error) {
  if (!ensureMediaFoundation()) {
    if (error) *error = "Media Foundation is unavailable";
    return false;
  }

  const std::vector<DeviceInfo> devices = enumerateVideoDevices();
  if (devices.empty()) {
    if (error) *error = "no video capture device found";
    return false;
  }

  const std::string wantedSubtype = (std::strcmp(spec_.subtypeName, "YUY2") == 0) ? "YUY2" : "MJPG";
  int index = -1;
  std::string how;

  // 1. Resolution fingerprint.  This is what the Python build relied on and it
  //    is the only reliable identifier: the enumeration order changes when a
  //    laptop webcam is present.
  if (spec_.autoDetect && spec_.width != 0 && spec_.height != 0) {
    for (size_t i = 0; i < devices.size() && index < 0; ++i) {
      const ModeProbe probe = probeNativeModes(devices[i].symbolicLink);
      if (hasNativeMode(probe.modes, wantedSubtype, spec_.width, spec_.height)) {
        index = static_cast<int>(i);
        how = "resolution " + std::to_string(spec_.width) + "x" +
              std::to_string(spec_.height) + " " + wantedSubtype;
      }
    }
  }

  // 2. Friendly name.  The board enumerates as "UVC Camera", the same name the
  //    Python build passed to FFmpeg; this rescues boards whose VENC geometry
  //    differs from the compiled-in fingerprint.
  if (index < 0 && spec_.autoDetect && !spec_.preferredName.empty()) {
    for (size_t i = 0; i < devices.size() && index < 0; ++i) {
      if (nameContains(devices[i].name, spec_.preferredName)) {
        const ModeProbe probe = probeNativeModes(devices[i].symbolicLink);
        if (hasNativeMode(probe.modes, wantedSubtype, 0, 0)) {
          index = static_cast<int>(i);
          how = "name \"" + spec_.preferredName + "\" with " + wantedSubtype;
        }
      }
    }
  }

  // 3. Configured index.
  if (index < 0) {
    if (spec_.fallbackIndex < 0 || spec_.fallbackIndex >= static_cast<int>(devices.size())) {
      if (error) {
        *error = "device index " + std::to_string(spec_.fallbackIndex) + " is out of range\n" +
                 formatDeviceListings(listVideoDevices());
      }
      return false;
    }
    index = spec_.fallbackIndex;
    how = "fallback index " + std::to_string(index);
  }

  {
    std::lock_guard<std::mutex> guard(impl_->lock);
    impl_->symbolicLink = devices[static_cast<size_t>(index)].symbolicLink;
    impl_->deviceName = devices[static_cast<size_t>(index)].name;
    impl_->deviceIndex = index;
    impl_->subtypeName = wantedSubtype;
    impl_->opened = !impl_->symbolicLink.empty();
  }

  if (!impl_->opened) {
    if (error) *error = "device has no usable symbolic link";
    return false;
  }

  std::printf("%s: selected device [%d] \"%s\" by %s\n", spec_.label.c_str(), index,
              devices[static_cast<size_t>(index)].name.c_str(), how.c_str());
  std::fflush(stdout);
  return true;
}

void MfCapture::start() {
  // A joinable thread means one is already running.  After forceReopen() has
  // detached the wedged thread the handle is empty, so the replacement starts.
  if (!impl_->opened || impl_->thread.joinable()) return;
  impl_->stop.store(false);
  const unsigned long long myGeneration = impl_->generation.load();
  {
    std::lock_guard<std::mutex> guard(impl_->lock);
    impl_->readThreadExited = false;
  }
  // Captured copies: a thread the watchdog abandons outlives this object, so the
  // body must reach the shared state through state, never through 	his.
  std::shared_ptr<Impl> state = impl_;
  DeviceSpec spec = spec_;
  size_t historySize = historySize_;
  impl_->thread = std::thread([state, spec, historySize, myGeneration]() {
    // The reader lives on this thread so a blocking ReadSample never stalls the
    // UI.  A dead stream is rebuilt rather than polled forever.
    const GUID wanted = subtypeFromName(state->subtypeName.c_str());

    // Drops the published source handle.  Called at the end of EVERY reader
    // incarnation (including the early-exit paths) so forceReopen() can never
    // reach a source object that this thread is about to free.
    auto retractLiveSource = [state]() {
      std::lock_guard<std::mutex> guard(state->lock);
      if (state->liveSource != nullptr) {
        state->liveSource->Release();  // the reference added when it was published
        state->liveSource = nullptr;
      }
    };

    while (!state->stop.load()) {
      // Snapshot the reopen counter for THIS incarnation of the reader.  If the
      // watchdog bumps it while we are blocked in ReadSample, the check after the
      // read returns will see the change and rebuild.
      const unsigned long long reopenMark = state->reopenRequest.load();
      IMFSourceReader* rawReader = nullptr;
      IMFMediaSource* rawSource = nullptr;
      // A fresh activation object every time: the previous one is consumed by
      // its own Shutdown, and reusing it fails with 0xC00D3E85.
      IMFActivate* fresh = acquireFreshActivate(state->symbolicLink);
      ComPtr<IMFActivate> activate;
      if (fresh != nullptr) activate.adopt(fresh);
      if (fresh == nullptr || !openReaderFromActivate(activate.get(), &rawReader, &rawSource)) {
        {
          std::lock_guard<std::mutex> guard(state->lock);
          state->stats.fail += 1;
          state->stats.consecutiveFail += 1;
          state->stats.detail = "cannot open the capture device (see console for the HRESULT)";
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        continue;
      }
      ComPtr<IMFSourceReader> reader;
      ComPtr<IMFMediaSource> source;
      reader.adopt(rawReader);
      source.adopt(rawSource);

      // Publish this source so forceReopen() can Shutdown() it from the UI thread.
      // AddRef because the ComPtr above still owns the original reference.
      {
        std::lock_guard<std::mutex> guard(state->lock);
        source->AddRef();
        state->liveSource = source.get();
      }

      // Try the requested subtype EXACTLY at the requested size first.  Asking
      // for a bare subtype lets the driver settle on whatever its default mode
      // is, which is how a 2880x2160 mosaic silently became 640x480.
      HRESULT hr = E_FAIL;
      bool configured = false;
      const unsigned sizes[2][2] = {{spec.width, spec.height}, {0, 0}};
      for (const auto& size : sizes) {
        if (configured) break;
        ComPtr<IMFMediaType> mediaType;
        if (FAILED(MFCreateMediaType(&mediaType))) break;
        mediaType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        mediaType->SetGUID(MF_MT_SUBTYPE, wanted);
        if (size[0] != 0 && size[1] != 0) {
          MFSetAttributeSize(mediaType.get(), MF_MT_FRAME_SIZE, size[0], size[1]);
        }
        hr = reader->SetCurrentMediaType(0, nullptr, mediaType.get());
        configured = SUCCEEDED(hr);
      }

      if (!configured) {
        {
          std::lock_guard<std::mutex> guard(state->lock);
          state->stats.detail = "SetCurrentMediaType(" + state->subtypeName +
                                ") failed (device rejected the native subtype)";
          state->stats.consecutiveFail += 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        continue;
      }

      // Read back what MF actually agreed to.  MF may substitute a format when
      // it cannot honour the request, and that silently breaks the parsers.
      NegotiatedFormat negotiated;
      negotiated.valid = true;
      negotiated.requestedSubtype = state->subtypeName;
      {
        IMFMediaType* actualRaw = nullptr;
        if (SUCCEEDED(reader->GetCurrentMediaType(0, &actualRaw)) && actualRaw != nullptr) {
          NativeMode mode;
          describeMediaType(actualRaw, &mode);
          negotiated.subtype = mode.subtype;
          negotiated.width = mode.width;
          negotiated.height = mode.height;
          negotiated.fps = mode.fps;
          negotiated.bitDepth = mode.bitDepth;
          actualRaw->Release();
        }
        if (negotiated.subtype.empty()) negotiated.subtype = state->subtypeName;
        negotiated.substituted = negotiated.subtype != state->subtypeName;
      }

      {
        std::lock_guard<std::mutex> guard(state->lock);
        state->negotiated = negotiated;
        state->stats.detail.clear();
      }

      std::printf("%s: opened index=%d \"%s\" requested=%s actual=%s %ux%u @ %.2f fps",
                  spec.label.c_str(), state->deviceIndex, state->deviceName.c_str(),
                  state->subtypeName.c_str(), negotiated.subtype.c_str(), negotiated.width,
                  negotiated.height, negotiated.fps);
      if (negotiated.substituted) {
        std::printf(" <-- FORMAT SUBSTITUTED, the parser will not see %s",
                    state->subtypeName.c_str());
      }
      std::printf("\n");
      std::fflush(stdout);

      long long readErrors = 0;
      while (!state->stop.load()) {
        DWORD streamIndex = 0;
        DWORD flags = 0;
        LONGLONG timestamp = 0;
        IMFSample* sample = nullptr;
        hr = reader->ReadSample(0, 0, &streamIndex, &flags, &timestamp, &sample);

        // Did the watchdog ask for a rebuild while we were blocked here?  Do this
        // BEFORE interpreting the result: a forced reopen makes the pending read
        // fail with a meaningless HRESULT, and reporting it as a stream error
        // would hide what actually happened.
        if (state->reopenRequest.load() != reopenMark) {
          if (sample != nullptr) sample->Release();
          {
            std::lock_guard<std::mutex> guard(state->lock);
            state->stats.reopenCount += 1;
            state->stats.detail = "watchdog reopened the device (no frames arriving)";
          }
          std::printf("%s: watchdog reopening (no frame within the timeout)\n",
                      spec.label.c_str());
          std::fflush(stdout);
          break;
        }

        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
          // A UVC stream that hit MF_E_END_OF_STREAM never recovers on its own,
          // and each failed read blocks for up to ~10 s.  Rebuild on the FIRST
          // failure: waiting for elapsed time added nothing.
          std::lock_guard<std::mutex> guard(state->lock);
          state->stats.fail += 1;
          state->stats.consecutiveFail += 1;
          state->stats.reopenCount += 1;
          char reason[96];
          std::snprintf(reason, sizeof(reason), "%s (hr=0x%08lX flags=0x%lX)",
                        (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0 ? "end of stream"
                                                                     : "ReadSample failed",
                        static_cast<unsigned long>(hr), static_cast<unsigned long>(flags));
          state->stats.detail = reason;
          break;
        }

        if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0) {
          std::lock_guard<std::mutex> guard(state->lock);
          state->stats.detail = "media type changed mid-stream";
        }

        if (sample == nullptr) {
          // No sample and no error: the reader is just waiting for the first
          // frame.  Count a few of these so a device that opens but never
          // delivers is visible in the UI instead of looking "fine".
          ++readErrors;
          if (readErrors == 30) {
            std::lock_guard<std::mutex> guard(state->lock);
            state->stats.detail = "no samples delivered (device opened but is silent)";
          }
          continue;
        }

        IMFMediaBuffer* rawBuffer = nullptr;
        if (FAILED(sample->ConvertToContiguousBuffer(&rawBuffer)) || rawBuffer == nullptr) {
          sample->Release();
          {
            std::lock_guard<std::mutex> guard(state->lock);
            state->stats.detail = "ConvertToContiguousBuffer failed";
          }
          continue;
        }

        BYTE* data = nullptr;
        DWORD length = 0;
        const HRESULT lockHr = rawBuffer->Lock(&data, nullptr, &length);
        if (SUCCEEDED(lockHr) && data != nullptr && length > 0) {
          RawSample raw;
          raw.bytes.assign(data, data + length);
          raw.arrival = monotonicSeconds();
          rawBuffer->Unlock();

          std::lock_guard<std::mutex> guard(state->lock);
          state->seq += 1;
          raw.seq = state->seq;
          state->stats.ok += 1;
          state->stats.consecutiveFail = 0;
          state->stats.lastUpdate = raw.arrival;
          state->stats.lastSize = raw.bytes.size();
          state->stats.lastSeq = raw.seq;
          state->stats.lastHex = hexPreview(raw.bytes.data(), raw.bytes.size());
          state->latest = raw;
          state->hasLatest = true;
          if (historySize > 0) {
            state->queue.push_back(std::move(raw));
            while (state->queue.size() > historySize) state->queue.pop_front();
          }
        } else {
          if (SUCCEEDED(lockHr)) rawBuffer->Unlock();
          std::lock_guard<std::mutex> guard(state->lock);
          state->stats.detail = "sample locked with zero length";
        }
        rawBuffer->Release();
        sample->Release();
      }

      if (state->stop.load()) break;
      retractLiveSource();
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    retractLiveSource();
  });
}
void MfCapture::stop() {
  impl_->stop.store(true);
  if (impl_->thread.joinable()) impl_->thread.join();
  std::lock_guard<std::mutex> guard(impl_->lock);
  impl_->opened = false;
}

// Asks the capture thread to tear the reader down and rebuild it.
//
// WHY A FLAG ALONE IS NOT ENOUGH
// ------------------------------
// ReadSample() is synchronous, and a UVC endpoint that stops emitting frames makes
// it block indefinitely with no error to report.  A flag checked AFTER the call
// therefore never gets a chance to run: measured on this board, depth froze at
// frame 149 while the watchdog fired 18 times and the capture thread never
// returned from a single read.
//
// The only reliable interruption is IMFMediaSource::Shutdown(), which is
// documented as safe to call from any thread and aborts all pending calls on that
// source.  It makes the wedged ReadSample() return an error, the loop sees the
// bump and rebuilds.  The source object is still owned by the capture thread, so
// this method does not Release it - it only makes the pending call fail.
void MfCapture::forceReopen() {
  {
    std::lock_guard<std::mutex> guard(impl_->lock);
    if (impl_->rescueActive) return;  // one rescue at a time
    impl_->rescueActive = true;
    impl_->rescueFramesAtStart = impl_->stats.ok;
    impl_->rescueDeadline = monotonicSeconds() + kRescueGraceS;
  }

  // Documented interruption.  Cheap when it works, harmless when it does not.
  IMFMediaSource* source = nullptr;
  {
    std::lock_guard<std::mutex> guard(impl_->lock);
    source = impl_->liveSource;
    if (source != nullptr) source->AddRef();
  }
  if (source != nullptr) {
    source->Shutdown();
    source->Release();
  }

  // Ask the loop to rebuild its reader WITHOUT retiring it, so a loop that merely
  // got one failed read recovers by itself.
  impl_->reopenRequest.fetch_add(1);
}

// Second half of a rescue.  Returns true when the stream is healthy.
//
// Never blocks: the UI loop calls it every round, and it must not stall rendering.
// Recovery is judged by FRAME ARRIVAL rather than by thread bookkeeping, because
// thread state lies when a read is wedged while the frame counter does not.
bool MfCapture::pollReopen() {
  bool active = false;
  long long framesAtStart = 0;
  double deadline = 0.0;
  {
    std::lock_guard<std::mutex> guard(impl_->lock);
    active = impl_->rescueActive;
    framesAtStart = impl_->rescueFramesAtStart;
    deadline = impl_->rescueDeadline;
  }
  if (!active) return true;

  long long framesNow = 0;
  {
    std::lock_guard<std::mutex> guard(impl_->lock);
    framesNow = impl_->stats.ok;
  }
  if (framesNow > framesAtStart) {
    std::lock_guard<std::mutex> guard(impl_->lock);
    impl_->rescueActive = false;
    return true;
  }
  if (monotonicSeconds() < deadline) return false;  // grace period still running

  // Grace period expired with no new frames: the read is genuinely wedged.
  impl_->generation.fetch_add(1);
  impl_->reopenRequest.fetch_add(1);

  std::thread stale;
  {
    std::lock_guard<std::mutex> guard(impl_->lock);
    if (impl_->thread.joinable()) stale = std::move(impl_->thread);
    impl_->rescueActive = false;
    impl_->stats.reopenCount += 1;
    impl_->stats.detail = "watchdog replaced a wedged reader thread";
  }
  // Detach OUTSIDE the lock: the abandoned thread may be trying to take it.
  if (stale.joinable()) stale.detach();

  std::printf("%s: no frames and the read would not return - abandoning the "
              "wedged reader thread\\n",
              spec_.label.c_str());
  std::fflush(stdout);
  start();
  return false;
}

double MfCapture::secondsSinceLastFrame() const {
  std::lock_guard<std::mutex> guard(impl_->lock);
  if (impl_->stats.lastUpdate <= 0.0) return -1.0;
  return monotonicSeconds() - impl_->stats.lastUpdate;
}

size_t MfCapture::drain(std::vector<RawSample>* out, size_t maxCount) {
  if (out == nullptr) return 0;
  std::lock_guard<std::mutex> guard(impl_->lock);
  const size_t count = std::min(maxCount, impl_->queue.size());
  for (size_t i = 0; i < count; ++i) {
    out->push_back(std::move(impl_->queue.front()));
    impl_->queue.pop_front();
  }
  return count;
}

bool MfCapture::latestAfter(long long lastSeq, RawSample* out) const {
  std::lock_guard<std::mutex> guard(impl_->lock);
  if (!impl_->hasLatest || impl_->latest.seq == lastSeq) return false;
  if (out != nullptr) *out = impl_->latest;
  return true;
}

CaptureStats MfCapture::stats() const {
  std::lock_guard<std::mutex> guard(impl_->lock);
  return impl_->stats;
}

NegotiatedFormat MfCapture::negotiated() const {
  std::lock_guard<std::mutex> guard(impl_->lock);
  return impl_->negotiated;
}

std::string MfCapture::deviceName() const {
  std::lock_guard<std::mutex> guard(impl_->lock);
  return impl_->deviceName;
}

int MfCapture::deviceIndex() const {
  std::lock_guard<std::mutex> guard(impl_->lock);
  return impl_->deviceIndex;
}

std::string MfCapture::probeRead(int count, double timeoutSeconds) {
  std::ostringstream out;

  IMFActivate* fresh = acquireFreshActivate(impl_->symbolicLink);
  ComPtr<IMFActivate> activate;
  if (fresh != nullptr) activate.adopt(fresh);
  IMFSourceReader* rawReader = nullptr;
  IMFMediaSource* rawSource = nullptr;
  if (fresh == nullptr || !openReaderFromActivate(activate.get(), &rawReader, &rawSource)) {
    // Report the exact HRESULT: ActivateObject fails differently for "busy",
    // "denied" and "device gone", and each needs a different fix.
    IMFMediaSource* probeRaw = nullptr;
    const HRESULT activateHr =
        activate
            ? activate->ActivateObject(__uuidof(IMFMediaSource),
                                       reinterpret_cast<void**>(&probeRaw))
            : E_POINTER;
    if (SUCCEEDED(activateHr) && probeRaw != nullptr) {
      probeRaw->Shutdown();
      probeRaw->Release();
      out << "probe: ActivateObject succeeded but no reader could be created\n";
    } else {
      out << "probe: ActivateObject failed hr=0x" << std::hex
          << static_cast<unsigned long>(activateHr) << std::dec << "\n";
      if (activateHr == static_cast<HRESULT>(0x80070005L)) {
        out << "  -> access denied: Windows camera privacy setting, or another app owns it\n";
      } else if (activateHr == static_cast<HRESULT>(0xC00D3704L)) {
        out << "  -> device is in use by another application\n";
      } else if (activateHr == static_cast<HRESULT>(0xC00D36B4L)) {
        out << "  -> device was removed\n";
      }
    }
    return out.str();
  }
  ComPtr<IMFSourceReader> reader;
  ComPtr<IMFMediaSource> source;
  reader.adopt(rawReader);
  source.adopt(rawSource);

  const GUID wanted = subtypeFromName(impl_->subtypeName.c_str());
  ComPtr<IMFMediaType> mediaType;
  if (FAILED(MFCreateMediaType(&mediaType))) return "probe: MFCreateMediaType failed\n";
  mediaType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  mediaType->SetGUID(MF_MT_SUBTYPE, wanted);
  if (spec_.width != 0 && spec_.height != 0) {
    MFSetAttributeSize(mediaType.get(), MF_MT_FRAME_SIZE, spec_.width, spec_.height);
  }
  const HRESULT setHr = reader->SetCurrentMediaType(0, nullptr, mediaType.get());
  out << "probe: SetCurrentMediaType(" << impl_->subtypeName << ") -> hr=0x" << std::hex
      << static_cast<unsigned long>(setHr) << std::dec << "\n";

  const double deadline = monotonicSeconds() + timeoutSeconds;
  int got = 0;
  while (got < count && monotonicSeconds() < deadline) {
    DWORD streamIndex = 0;
    DWORD flags = 0;
    LONGLONG timestamp = 0;
    IMFSample* sample = nullptr;
    const HRESULT hr = reader->ReadSample(0, 0, &streamIndex, &flags, &timestamp, &sample);
    if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
      out << "probe: ReadSample failed hr=0x" << std::hex << static_cast<unsigned long>(hr)
          << " flags=0x" << static_cast<unsigned long>(flags) << std::dec << "\n";
      if (sample != nullptr) sample->Release();
      break;
    }
    if (sample != nullptr) {
      IMFMediaBuffer* buffer = nullptr;
      if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buffer)) && buffer != nullptr) {
        BYTE* data = nullptr;
        DWORD length = 0;
        if (SUCCEEDED(buffer->Lock(&data, nullptr, &length)) && data != nullptr) {
          ++got;
          out << "probe: sample " << got << " size=" << length
              << " head=" << hexPreview(data, length) << "\n";
          buffer->Unlock();
        }
        buffer->Release();
      }
      sample->Release();
    }
  }
  out << "probe: delivered " << got << " sample(s)\n";
  return out.str();
}

}  // namespace da

#else  // !_WIN32

namespace da {

struct MfCapture::Impl {
  CaptureStats stats;
  NegotiatedFormat negotiated;
};

std::vector<DeviceListing> listVideoDevices() { return {}; }

std::string formatDeviceListings(const std::vector<DeviceListing>&) {
  return "device scan: Media Foundation is only available on Windows";
}

std::string subtypeToString(const std::string& guidBytes) { return guidBytes; }

MfCapture::MfCapture(DeviceSpec spec, size_t historySize)
    : spec_(std::move(spec)), historySize_(historySize), impl_(new Impl()) {}
MfCapture::~MfCapture() {}
bool MfCapture::open(std::string* error) {
  if (error) *error = "Media Foundation capture is only implemented on Windows";
  return false;
}
void MfCapture::start() {}
void MfCapture::stop() {}
size_t MfCapture::drain(std::vector<RawSample>*, size_t) { return 0; }
bool MfCapture::latestAfter(long long, RawSample*) const { return false; }
CaptureStats MfCapture::stats() const { return impl_->stats; }
void MfCapture::forceReopen() {}
bool MfCapture::pollReopen() { return true; }
double MfCapture::secondsSinceLastFrame() const { return -1.0; }
NegotiatedFormat MfCapture::negotiated() const { return impl_->negotiated; }
std::string MfCapture::deviceName() const { return std::string(); }
int MfCapture::deviceIndex() const { return -1; }
std::string MfCapture::probeRead(int, double) { return "probe: not supported\n"; }

}  // namespace da

#endif
