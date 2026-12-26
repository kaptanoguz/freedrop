// SPDX-License-Identifier: GPL-2.0-only
#include "dma.h"
#include "vfio_ctx.h"

#include <errno.h>
#include <linux/vfio.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/sysinfo.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <string>

namespace {
/* Fixed contiguous IOVA window mapped into the device's IOMMU. */
constexpr uint64_t kIovaBase = 0x10000000ULL;
constexpr size_t kMinPoolPages = 4096; /* 16 MiB minimum single contiguous VFIO mapping */
} // namespace

bool enable_lock_memory_privilege() { return true; }

DmaPool::~DmaPool() { reset(); }

void DmaPool::reset() {
  if (_view && !_frames.empty()) {
    const size_t bytes = _frames.size() * kPageBytes;
    const int cfd = vfio_ctx::container_fd();
    if (cfd >= 0) {
      struct vfio_iommu_type1_dma_unmap u{};
      u.argsz = sizeof(u);
      u.iova = kIovaBase;
      u.size = bytes;
      (void)::ioctl(cfd, VFIO_IOMMU_UNMAP_DMA, &u);
    }
    ::munmap(_view, bytes);
    _view = nullptr;
  }
  _frames.clear();
  _taken.clear();
  _runs.clear();
  _reserved.clear();
  _part = SIZE_MAX;
  _part_used = 0;
  _used_pages = 0;
  _below = 0;
}

uint64_t DmaPool::available_bytes() {
  struct sysinfo si{};
  if (::sysinfo(&si) != 0) return 0;
  return static_cast<uint64_t>(si.freeram) * si.mem_unit;
}

bool DmaPool::init(size_t pages, size_t min_pages, std::string &error, uint64_t below) {
  reset();
  const int cfd = vfio_ctx::container_fd();
  if (cfd < 0) {
    error = "VFIO container not open before DmaPool::init";
    return false;
  }
  _below = below;
  const size_t want = std::max(pages, std::max(min_pages, kMinPoolPages));
  const size_t bytes = want * kPageBytes;

  void *mem = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
  if (mem == MAP_FAILED) {
    error = "mmap DMA pool failed: " + std::string(std::strerror(errno));
    return false;
  }

  struct vfio_iommu_type1_dma_map map{};
  map.argsz = sizeof(map);
  map.flags = VFIO_DMA_MAP_FLAG_READ | VFIO_DMA_MAP_FLAG_WRITE;
  map.vaddr = reinterpret_cast<uintptr_t>(mem);
  map.iova = kIovaBase;
  map.size = bytes;
  if (::ioctl(cfd, VFIO_IOMMU_MAP_DMA, &map) < 0) {
    error = "VFIO_IOMMU_MAP_DMA failed: " + std::string(std::strerror(errno));
    ::munmap(mem, bytes);
    return false;
  }

  _view = static_cast<uint8_t *>(mem);
  _frames.resize(want);
  const uintptr_t base_pfn = static_cast<uintptr_t>(kIovaBase / kPageBytes);
  for (size_t i = 0; i < want; ++i) _frames[i] = base_pfn + i;
  _taken.assign(want, false);
  _runs.reset(_frames);
  return true;
}

bool DmaPool::grow(size_t pages, std::string &error) {
  if (_used_pages > 0 || !_reserved.empty()) {
    error = "cannot grow VFIO DMA pool after allocations";
    return false;
  }
  const size_t target = _frames.size() + pages;
  return init(target, target, error, _below);
}

DmaBuf DmaPool::page_at(size_t index) {
  DmaBuf b;
  b.va = _view + index * kPageBytes;
  b.pa = static_cast<uint64_t>(_frames[index]) * kPageBytes;
  b.size = kPageBytes;
  std::memset(b.va, 0, kPageBytes);
  return b;
}

DmaBuf DmaPool::alloc(size_t size, size_t align) {
  if (!_view || size == 0) return {};
  if (align == 0) align = 1;
  if (size <= kPageBytes && align <= kPageBytes) {
    if (_part != SIZE_MAX) {
      const size_t off = (_part_used + align - 1) & ~(align - 1);
      if (off + size <= kPageBytes) {
        DmaBuf b;
        b.va = _view + _part * kPageBytes + off;
        b.pa = static_cast<uint64_t>(_frames[_part]) * kPageBytes + off;
        b.size = size;
        std::memset(b.va, 0, size);
        _part_used = off + size;
        return b;
      }
    }
    const auto start = _runs.take(1);
    if (!start) return {};
    _taken[*start] = true;
    _used_pages += 1;
    if (size < kPageBytes) {
      _part = *start;
      _part_used = size;
    }
    DmaBuf b = page_at(*start);
    b.size = size;
    return b;
  }

  const size_t need = (size + kPageBytes - 1) / kPageBytes;
  size_t start = SIZE_MAX;
  auto it = _reserved.find(need);
  if (it != _reserved.end()) {
    start = it->second;
    _reserved.erase(it);
  } else {
    auto got = _runs.take(need);
    if (!got) return {};
    start = *got;
  }
  for (size_t i = 0; i < need; ++i) _taken[start + i] = true;
  _used_pages += need;
  DmaBuf b;
  b.va = _view + start * kPageBytes;
  b.pa = static_cast<uint64_t>(_frames[start]) * kPageBytes;
  b.size = size;
  std::memset(b.va, 0, need * kPageBytes);
  return b;
}

DmaBuf DmaPool::alloc_page() { return alloc(kPageBytes, kPageBytes); }

bool DmaPool::fits(std::vector<size_t> runs) const {
  return _runs.can_reserve(runs);
}

bool DmaPool::reserve_runs(std::vector<size_t> runs) {
  auto planned = _runs.reserve(std::move(runs));
  if (!planned) return false;
  _reserved = std::move(*planned);
  return true;
}

size_t DmaPool::longest_run() const { return _runs.longest(); }

size_t DmaPool::runs_of(size_t n) const { return _runs.count_runs(n); }

void DmaPool::trim() {
  /* Keep the contiguous VFIO mapping intact while the device is active. */
}
