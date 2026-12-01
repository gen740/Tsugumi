#include "tsugumi/util/devices.hh"

#include <sys/stat.h>

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <set>

namespace tsugumi::devices {
namespace stdfs = std::filesystem;

namespace {
auto read_attribute(const stdfs::path& path) -> std::string {
  std::ifstream in(path);
  std::string line;
  std::getline(in, line);
  while (!line.empty() && (line.back() == '\n' || line.back() == ' '))
    line.pop_back();
  return line;
}

template <class T>
auto parse_number(std::string_view text, int base) -> std::optional<T> {
  T value{};
  const auto [end, error] =
      std::from_chars(text.data(), text.data() + text.size(), value, base);
  if (error != std::errc{} || end != text.data() + text.size())
    return std::nullopt;
  return value;
}

auto hex4(uint16_t value) -> std::string {
  char text[5];
  std::snprintf(text, sizeof text, "%04x", value);
  return text;
}

auto is_character_device(const stdfs::path& path) -> bool {
  struct stat info{};
  return ::stat(path.c_str(), &info) == 0 && S_ISCHR(info.st_mode);
}
}  // namespace

auto serial_ports(const stdfs::path& dev) -> std::vector<SerialPort> {
  std::vector<SerialPort> out;
  std::set<std::string> seen;
  std::error_code ec;
  const auto add = [&](const stdfs::path& path) {
    if (!is_character_device(path)) return;
    auto target = stdfs::canonical(path, ec);
    const auto label = ec || target == path ? std::string() : target.string();
    if (seen.insert(path.string()).second)
      out.push_back({path.string(), label});
  };
  const auto sorted = [&](const stdfs::path& folder) {
    std::vector<stdfs::path> entries;
    for (const auto& entry : stdfs::directory_iterator(folder, ec))
      entries.push_back(entry.path());
    std::ranges::sort(entries);
    return entries;
  };
#ifdef __APPLE__
  for (const auto& path : sorted(dev))
    if (path.filename().string().starts_with("cu.")) add(path);
#else
  for (const auto& path : sorted(dev / "serial" / "by-id")) add(path);
  for (const auto& path : sorted(dev)) {
    const auto name = path.filename().string();
    if (name.starts_with("ttyUSB") || name.starts_with("ttyACM")) add(path);
  }
#endif
  return out;
}

auto UsbSelector::text() const -> std::string {
  auto out = hex4(vendor) + ":" + hex4(product);
  if (serial) out += ":" + *serial;
  return out;
}

auto parse_usb_selector(std::string_view text) -> std::optional<UsbSelector> {
  const auto id = [](std::string_view part) -> std::optional<uint16_t> {
    if (part.size() != 4 || !std::ranges::all_of(part, [](char c) {
          return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        }))
      return std::nullopt;
    return parse_number<uint16_t>(part, 16);
  };
  if (text.size() < 9 || text[4] != ':') return std::nullopt;
  const auto vendor = id(text.substr(0, 4));
  const auto product = id(text.substr(5, 4));
  if (!vendor || !product) return std::nullopt;
  UsbSelector selector{*vendor, *product, std::nullopt};
  if (text.size() == 9) return selector;
  if (text[9] != ':' || text.size() == 10) return std::nullopt;
  const auto serial = text.substr(10);
  // What sysfs prints: visible ASCII without the separator.
  if (!std::ranges::all_of(serial, [](char c) { return c > ' ' && c < 127; }))
    return std::nullopt;
  selector.serial = std::string(serial);
  return selector;
}

auto UsbDevice::node() const -> std::string {
  char text[32];
  std::snprintf(text, sizeof text, "/dev/bus/usb/%03u/%03u", bus, address);
  return text;
}

auto UsbDevice::selector() const -> UsbSelector {
  return {vendor, product,
          serial.empty() ? std::nullopt : std::optional(serial)};
}

auto UsbDevice::label() const -> std::string {
  std::string out = manufacturer;
  if (!product_name.empty()) out += (out.empty() ? "" : " ") + product_name;
  return out;
}

auto usb_devices(const stdfs::path& sys) -> std::vector<UsbDevice> {
  std::vector<UsbDevice> out;
  std::error_code ec;
  for (const auto& entry :
       stdfs::directory_iterator(sys / "bus" / "usb" / "devices", ec)) {
    const auto name = entry.path().filename().string();
    // Interfaces (1-2:1.0) and root hubs (usb1) are not devices to bind.
    if (name.contains(':') || name.starts_with("usb")) continue;
    const auto dir = entry.path();
    const auto vendor = parse_number<uint16_t>(read_attribute(dir / "idVendor"), 16);
    const auto product =
        parse_number<uint16_t>(read_attribute(dir / "idProduct"), 16);
    const auto bus = parse_number<unsigned>(read_attribute(dir / "busnum"), 10);
    const auto address =
        parse_number<unsigned>(read_attribute(dir / "devnum"), 10);
    if (!vendor || !product || !bus || !address) continue;
    std::error_code canonical;
    auto syspath = stdfs::canonical(dir, canonical);
    if (canonical) continue;
    out.push_back({name, std::move(syspath), *bus, *address, *vendor, *product,
                   read_attribute(dir / "serial"),
                   read_attribute(dir / "manufacturer"),
                   read_attribute(dir / "product")});
  }
  std::ranges::sort(out, {}, [](const UsbDevice& device) {
    return std::pair(device.bus, device.address);
  });
  return out;
}

auto usb_matches(const UsbSelector& selector, const stdfs::path& sys)
    -> std::vector<UsbDevice> {
  auto all = usb_devices(sys);
  std::erase_if(all, [&](const UsbDevice& device) {
    return device.vendor != selector.vendor ||
           device.product != selector.product ||
           (selector.serial && device.serial != *selector.serial);
  });
  return all;
}

}  // namespace tsugumi::devices
