/*
 * Copyright 2026 Marek Wesołowski - wesmar
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// wsa-touch: the keymapper's touchscreen. The keymapper in WSA-Next.exe turns keys and the mouse into
// fingers on the game's window and sends them over vsock (port "WSKM", protocol.h); this daemon
// plays them through a uinput multi-touch device (protocol B, ten slots). Android sees an ordinary
// touchscreen with its own input device: InputReader tracks the fingers, computes velocity and
// resamples like for real hardware, and games that ignore events without a device (injected ones
// carry none) take these.
//
// The device lives as long as the daemon, so Android's configuration does not change while a game
// runs. Only the Windows host may connect (peer CID 2); when it goes away every finger is lifted.
// All waits are on file descriptors and on a property's serial, without timeouts.
//
// WSA gives every Windows monitor an Android display of its own. The host names the app in front
// (kOpTarget) and the daemon publishes it in sys.wsa.touch.package; WSA-Next's service in
// system_server ties the touchscreen's input port to the display of that app's task.
//
// The relative mouse (#140): while the host asks for it (kOpMouseDevice, the user's setting) a
// second uinput device is a mouse. An app that asks for pointer capture gets the grant from
// InputDispatcher, and system_server sets sys.wsa.mouse.capture (frameworks/base 0019); the daemon
// tells the host (kOpCapture), which then keeps the Windows cursor in the window and sends the
// mouse's movement and buttons (kOpMouse). Android hands them to the app as captured pointer
// events; nothing moves its own pointer, as the host sends nothing without capture.
#define LOG_TAG "wsa-touch"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>  // before linux/vm_sockets.h, which needs struct sockaddr
#include <sys/system_properties.h>
#include <unistd.h>

#include <linux/input.h>
#include <linux/uinput.h>
#include <linux/vm_sockets.h>

#include <array>
#include <initializer_list>
#include <string>
#include <thread>
#include <vector>

#include "log/log.h"
#include "protocol.h"

namespace wsa::touch {
namespace {

// Its input device configuration: /system_ext/usr/idc/wsa-next-touch.idc.
constexpr char kDeviceName[] = "wsa-next-touch";
constexpr char kDevicePhys[] = "wsa-next/touch0";  // the input port a display can be tied to
constexpr uint16_t kVendor = 0x5753;               // 'W','S'
constexpr uint16_t kProduct = 0x4B4D;              // 'K','M'

constexpr char kMouseName[] = "wsa-next-mouse";
constexpr char kMousePhys[] = "wsa-next/mouse0";
constexpr uint16_t kMouseProduct = 0x4D53;  // 'M','S'

// The app in front on Windows, for system_server (org.wsanext.server.TouchDisplay).
constexpr char kTargetProperty[] = "sys.wsa.touch.package";
// An app has pointer capture: set by system_server (frameworks/base 0019).
constexpr char kCaptureProperty[] = "sys.wsa.mouse.capture";

void AddEvent(std::vector<input_event>& events, uint16_t type, uint16_t code, int32_t value) {
  input_event e{};
  e.type = type;
  e.code = code;
  e.value = value;
  events.push_back(e);
}

// One input frame at once, so that the kernel stamps its events with one time.
bool WriteEvents(int fd, const std::vector<input_event>& events) {
  const size_t size = events.size() * sizeof(input_event);
  const ssize_t n = TEMP_FAILURE_RETRY(write(fd, events.data(), size));
  if (n == static_cast<ssize_t>(size)) return true;
  ALOGE("Cannot write %zu input events: %s", events.size(), n < 0 ? strerror(errno) : "short write");
  return false;
}

class Touchscreen {
 public:
  ~Touchscreen() {
    if (fd_ < 0) return;
    ioctl(fd_, UI_DEV_DESTROY);
    close(fd_);
  }

  bool Create() {
    fd_ = open("/dev/uinput", O_WRONLY | O_CLOEXEC);
    if (fd_ < 0) {
      ALOGE("Cannot open /dev/uinput: %s", strerror(errno));
      return false;
    }
    uinput_setup setup{};
    setup.id.bustype = BUS_VIRTUAL;
    setup.id.vendor = kVendor;
    setup.id.product = kProduct;
    setup.id.version = kVersion;
    strlcpy(setup.name, kDeviceName, sizeof setup.name);
    const bool ok = Set(UI_SET_EVBIT, EV_SYN) && Set(UI_SET_EVBIT, EV_KEY) && Set(UI_SET_EVBIT, EV_ABS) &&
                    Set(UI_SET_KEYBIT, BTN_TOUCH) && Set(UI_SET_PROPBIT, INPUT_PROP_DIRECT) &&
                    Axis(ABS_MT_SLOT, kSlots - 1) && Axis(ABS_MT_TRACKING_ID, 0xFFFF) &&
                    Axis(ABS_MT_POSITION_X, kMaxCoordinate) && Axis(ABS_MT_POSITION_Y, kMaxCoordinate) &&
                    Axis(ABS_X, kMaxCoordinate) && Axis(ABS_Y, kMaxCoordinate) &&
                    ioctl(fd_, UI_DEV_SETUP, &setup) == 0 && ioctl(fd_, UI_SET_PHYS, kDevicePhys) == 0 &&
                    ioctl(fd_, UI_DEV_CREATE) == 0;
    if (!ok) {
      ALOGE("Cannot create the touchscreen: %s", strerror(errno));
      close(fd_);
      fd_ = -1;
      return false;
    }
    trackingIds_.fill(-1);
    ALOGI("touchscreen %s (%s) created, %u fingers", kDeviceName, kDevicePhys, kSlots);
    return true;
  }

  // One input frame: every contact, then a single SYN_REPORT.
  bool Apply(const Contact* contacts, size_t count) {
    std::vector<input_event> events;
    events.reserve(count * 5 + 4);
    const bool wasTouching = Touching();
    for (size_t i = 0; i < count; ++i) {
      const Contact& c = contacts[i];
      if (c.slot >= kSlots) continue;
      int32_t& id = trackingIds_[c.slot];
      if (c.flags & kDown) {
        AddEvent(events, EV_ABS, ABS_MT_SLOT, c.slot);
        if (id < 0) {
          id = nextTrackingId_;
          nextTrackingId_ = (nextTrackingId_ + 1) & 0xFFFF;
          AddEvent(events, EV_ABS, ABS_MT_TRACKING_ID, id);
        }
        AddEvent(events, EV_ABS, ABS_MT_POSITION_X, c.x);
        AddEvent(events, EV_ABS, ABS_MT_POSITION_Y, c.y);
        x_[c.slot] = c.x;
        y_[c.slot] = c.y;
      } else if (id >= 0) {
        AddEvent(events, EV_ABS, ABS_MT_SLOT, c.slot);
        AddEvent(events, EV_ABS, ABS_MT_TRACKING_ID, -1);
        id = -1;
      }
    }
    if (events.empty()) return true;
    const bool touching = Touching();
    if (touching != wasTouching) AddEvent(events, EV_KEY, BTN_TOUCH, touching ? 1 : 0);
    // Single-touch axes for readers that look only at them: the first finger that is down.
    for (uint8_t slot = 0; touching && slot < kSlots; ++slot) {
      if (trackingIds_[slot] < 0) continue;
      AddEvent(events, EV_ABS, ABS_X, x_[slot]);
      AddEvent(events, EV_ABS, ABS_Y, y_[slot]);
      break;
    }
    AddEvent(events, EV_SYN, SYN_REPORT, 0);
    return WriteEvents(fd_, events);
  }

  // Lifts every finger that is down (a host that went away, or kOpRelease).
  void ReleaseAll() {
    std::array<Contact, kSlots> up{};
    size_t count = 0;
    for (uint8_t slot = 0; slot < kSlots; ++slot) {
      if (trackingIds_[slot] >= 0) up[count++].slot = slot;
    }
    if (count) Apply(up.data(), count);
  }

 private:
  bool Set(unsigned long request, int value) { return ioctl(fd_, request, value) == 0; }

  bool Axis(uint16_t code, int32_t maximum) {
    uinput_abs_setup axis{};
    axis.code = code;
    axis.absinfo.minimum = 0;
    axis.absinfo.maximum = maximum;
    return ioctl(fd_, UI_ABS_SETUP, &axis) == 0;
  }

  bool Touching() const {
    for (const int32_t id : trackingIds_) {
      if (id >= 0) return true;
    }
    return false;
  }

  int fd_ = -1;
  std::array<int32_t, kSlots> trackingIds_{};
  std::array<uint16_t, kSlots> x_{};
  std::array<uint16_t, kSlots> y_{};
  int32_t nextTrackingId_ = 0;
};

// The relative mouse: Android's CursorInputMapper reads it as a mouse, and while an app has pointer
// capture as SOURCE_MOUSE_RELATIVE for that app's window.
class Mouse {
 public:
  ~Mouse() { Destroy(); }

  bool Exists() const { return fd_ >= 0; }

  bool Create() {
    if (fd_ >= 0) return true;
    fd_ = open("/dev/uinput", O_WRONLY | O_CLOEXEC);
    if (fd_ < 0) {
      ALOGE("Cannot open /dev/uinput: %s", strerror(errno));
      return false;
    }
    uinput_setup setup{};
    setup.id.bustype = BUS_VIRTUAL;
    setup.id.vendor = kVendor;
    setup.id.product = kMouseProduct;
    setup.id.version = kVersion;
    strlcpy(setup.name, kMouseName, sizeof setup.name);
    bool ok = Set(UI_SET_EVBIT, EV_SYN) && Set(UI_SET_EVBIT, EV_KEY) && Set(UI_SET_EVBIT, EV_REL) &&
              Set(UI_SET_PROPBIT, INPUT_PROP_POINTER);
    for (const int code : {REL_X, REL_Y, REL_WHEEL, REL_HWHEEL}) ok = ok && Set(UI_SET_RELBIT, code);
    for (const int code : kButtons) ok = ok && Set(UI_SET_KEYBIT, code);
    ok = ok && ioctl(fd_, UI_DEV_SETUP, &setup) == 0 && ioctl(fd_, UI_SET_PHYS, kMousePhys) == 0 &&
         ioctl(fd_, UI_DEV_CREATE) == 0;
    if (!ok) {
      ALOGE("Cannot create the mouse: %s", strerror(errno));
      close(fd_);
      fd_ = -1;
      return false;
    }
    buttons_ = 0;
    ALOGI("mouse %s (%s) created", kMouseName, kMousePhys);
    return true;
  }

  void Destroy() {
    if (fd_ < 0) return;
    ioctl(fd_, UI_DEV_DESTROY);
    close(fd_);
    fd_ = -1;
    ALOGI("mouse %s removed", kMouseName);
  }

  // One frame: the movement, the wheels and the buttons that changed, then a SYN_REPORT.
  bool Apply(const MouseReport& report) {
    if (fd_ < 0) return true;
    std::vector<input_event> events;
    if (report.dx) AddEvent(events, EV_REL, REL_X, report.dx);
    if (report.dy) AddEvent(events, EV_REL, REL_Y, report.dy);
    if (report.wheel) AddEvent(events, EV_REL, REL_WHEEL, report.wheel);
    if (report.hwheel) AddEvent(events, EV_REL, REL_HWHEEL, report.hwheel);
    for (size_t i = 0; i < kButtons.size(); ++i) {
      const uint8_t bit = static_cast<uint8_t>(1u << i);
      if ((report.buttons ^ buttons_) & bit) AddEvent(events, EV_KEY, kButtons[i], (report.buttons & bit) ? 1 : 0);
    }
    buttons_ = report.buttons & kAllButtons;
    if (events.empty()) return true;
    AddEvent(events, EV_SYN, SYN_REPORT, 0);
    return WriteEvents(fd_, events);
  }

  // Lets go of every button (a host that went away).
  void ReleaseButtons() {
    if (buttons_) Apply(MouseReport{});
  }

 private:
  // In the order of the bits kMouseLeft..kMouseForward.
  static constexpr std::array<int, 5> kButtons = {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA};
  static constexpr uint8_t kAllButtons = kMouseLeft | kMouseRight | kMouseMiddle | kMouseBack | kMouseForward;

  bool Set(unsigned long request, int value) { return ioctl(fd_, request, value) == 0; }

  int fd_ = -1;
  uint8_t buttons_ = 0;
};

bool SendAll(int fd, const void* data, size_t size) {
  const auto* p = static_cast<const uint8_t*>(data);
  while (size) {
    const ssize_t n = TEMP_FAILURE_RETRY(send(fd, p, size, MSG_NOSIGNAL));
    if (n <= 0) return false;
    p += n;
    size -= static_cast<size_t>(n);
  }
  return true;
}

bool RecvAll(int fd, void* data, size_t size) {
  auto* p = static_cast<uint8_t*>(data);
  while (size) {
    const ssize_t n = TEMP_FAILURE_RETRY(recv(fd, p, size, 0));
    if (n <= 0) return false;
    p += n;
    size -= static_cast<size_t>(n);
  }
  return true;
}

// A package name as Android allows it: letters, digits, '_' and '.'.
bool IsPackageName(const uint8_t* name, size_t size) {
  if (size == 0 || size > kMaxPackage) return false;
  for (size_t i = 0; i < size; ++i) {
    const uint8_t c = name[i];
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.';
    if (!ok) return false;
  }
  return true;
}

// Publishes the app in front; system_server waits for the property to change.
void SetTarget(const uint8_t* name, size_t size) {
  if (!IsPackageName(name, size)) {
    ALOGW("Bad package name from the host (%zu bytes), ignored", size);
    return;
  }
  const std::string package(reinterpret_cast<const char*>(name), size);
  if (__system_property_set(kTargetProperty, package.c_str()) != 0) {
    ALOGE("Cannot set %s to %s", kTargetProperty, package.c_str());
    return;
  }
  ALOGI("%s in front", package.c_str());
}

// Whether an app has pointer capture now (the property; absent means no).
bool Captured() {
  const prop_info* info = __system_property_find(kCaptureProperty);
  if (!info) return false;
  bool captured = false;
  __system_property_read_callback(
      info, [](void* cookie, const char*, const char* value, uint32_t) { *static_cast<bool*>(cookie) = strcmp(value, "1") == 0; },
      &captured);
  return captured;
}

// A byte on `wake` at each change of the pointer capture property, from a thread of its own. Before
// system_server first sets it, any property's change is a reason to look again for it.
void WatchCapture(int wake) {
  const prop_info* info = nullptr;
  uint32_t serial = 0;
  for (;;) {
    if (!info) info = __system_property_find(kCaptureProperty);
    if (!info) {
      const uint32_t area = __system_property_area_serial();
      uint32_t changed = 0;
      (void)__system_property_wait(nullptr, area, &changed, nullptr);
      continue;
    }
    uint32_t next = 0;
    if (!__system_property_wait(info, serial, &next, nullptr)) continue;
    serial = next;
    const uint8_t byte = 1;
    if (TEMP_FAILURE_RETRY(write(wake, &byte, 1)) != 1) ALOGE("Cannot wake the main loop: %s", strerror(errno));
  }
}

// The connected host and what it was told.
struct Host {
  int fd = -1;
  uint32_t version = 0;      // its protocol, from its hello
  int sentCapture = -1;      // the pointer capture state it knows, -1 none yet
};

// Tells a host of version 3 and later whether an app has pointer capture, when that changed.
bool SendCapture(Host& host) {
  if (host.fd < 0 || host.version < 3) return true;
  const int captured = Captured() ? 1 : 0;
  if (captured == host.sentCapture) return true;
  Frame frame;
  frame.op = kOpCapture;
  frame.length = 1;
  const uint8_t value = static_cast<uint8_t>(captured);
  if (!SendAll(host.fd, &frame, sizeof frame) || !SendAll(host.fd, &value, 1)) return false;
  host.sentCapture = captured;
  ALOGI("pointer capture %s", captured ? "on" : "off");
  return true;
}

// One message from the host. False ends the connection.
bool Serve(Host& host, Touchscreen& screen, Mouse& mouse) {
  Frame frame;
  if (!RecvAll(host.fd, &frame, sizeof frame)) return false;
  if (frame.magic != kMagic || frame.length > kMaxPayload) {
    ALOGW("Bad frame from the host (op %u, %u bytes)", frame.op, frame.length);
    return false;
  }
  std::array<uint8_t, kMaxPayload> payload{};
  if (frame.length && !RecvAll(host.fd, payload.data(), frame.length)) return false;
  switch (frame.op) {
    case kOpHello: {
      uint32_t version = 0;
      if (frame.length >= sizeof version) memcpy(&version, payload.data(), sizeof version);
      ALOGI("host speaks protocol %u", version);
      host.version = version;
      host.sentCapture = -1;
      Frame answer;
      answer.op = kOpHello;
      answer.length = sizeof(HelloAnswer);
      const HelloAnswer hello;
      return SendAll(host.fd, &answer, sizeof answer) && SendAll(host.fd, &hello, sizeof hello) && SendCapture(host);
    }
    case kOpContacts: {
      if (frame.count > kSlots || frame.length != frame.count * sizeof(Contact)) {
        ALOGW("Bad contacts from the host (%u, %u bytes)", frame.count, frame.length);
        return false;
      }
      std::array<Contact, kSlots> contacts{};
      memcpy(contacts.data(), payload.data(), frame.length);
      screen.Apply(contacts.data(), frame.count);
      return true;
    }
    case kOpRelease:
      screen.ReleaseAll();
      return true;
    case kOpTarget:
      SetTarget(payload.data(), frame.length);
      return true;
    case kOpMouseDevice:
      if (frame.length >= 1 && payload[0]) {
        mouse.Create();
      } else {
        mouse.Destroy();
      }
      return true;
    case kOpMouse: {
      if (frame.length != sizeof(MouseReport)) {
        ALOGW("Bad mouse frame from the host (%u bytes)", frame.length);
        return false;
      }
      MouseReport report;
      memcpy(&report, payload.data(), sizeof report);
      mouse.Apply(report);
      return true;
    }
    default:
      ALOGW("Unknown op %u from the host, ignored", frame.op);
      return true;
  }
}

int Run() {
  Touchscreen screen;
  if (!screen.Create()) return 1;
  Mouse mouse;

  int wake[2];
  if (pipe2(wake, O_CLOEXEC) != 0) {
    ALOGE("Cannot make a pipe: %s", strerror(errno));
    return 1;
  }
  std::thread(WatchCapture, wake[1]).detach();

  const int listener = socket(AF_VSOCK, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_vm addr{};
  addr.svm_family = AF_VSOCK;
  addr.svm_cid = VMADDR_CID_ANY;
  addr.svm_port = kPort;
  if (listener < 0 || bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || listen(listener, 1) != 0) {
    ALOGE("Cannot listen on vsock port 0x%x: %s", kPort, strerror(errno));
    return 1;
  }
  ALOGI("ready");

  Host host;
  const auto drop = [&] {
    close(host.fd);
    host = Host{};
    screen.ReleaseAll();
    mouse.ReleaseButtons();
    mouse.Destroy();  // a mouse only while a host drives it
  };
  for (;;) {
    pollfd fds[3] = {{listener, POLLIN, 0}, {wake[0], POLLIN, 0}, {host.fd, POLLIN, 0}};
    if (TEMP_FAILURE_RETRY(poll(fds, host.fd >= 0 ? 3 : 2, -1)) < 0) continue;
    if (fds[0].revents & POLLIN) {
      sockaddr_vm peer{};
      socklen_t size = sizeof peer;
      const int fd = accept4(listener, reinterpret_cast<sockaddr*>(&peer), &size, SOCK_CLOEXEC);
      if (fd >= 0 && peer.svm_cid != VMADDR_CID_HOST) {
        ALOGW("Connection from CID %u refused", peer.svm_cid);
        close(fd);
      } else if (fd >= 0) {
        if (host.fd >= 0) drop();  // a restarted host: the new connection wins
        host.fd = fd;
        ALOGI("host connected");
        continue;  // fds[2] belonged to the previous host
      }
    }
    if (fds[1].revents & POLLIN) {
      uint8_t drained[16];
      const ssize_t n = TEMP_FAILURE_RETRY(read(wake[0], drained, sizeof drained));
      (void)n;  // the bytes only wake the loop; the property says what changed
      if (!SendCapture(host)) {
        drop();
        ALOGI("host disconnected");
        continue;
      }
    }
    if (host.fd >= 0 && fds[2].revents && !Serve(host, screen, mouse)) {
      drop();
      ALOGI("host disconnected");
    }
  }
}

}  // namespace
}  // namespace wsa::touch

int main() { return wsa::touch::Run(); }
