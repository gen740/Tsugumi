// Device grants without hardware: USB devices read from a sysfs tree made
// here, and the sandbox each platform builds for a granted node.
#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>

#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/devices.hh"
#include "worker_sandbox.hh"

namespace tsugumi {
namespace {
namespace stdfs = std::filesystem;

class FakeSysfs : public ::testing::Test {
 protected:
  stdfs::path root =
      stdfs::temp_directory_path() / ("device-grant-" + crypto::uuid4());
  auto TearDown() -> void override { stdfs::remove_all(root); }

  // A device directory under devices/ and its link in bus/usb/devices/.
  auto Device(const std::string& name, const std::string& vendor,
              const std::string& product, unsigned bus, unsigned address,
              const std::string& serial = "") -> stdfs::path {
    const auto dir = root / "devices/pci0000:00/0000:00:14.0/usb1" / name;
    stdfs::create_directories(dir / (name + ":1.0"));
    const auto put = [&](const char* file, const std::string& value) {
      std::ofstream(dir / file) << value << '\n';
    };
    put("idVendor", vendor);
    put("idProduct", product);
    put("busnum", std::to_string(bus));
    put("devnum", std::to_string(address));
    put("manufacturer", "Digilent");
    put("product", "Digilent USB Device");
    if (!serial.empty()) put("serial", serial);
    stdfs::create_directories(root / "bus/usb/devices");
    stdfs::create_directory_symlink(dir, root / "bus/usb/devices" / name);
    stdfs::create_directory_symlink(
        dir / (name + ":1.0"), root / "bus/usb/devices" / (name + ":1.0"));
    return stdfs::canonical(dir);
  }
};

TEST(UsbSelector, IsVendorProductAndAnOptionalSerial) {
  const auto plain = devices::parse_usb_selector("0403:6010");
  ASSERT_TRUE(plain);
  EXPECT_EQ(plain->vendor, 0x0403);
  EXPECT_EQ(plain->product, 0x6010);
  EXPECT_FALSE(plain->serial);
  EXPECT_EQ(plain->text(), "0403:6010");
  const auto serial = devices::parse_usb_selector("0403:6010:210251A08870");
  ASSERT_TRUE(serial);
  EXPECT_EQ(serial->serial, "210251A08870");
  EXPECT_EQ(serial->text(), "0403:6010:210251A08870");
  for (const auto* invalid : {"", "0403", "403:6010", "0403-6010", "0403:601",
                              "0403:60100", "0403:6010:", "ABCD:6010",
                              "0403:6010:two words"})
    EXPECT_FALSE(devices::parse_usb_selector(invalid)) << invalid;
}

TEST_F(FakeSysfs, ResolvesASelectorToTheNodeOfEachMatchingDevice) {
  const auto first = Device("1-2", "0403", "6010", 1, 5, "210251A08870");
  Device("1-3", "0403", "6010", 1, 7, "210251B11111");
  Device("1-4", "1a86", "7523", 1, 9);
  std::ofstream(root / "bus/usb/devices/usb1");  // a root hub, not listed
  const auto all = devices::usb_devices(root);
  ASSERT_EQ(all.size(), 3u);
  EXPECT_EQ(all[0].node(), "/dev/bus/usb/001/005");
  EXPECT_EQ(all[0].syspath, first);
  EXPECT_EQ(all[0].name, "1-2");
  EXPECT_EQ(all[0].label(), "Digilent Digilent USB Device");
  EXPECT_EQ(all[2].selector().text(), "1a86:7523");
  EXPECT_EQ(devices::usb_matches(*devices::parse_usb_selector("0403:6010"), root)
                .size(),
            2u);
  const auto exact = devices::usb_matches(
      *devices::parse_usb_selector("0403:6010:210251A08870"), root);
  ASSERT_EQ(exact.size(), 1u);
  EXPECT_EQ(exact[0].node(), "/dev/bus/usb/001/005");
  EXPECT_TRUE(
      devices::usb_matches(*devices::parse_usb_selector("0403:6014"), root)
          .empty());
}

auto spawn_with(std::vector<WorkerSpawn::Device> devices) -> WorkerSpawn {
  WorkerSpawn spawn;
  spawn.worker_binary = "/opt/tsugumi/tsugumi-worker";
  spawn.package = "/nix/store/00000000000000000000000000000000-card";
  spawn.devices = std::move(devices);
  return spawn;
}

TEST(DeviceSandbox, NeedsFilesystemIsolation) {
  auto spawn = spawn_with({{"console", "/dev/ttyUSB0", "/dev/tsugumi/console", "", ""}});
  spawn.sandbox.filesystem = false;
  spawn.sandbox.identity = false;
  spawn.network = true;
  EXPECT_THROW(card_launch(spawn, "/tmp/scratch", {}, ""), Failed);
}

#ifdef __APPLE__
TEST(DeviceSandbox, SeatbeltAllowsExactlyTheBoundNode) {
  const auto node = std::string(R"((literal "/dev/cu.tsugumi-test"))");
  const auto spawn =
      spawn_with({{"console", "/dev/cu.tsugumi-test", "/dev/tsugumi/console", "", ""}});
  const auto profile = seatbelt_profile(spawn, "/private/tmp/scratch", {});
  for (const auto* operation : {"file-read*", "file-write*", "file-ioctl"}) {
    const auto start = profile.find("(allow " + std::string(operation) + " ");
    ASSERT_NE(start, profile.npos) << operation;
    const auto line = profile.substr(start, profile.find('\n', start) - start);
    EXPECT_NE(line.find(node), line.npos) << line;
  }
  // The node by its literal path, never a folder of devices.
  EXPECT_EQ(profile.find(R"((subpath "/dev"))"), profile.npos) << profile;
  EXPECT_EQ(seatbelt_profile(spawn_with({}), "/private/tmp/scratch", {})
                .find(node),
            std::string::npos);
}
#else
TEST(DeviceSandbox, BubblewrapBindsOnlyTheResolvedNodes) {
  if (!worker_has_bwrap()) GTEST_SKIP() << "no bubblewrap";
  const auto spawn = spawn_with(
      {{"console", "/dev/ttyUSB0", "/dev/tsugumi/console", "", ""},
       {"jtag", "/dev/bus/usb/001/005", "/dev/bus/usb/001/005",
        "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-2",
        "/sys/bus/usb/devices/1-2"}});
  const auto launch = card_launch(spawn, "/tmp/scratch", {}, "");
  const auto& argv = launch.spec.argv;
  const auto has = [&](std::vector<std::string> sequence) {
    return std::ranges::search(argv, sequence).begin() != argv.end();
  };
  EXPECT_TRUE(has({"--dev", "/dev"}));
  EXPECT_TRUE(has({"--dev-bind", "/dev/ttyUSB0", "/dev/tsugumi/console"}));
  EXPECT_TRUE(has({"--dev-bind", "/dev/bus/usb/001/005", "/dev/bus/usb/001/005"}));
  EXPECT_TRUE(has({"--ro-bind", "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-2",
                   "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-2"}));
  EXPECT_TRUE(has({"--symlink", "/sys/devices/pci0000:00/0000:00:14.0/usb1/1-2",
                   "/sys/bus/usb/devices/1-2"}));
  EXPECT_EQ(std::ranges::count(argv, "--dev-bind"), 2);
  // Nothing else of the host's /dev or /sys.
  EXPECT_FALSE(has({"--dev-bind", "/dev", "/dev"}));
  EXPECT_EQ(std::ranges::count(argv, "/sys"), 0);
  const auto& env = launch.spec.env;
  EXPECT_TRUE(std::ranges::contains(env, "TSUGUMI_DEVICE_CONSOLE=/dev/tsugumi/console"));
  EXPECT_TRUE(std::ranges::contains(env, "TSUGUMI_DEVICE_JTAG=/dev/bus/usb/001/005"));
}
#endif

}  // namespace
}  // namespace tsugumi
