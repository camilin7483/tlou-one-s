#pragma once
// .540 DIAG: mapa de commit del proceso para ver dónde se va el techo UWP de
// 5,120 MiB. Agrupa VirtualQuery por tamaño y lista las regiones más grandes.
// Sólo lectura; se expone en GET /api/one-s-mem.
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace trt_one_s {

// .544 DIAG: el bridge expone las reservas VA grandes (arenas guest) para
// atribuir el commit de /api/one-s-mem a cada arena.
extern "C" void trt_va_large_regions(void (*cb)(void*, unsigned long long,
                                                unsigned long long,
                                                unsigned long long),
                                     void* ctx, unsigned long long min_bytes);

inline std::string memmap_text() {
  struct R { uintptr_t base; size_t size; DWORD type; DWORD prot; };
  struct Big { uintptr_t base; size_t size; unsigned long long logical; unsigned long long commit; };
  struct Bucket { const char* name; unsigned long long bytes; unsigned count; };
  Bucket buckets[] = {
      {"ge256M", 0, 0}, {"64-256M", 0, 0}, {"16-64M", 0, 0}, {"4-16M", 0, 0},
      {"1-4M", 0, 0}, {"256K-1M", 0, 0}, {"64-256K", 0, 0}, {"lt64K", 0, 0}};
  unsigned long long priv = 0, mapped = 0, image = 0, reserved = 0;
  unsigned long long guest_commit = 0;
  std::vector<Big> big;
  trt_va_large_regions(
      [](void* ctx, unsigned long long base, unsigned long long size,
         unsigned long long logical) {
        static_cast<std::vector<Big>*>(ctx)->push_back(
            {static_cast<uintptr_t>(base), static_cast<size_t>(size), logical, 0});
      },
      &big, 16ull << 20);
  std::vector<R> top;
  uintptr_t p = 0x10000;
  for (unsigned n = 0; n < 400000; ++n) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<LPCVOID>(p), &mbi, sizeof(mbi)) != sizeof(mbi)) break;
    const size_t sz = mbi.RegionSize;
    if (!sz) break;
    if (mbi.State & MEM_COMMIT) {
      if (mbi.Type & MEM_IMAGE) image += sz;
      else if (mbi.Type & MEM_MAPPED) mapped += sz;
      else {
        priv += sz;
        for (auto& b : big) {
          if (p >= b.base && p + sz <= b.base + b.size) { b.commit += sz; guest_commit += sz; break; }
        }
        const unsigned long long mb = sz >> 20;
        int b = mb >= 256 ? 0 : mb >= 64 ? 1 : mb >= 16 ? 2 : mb >= 4 ? 3
              : mb >= 1 ? 4 : sz >= (256u << 10) ? 5 : sz >= (64u << 10) ? 6 : 7;
        buckets[b].bytes += sz;
        buckets[b].count++;
        if (sz >= (1u << 20)) top.push_back({p, sz, mbi.Type, mbi.Protect});
      }
    } else if (mbi.State & MEM_RESERVE) {
      reserved += sz;
    }
    const uintptr_t next = p + sz;
    if (next <= p) break;
    p = next;
    if (p >= 0x7ffffff0000ull) break;
  }
  std::string out;
  out.reserve(32768);
  char line[256];
  snprintf(line, sizeof(line),
           "commit_private_mb=%llu mapped_mb=%llu image_mb=%llu reserved_mb=%llu regions_ge1M=%zu guest_commit_mb=%llu host_other_mb=%llu\n",
           priv >> 20, mapped >> 20, image >> 20, reserved >> 20, top.size(),
           guest_commit >> 20, (priv - guest_commit) >> 20);
  out += line;
  for (const auto& b : buckets) {
    snprintf(line, sizeof(line), "  %-8s %6llu MiB  n=%u\n", b.name, b.bytes >> 20, b.count);
    out += line;
  }
  for (const auto& b : big) {
    snprintf(line, sizeof(line), "arena %p resv=%6lluM logical=%6lluM commit=%6lluM\n",
             reinterpret_cast<void*>(b.base), (unsigned long long)(b.size >> 20),
             b.logical >> 20, b.commit >> 20);
    out += line;
  }
  std::sort(top.begin(), top.end(), [](const R& a, const R& b) { return a.size > b.size; });
  for (size_t i = 0; i < top.size() && i < 48; ++i) {
    snprintf(line, sizeof(line), "%p %8zu kB type=%lx prot=%lx\n",
             reinterpret_cast<void*>(top[i].base), top[i].size >> 10,
             static_cast<unsigned long>(top[i].type), static_cast<unsigned long>(top[i].prot));
    out += line;
  }
  out += "regions_ge4m:\n";
  size_t printed = 0;
  for (const auto& r : top) {
    if (r.size < (4u << 20) || printed >= 700) continue;
    snprintf(line, sizeof(line), "%p %8zu kB type=%lx prot=%lx\n",
             reinterpret_cast<void*>(r.base), r.size >> 10,
             static_cast<unsigned long>(r.type), static_cast<unsigned long>(r.prot));
    out += line;
    ++printed;
  }
  return out;
}

}  // namespace trt_one_s
