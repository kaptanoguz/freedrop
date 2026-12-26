// SPDX-License-Identifier: GPL-2.0-only
#include "proxy.h"
#include "vfio_ctx.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/pci_regs.h>
#include <linux/vfio.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {

std::atomic<int> g_container_fd{-1};

struct VfioState {
  int container_fd = -1;
  int group_fd = -1;
  int device_fd = -1;
  volatile uint8_t *bar0 = nullptr;
  uint64_t bar0_offset = 0;
  uint64_t bar0_size = 0;
  uint64_t cfg_offset = 0;
  std::vector<RegOp> close_ops;
};

bool read_sysfs_hex(const std::string &path, uint32_t &out) {
  int fd = ::open(path.c_str(), O_RDONLY);
  if (fd < 0) return false;
  char buf[64]{};
  ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
  ::close(fd);
  if (n <= 0) return false;
  char *end = nullptr;
  unsigned long v = std::strtoul(buf, &end, 16);
  if (end == buf) return false;
  out = static_cast<uint32_t>(v);
  return true;
}

bool read_iommu_group(const std::string &bdf, std::string &group_out) {
  char link[512]{};
  std::string p = "/sys/bus/pci/devices/" + bdf + "/iommu_group";
  ssize_t n = ::readlink(p.c_str(), link, sizeof(link) - 1);
  if (n <= 0) return false;
  std::string s(link, static_cast<size_t>(n));
  auto slash = s.rfind('/');
  group_out = (slash == std::string::npos) ? s : s.substr(slash + 1);
  return !group_out.empty();
}

bool find_pci_candidate(uint16_t expect_vendor, uint16_t expect_device,
                        const std::string &expect_instance_id,
                        std::string &bdf_out, std::string &error) {
  DIR *d = ::opendir("/sys/bus/pci/devices");
  if (!d) {
    error = "cannot open /sys/bus/pci/devices";
    return false;
  }
  std::vector<ProxyCandidate> cands;
  struct dirent *ent;
  while ((ent = ::readdir(d)) != nullptr) {
    if (ent->d_name[0] == '.') continue;
    std::string bdf = ent->d_name;
    uint32_t v = 0, dev = 0, sv = 0, sd = 0;
    if (!read_sysfs_hex("/sys/bus/pci/devices/" + bdf + "/vendor", v)) continue;
    if (!read_sysfs_hex("/sys/bus/pci/devices/" + bdf + "/device", dev)) continue;
    read_sysfs_hex("/sys/bus/pci/devices/" + bdf + "/subsystem_vendor", sv);
    read_sysfs_hex("/sys/bus/pci/devices/" + bdf + "/subsystem_device", sd);
    /* Only consider devices currently bound to vfio-pci when no explicit BDF given. */
    if (expect_instance_id.empty()) {
      char drv[512]{};
      std::string dp = "/sys/bus/pci/devices/" + bdf + "/driver";
      ssize_t dn = ::readlink(dp.c_str(), drv, sizeof(drv) - 1);
      if (dn <= 0) continue;
      std::string ds(drv, static_cast<size_t>(dn));
      if (ds.find("vfio-pci") == std::string::npos) continue;
    }
    ProxyCandidate c;
    c.instance_id = bdf;
    c.device_path = "/sys/bus/pci/devices/" + bdf;
    c.vendor = static_cast<uint16_t>(v);
    c.device = static_cast<uint16_t>(dev);
    c.subsystem_id = (sd << 16) | sv;
    cands.push_back(std::move(c));
  }
  ::closedir(d);

  size_t idx = 0;
  if (!select_proxy_candidate(cands, expect_vendor, expect_device, expect_instance_id, idx, error))
    return false;
  bdf_out = cands[idx].instance_id;
  return true;
}

bool ascii_iequals(const std::string &a, const std::string &b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i])))
      return false;
  }
  return true;
}

std::string hex4(uint16_t v) {
  char buf[8];
  std::snprintf(buf, sizeof(buf), "%04X", static_cast<unsigned>(v));
  return buf;
}

} // namespace

namespace vfio_ctx {
void set_container_fd(int fd) { g_container_fd.store(fd, std::memory_order_release); }
int container_fd() { return g_container_fd.load(std::memory_order_acquire); }
} // namespace vfio_ctx

