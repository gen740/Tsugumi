// Devices of this machine a person can bind to a project's device names:
// serial ports and, on Linux, USB devices read from sysfs.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tsugumi::devices {

// A serial port: the path a person binds and what it resolves to.
struct SerialPort {
  std::string path;
  std::string label;
};

// Linux: /dev/serial/by-id/* (names that stay with the adapter), then
// /dev/ttyUSB* and /dev/ttyACM*. macOS: /dev/cu.*.
auto serial_ports(const std::filesystem::path& dev = "/dev")
    -> std::vector<SerialPort>;

// vvvv:pppp or vvvv:pppp:serial; the ids are four lowercase hexadecimal
// digits.
struct UsbSelector {
  uint16_t vendor = 0;
  uint16_t product = 0;
  std::optional<std::string> serial;
  auto text() const -> std::string;
};
auto parse_usb_selector(std::string_view text) -> std::optional<UsbSelector>;

// One USB device as sysfs describes it (/sys/bus/usb/devices/<name>).
struct UsbDevice {
  std::string name;                // 1-2.3
  std::filesystem::path syspath;   // its canonical directory under /sys
  unsigned bus = 0, address = 0;   // busnum, devnum
  uint16_t vendor = 0, product = 0;
  std::string serial, manufacturer, product_name;
  // /dev/bus/usb/BBB/DDD
  auto node() const -> std::string;
  auto selector() const -> UsbSelector;
  auto label() const -> std::string;
};

// The USB devices under <sys>/bus/usb/devices, without interfaces.
auto usb_devices(const std::filesystem::path& sys = "/sys")
    -> std::vector<UsbDevice>;
// The devices the selector matches: all with its ids, and its serial number
// when the selector names one.
auto usb_matches(const UsbSelector& selector,
                 const std::filesystem::path& sys = "/sys")
    -> std::vector<UsbDevice>;

}  // namespace tsugumi::devices