bool select_proxy_candidate(std::span<const ProxyCandidate> candidates,
                            uint16_t expect_vendor, uint16_t expect_device,
                            const std::string &expect_instance_id,
                            size_t &selected_index, std::string &error) {
  error.clear();
  std::vector<size_t> matches;
  for (size_t i = 0; i < candidates.size(); ++i) {
    const ProxyCandidate &c = candidates[i];
    if (expect_vendor != 0 && c.vendor != expect_vendor) continue;
    if (expect_device != 0 && c.device != expect_device) continue;
    if (!expect_instance_id.empty() && !ascii_iequals(c.instance_id, expect_instance_id)) continue;
    matches.push_back(i);
  }
  if (matches.empty()) {
    if (!expect_instance_id.empty()) {
      error = "target vfio-pci device not found: " + expect_instance_id;
    } else if (expect_vendor != 0 || expect_device != 0) {
      error = "no vfio-pci device for PCI " + hex4(expect_vendor) + ":" + hex4(expect_device);
    } else {
      error = "no vfio-pci device found";
    }
    return false;
  }
  if (matches.size() > 1u) {
    error = "multiple vfio-pci devices match; specify --instance <BDF>";
    return false;
  }
  selected_index = matches[0];
  return true;
}

RegProxy::~RegProxy() { close(); }

void RegProxy::close() {
  if (!_handle) return;
  auto *st = static_cast<VfioState *>(_handle);
  if (!st->close_ops.empty()) {
    std::vector<RegOp> ops = st->close_ops;
    st->close_ops.clear();
    batch(ops);
  }
  if (st->bar0 && st->bar0 != MAP_FAILED) {
    ::munmap(const_cast<uint8_t *>(st->bar0), st->bar0_size);
    st->bar0 = nullptr;
  }
  if (st->device_fd >= 0) ::close(st->device_fd);
  vfio_ctx::set_container_fd(-1);
  if (st->group_fd >= 0) ::close(st->group_fd);
  if (st->container_fd >= 0) ::close(st->container_fd);
  delete st;
  _handle = nullptr;
}

bool RegProxy::open(std::string &error, uint16_t expect_vendor, uint16_t expect_device,
                    const std::string &expect_instance_id) {
  close();
  _instance_id.clear();
  _vendor = _device = _subsystem = _subsystem_vendor = 0;
  _bar_len = 0;
  _failed = false;
  error.clear();

  std::string bdf;
  if (!find_pci_candidate(expect_vendor, expect_device, expect_instance_id, bdf, error))
    return false;

  std::string group;
  if (!read_iommu_group(bdf, group)) {
    error = "cannot read iommu_group for " + bdf;
    return false;
  }

  auto *st = new VfioState();
  st->container_fd = ::open("/dev/vfio/vfio", O_RDWR | O_CLOEXEC);
  if (st->container_fd < 0) {
    error = "open /dev/vfio/vfio failed: " + std::string(std::strerror(errno));
    delete st;
    return false;
  }
  if (::ioctl(st->container_fd, VFIO_GET_API_VERSION) != VFIO_API_VERSION ||
      !::ioctl(st->container_fd, VFIO_CHECK_EXTENSION, VFIO_TYPE1_IOMMU)) {
    error = "VFIO Type1 IOMMU not supported";
    ::close(st->container_fd);
    delete st;
    return false;
  }

  std::string gpath = "/dev/vfio/" + group;
  st->group_fd = ::open(gpath.c_str(), O_RDWR | O_CLOEXEC);
  if (st->group_fd < 0) {
    error = "open " + gpath + " failed: " + std::string(std::strerror(errno)) +
            " (is " + bdf + " bound to vfio-pci?)";
    ::close(st->container_fd);
    delete st;
    return false;
  }

  struct vfio_group_status gs{};
  gs.argsz = sizeof(gs);
  if (::ioctl(st->group_fd, VFIO_GROUP_GET_STATUS, &gs) < 0 ||
      !(gs.flags & VFIO_GROUP_FLAGS_VIABLE)) {
    error = "VFIO group " + group + " is not viable (all devices in group must use vfio-pci)";
    ::close(st->group_fd);
    ::close(st->container_fd);
    delete st;
    return false;
  }

  if (::ioctl(st->group_fd, VFIO_GROUP_SET_CONTAINER, &st->container_fd) < 0) {
    error = "VFIO_GROUP_SET_CONTAINER failed: " + std::string(std::strerror(errno));
    ::close(st->group_fd);
    ::close(st->container_fd);
    delete st;
    return false;
  }
  if (::ioctl(st->container_fd, VFIO_SET_IOMMU, VFIO_TYPE1_IOMMU) < 0) {
    error = "VFIO_SET_IOMMU failed: " + std::string(std::strerror(errno));
    ::close(st->group_fd);
    ::close(st->container_fd);
    delete st;
    return false;
  }

  st->device_fd = ::ioctl(st->group_fd, VFIO_GROUP_GET_DEVICE_FD, bdf.c_str());
  if (st->device_fd < 0) {
    error = "VFIO_GROUP_GET_DEVICE_FD(" + bdf + ") failed: " + std::string(std::strerror(errno));
    ::close(st->group_fd);
    ::close(st->container_fd);
    delete st;
    return false;
  }

  struct vfio_region_info cfg{};
  cfg.argsz = sizeof(cfg);
  cfg.index = VFIO_PCI_CONFIG_REGION_INDEX;
  if (::ioctl(st->device_fd, VFIO_DEVICE_GET_REGION_INFO, &cfg) < 0) {
    error = "VFIO_DEVICE_GET_REGION_INFO(CONFIG) failed";
    ::close(st->device_fd);
    ::close(st->group_fd);
    ::close(st->container_fd);
    delete st;
    return false;
  }
  st->cfg_offset = cfg.offset;

  uint8_t pci_hdr[0x40]{};
  if (::pread(st->device_fd, pci_hdr, sizeof(pci_hdr), static_cast<off_t>(st->cfg_offset)) !=
      sizeof(pci_hdr)) {
    error = "pread PCI config space failed";
    ::close(st->device_fd);
    ::close(st->group_fd);
    ::close(st->container_fd);
    delete st;
    return false;
  }
  std::memcpy(&_vendor, pci_hdr + PCI_VENDOR_ID, 2);
  std::memcpy(&_device, pci_hdr + PCI_DEVICE_ID, 2);
  std::memcpy(&_subsystem_vendor, pci_hdr + PCI_SUBSYSTEM_VENDOR_ID, 2);
  std::memcpy(&_subsystem, pci_hdr + PCI_SUBSYSTEM_ID, 2);

  /* Enable Memory Space + Bus Master (required for firmware DMA). */
  uint16_t cmd = 0;
  std::memcpy(&cmd, pci_hdr + PCI_COMMAND, 2);
  cmd |= PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER;
  (void)::pwrite(st->device_fd, &cmd, 2, static_cast<off_t>(st->cfg_offset + PCI_COMMAND));

  struct vfio_region_info bar0{};
  bar0.argsz = sizeof(bar0);
  bar0.index = VFIO_PCI_BAR0_REGION_INDEX;
  if (::ioctl(st->device_fd, VFIO_DEVICE_GET_REGION_INFO, &bar0) < 0 || bar0.size == 0) {
    error = "VFIO_DEVICE_GET_REGION_INFO(BAR0) failed";
    ::close(st->device_fd);
    ::close(st->group_fd);
    ::close(st->container_fd);
    delete st;
    return false;
  }
  st->bar0_offset = bar0.offset;
  st->bar0_size = bar0.size;
  if (bar0.flags & VFIO_REGION_INFO_FLAG_MMAP) {
    void *m = ::mmap(nullptr, static_cast<size_t>(bar0.size), PROT_READ | PROT_WRITE,
                     MAP_SHARED, st->device_fd, static_cast<off_t>(bar0.offset));
    if (m != MAP_FAILED) st->bar0 = static_cast<volatile uint8_t *>(m);
  }

  _instance_id = bdf;
  _bar_len = static_cast<uint32_t>(
      bar0.size > std::numeric_limits<uint32_t>::max() ? std::numeric_limits<uint32_t>::max()
                                                       : bar0.size);
  _handle = st;
  vfio_ctx::set_container_fd(st->container_fd);
  return true;
}

bool RegProxy::one(uint32_t off, uint32_t value, uint8_t width, uint8_t kind,
                   uint32_t *read_value) {
  auto *st = static_cast<VfioState *>(_handle);
  if (!st || _failed || off + width > _bar_len) {
    _failed = true;
    return false;
  }

  auto do_read = [&]() -> uint32_t {
    if (st->bar0) {
      if (width == 1) return *reinterpret_cast<volatile uint8_t *>(st->bar0 + off);
      if (width == 2) return *reinterpret_cast<volatile uint16_t *>(st->bar0 + off);
      return *reinterpret_cast<volatile uint32_t *>(st->bar0 + off);
    }
    uint32_t v = 0;
    if (::pread(st->device_fd, &v, width, static_cast<off_t>(st->bar0_offset + off)) != width)
      _failed = true;
    return v;
  };
  auto do_write = [&](uint32_t v) {
    if (st->bar0) {
      if (width == 1) *reinterpret_cast<volatile uint8_t *>(st->bar0 + off) = static_cast<uint8_t>(v);
      else if (width == 2) *reinterpret_cast<volatile uint16_t *>(st->bar0 + off) = static_cast<uint16_t>(v);
      else *reinterpret_cast<volatile uint32_t *>(st->bar0 + off) = v;
      return;
    }
    if (::pwrite(st->device_fd, &v, width, static_cast<off_t>(st->bar0_offset + off)) != width)
      _failed = true;
  };

  if (kind == 0) {
    uint32_t r = do_read();
    if (read_value) *read_value = r;
  } else if (kind == 1) {
    do_write(value);
  } else if (kind == 2) {
    do_write(do_read() | value);
  } else if (kind == 3) {
    do_write(do_read() & ~value);
  } else {
    return false;
  }
  return !_failed;
}

uint8_t RegProxy::read8(uint32_t off) {
  uint32_t v = 0;
  return one(off, 0, 1, 0, &v) ? static_cast<uint8_t>(v) : 0xffu;
}
uint16_t RegProxy::read16(uint32_t off) {
  uint32_t v = 0;
  return one(off, 0, 2, 0, &v) ? static_cast<uint16_t>(v) : 0xffffu;
}
uint32_t RegProxy::read32(uint32_t off) {
  uint32_t v = 0;
  return one(off, 0, 4, 0, &v) ? v : 0xffffffffu;
}
bool RegProxy::write8(uint32_t off, uint8_t value) { return one(off, value, 1, 1, nullptr); }
bool RegProxy::write16(uint32_t off, uint16_t value) { return one(off, value, 2, 1, nullptr); }
bool RegProxy::write32(uint32_t off, uint32_t value) { return one(off, value, 4, 1, nullptr); }
bool RegProxy::set8(uint32_t off, uint8_t bits) { return one(off, bits, 1, 2, nullptr); }
bool RegProxy::set16(uint32_t off, uint16_t bits) { return one(off, bits, 2, 2, nullptr); }
bool RegProxy::set32(uint32_t off, uint32_t bits) { return one(off, bits, 4, 2, nullptr); }
bool RegProxy::clear8(uint32_t off, uint8_t bits) { return one(off, bits, 1, 3, nullptr); }
bool RegProxy::clear16(uint32_t off, uint16_t bits) { return one(off, bits, 2, 3, nullptr); }
bool RegProxy::clear32(uint32_t off, uint32_t bits) { return one(off, bits, 4, 3, nullptr); }
void RegProxy::set_bits(uint32_t off, uint32_t bits) { (void)set32(off, bits); }
void RegProxy::clear_bits(uint32_t off, uint32_t bits) { (void)clear32(off, bits); }

bool RegProxy::batch(std::vector<RegOp> &ops) {
  for (auto &op : ops) {
    uint32_t r = 0;
    if (!one(op.offset, op.value, 4, op.kind, op.kind == 0 ? &r : nullptr)) return false;
    if (op.kind == 0) op.value = r;
  }
  return true;
}

bool RegProxy::batch_raw(std::span<REGPROXY_OP>) { return false; }
bool RegProxy::set_close_ops_raw(std::span<const REGPROXY_OP>) { return true; }

bool RegProxy::set_close_ops(const std::vector<RegOp> &ops) {
  auto *st = static_cast<VfioState *>(_handle);
  if (!st) return false;
  st->close_ops = ops;
  return true;
}

bool RegProxy::reopen(unsigned) { return _handle != nullptr && !_failed; }
