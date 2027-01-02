#pragma once
// .574 H7 zswap — pagefile en espacio de usuario para las arenas CPU del guest.
//   zswap=1: censo (muestrea 1/zswap_stride bloques de 64K, SIN tocar datos).
//   zswap=2: bloques frios en cero -> VirtualFree(MEM_DECOMMIT) (zero por pagina);
//            bloques frios con datos -> compresor rapido (miniz o LZ4 segun
//            zswap_codec) a un pool acotado + decommit del bloque de 64 KiB;
//            el VEH restaura el bloque entero bajo demanda. Paginas zero siguen
//            por el camino por pagina.
//
// .574 cambios vs .573:
//   - Compresion por bloque de 64 KiB (16 paginas): 16x menos llamadas a
//     VirtualQuery/VirtualFree/mutex y mejor ratio; el VEH restaura el bloque
//     entero (descomprime 64 KiB -> RW) usando la tabla clave=VA del bloque.
//   - Hilo dedicado con prioridad BELOW_NORMAL para arm/ventana/barrido (ya no
//     en rodajas de 250 ms del watchdog).
//   - Codec: 1 = miniz level (zswap_level), 2 = LZ4 block inline (rapido).
//   - VEH: si la pagina ya fue restaurada por otro hilo (s==0, RW) reintenta en
//     vez de devolver CONTINUE_SEARCH (carrera de dos faulters).
//
// Concurrencia: un unico mutex (g_zswap.mu) serializa al sweeper (por bloque,
// tomado mientras copia/libera) y al VEH. El sweeper solo lee paginas READONLY y
// nunca hace malloc/log bajo el mutex (pool por VirtualAlloc, tabla fija).
//
// REGLA DE ORO: solo arenas CPU del guest (cage 0x9000000000..). Los recursos/
// heaps D3D12 viven en VA del host fuera del cage y no salen de trt_VirtualAlloc.
// Antes de pasar un buffer al kernel, trt_va_prepare_data_range llama al hook de
// zswap (trt_va_set_zswap_hook) y materializa el rango.

#include <windows.h>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>
#include "vendor/miniz.h"

extern "C" void* __stdcall AddVectoredExceptionHandler(
    unsigned long First, LONG (WINAPI *Handler)(EXCEPTION_POINTERS*));
extern "C" void trt_core_log(const char* line);
typedef void (*ZsExtentCb)(void*, unsigned long long, unsigned long long,
                           unsigned long long, unsigned long long);
extern "C" void trt_va_zswap_scan(ZsExtentCb cb, void* ctx);
extern "C" void trt_va_set_zswap_hook(int (*fn)(const void*, size_t));
extern "C" void trt_va_set_zswap_forget_hook(int (*fn)(const void*, size_t));

namespace trt_one_s {

// cfg (sm51.cfg, main.cpp las copia aca)
inline int zswap_mode = 0;            // 0 off, 1 medir, 2 activo
inline unsigned zswap_high_mb = 4400; // solo barrer si priv >= high_mb
inline unsigned zswap_pool_mb = 256;  // tope del pool comprimido (chunks 4M)
inline unsigned zswap_sweep_s = 30;   // periodo entre armados
inline unsigned zswap_window_ms = 5000; // ventana de frialdad
inline unsigned zswap_stride = 16;    // modo 1: 1 de cada N bloques de 64K
inline unsigned zswap_level = 1;      // miniz level
inline unsigned zswap_codec = 1;      // 1 = miniz, 2 = lz4 block
inline unsigned long long zswap_skip_base = 0; // .582: arena base a excluir (0=todas)
inline unsigned zswap_cool_sweeps = 3; // .582: cooldown sweeps tras restore (0=off)
inline unsigned zswap_suspend = 0;     // .584: suspender otros hilos en restore (1=on)

unsigned long long priv_mib();  // swapchain.cpp

inline void zs_logf(const char* fmt, ...) {
  char msg[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  trt_core_log(msg);
}

static constexpr uint32_t kZsPage = 4096;
static constexpr uint32_t kZsShift = 12;
static constexpr uint32_t kZsBlock = 65536;       // 16 paginas
static constexpr uint32_t kZsBlkShift = 16;
static constexpr uint32_t kZsPgPerBlk = 16;
static constexpr uint32_t kZsLzHtBits = 14;

struct ZsArena {
  uint64_t base = 0;
  uint64_t resv = 0;
  uint32_t npages = 0;
  std::unique_ptr<std::atomic<uint8_t>[]> st;     // 0 residente, 1 zero, 2 compressed(bloque)
  std::unique_ptr<std::atomic<uint64_t>[]> armed; // ventana: 1 = sin escribir todavia
  std::unique_ptr<std::atomic<uint64_t>[]> hot;   // tocada en la ventana
  std::unique_ptr<std::atomic<uint8_t>[]> cool;   // .581: cooldown sweeps tras restore
};

struct ZsSlot { uint64_t key; uint32_t pack; uint32_t len; uint32_t crc; uint32_t pad; };  // .582 crc del bloque original
struct ZsChunk { unsigned char* p; size_t cap; size_t used; };
struct ZsSpan { uint32_t chunk; uint32_t off; uint32_t len; };

struct ZsCtx {
  std::mutex mu;
  ZsArena* arenas[16]{};
  std::atomic<int> arena_n{0};
  std::vector<ZsChunk> chunks;
  std::vector<ZsSpan> free_spans;
  size_t pool_bytes = 0;   // chunks asignados (VirtualAlloc)
  size_t pool_live = 0;    // bytes comprimidos vivos (redondeados)
  size_t pool_blobs = 0;
  ZsSlot* tab = nullptr;
  size_t tab_cap = 0, tab_used = 0, tab_tomb = 0;
  int phase = 0;           // 0 idle, 1 ventana armada, 2 procesando
  uint64_t arm_tick = 0, next_arm = 0, proc_t0 = 0;
  bool veh_on = false;
  bool active = false;
  uint64_t arm_priv = 0;
  std::atomic<bool> thread_started{false};
  unsigned char* io = nullptr;   // buffer de trabajo del worker (64K)
  unsigned char* co = nullptr;   // buffer comprimido (64K + margen)
  uint16_t* lz_ht = nullptr;     // tabla hash LZ4 (16K entradas)
  struct AStat {
    uint64_t mat = 0, armed_pg = 0, hot_pg = 0, cold_pg = 0, zero_pg = 0, nz_pg = 0;
    uint64_t zero_free_pg = 0, comp_pg = 0, comp_in = 0, comp_out = 0;
    uint64_t zsamp_pg = 0, zsamp_in = 0, zsamp_out = 0;
    uint64_t skipped = 0, nopool = 0;
  };
  AStat st[16];
  unsigned arms = 0;
  uint64_t faults_armed = 0, faults_zero = 0, faults_comp = 0, faults_fail = 0;
  uint64_t faults_other = 0, faults_race = 0, restore_lost = 0, restores = 0, decommits = 0;
  uint64_t mat_armed = 0;   // .579: paginas armadas pasadas a RW por prepare_data_range
  uint64_t corrupt = 0;     // .582: CRC mismatch al restaurar un bloque
  uint64_t susp_ok = 0, susp_fail = 0;  // .583: NtSuspendProcess/ResumeProcess
  std::atomic<uint32_t> owner_tid{0};   // tid dentro de la seccion con mu tomado
  std::atomic<uint32_t> dbg_self{0};    // self-faults logueados
};
inline ZsCtx g_zswap;

// ---------------------------------------------------------------------------
// LZ4 block (64 KiB) inline: rapido, sin dependencias. Formato estandar LZ4
// block (tokens, literales, offset 16-bit, matchlen), round-trip propio.
// ---------------------------------------------------------------------------
inline uint32_t zs_ld32(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}

inline int zs_lz4_comp(const uint8_t* src, int n, uint8_t* dst, int cap, uint16_t* ht) {
  const int hsz = 1 << kZsLzHtBits;
  memset(ht, 0xFF, (size_t)hsz * sizeof(uint16_t));
  const int mflimit = n - 12, matchlimit = n - 5;
  int ip = 0, anchor = 0, op = 0;
  while (ip < mflimit) {
    const uint32_t v = zs_ld32(src + ip);
    const int h = (int)((v * 2654435761u) >> (32 - kZsLzHtBits));
    const uint16_t rv = ht[h];
    ht[h] = (uint16_t)ip;
    if (rv != 0xFFFFu) {
      int ref = (int)rv;
      if (ip > ref && ip - ref <= 65535 && zs_ld32(src + ref) == v) {
        while (ip > anchor && ref > 0 && src[ip - 1] == src[ref - 1]) { --ip; --ref; }
        int len = 4;
        while (ip + len < matchlimit && src[ref + len] == src[ip + len]) ++len;
        const int lit = ip - anchor;
        if (op + 4 + lit + lit / 255 + (len - 4) / 255 > cap) return -1;
        const int tok = op++;
        const int ml = len - 4;
        int t = (lit < 15 ? lit : 15) << 4;
        if (lit >= 15) {
          int r = lit - 15;
          if (op + r / 255 + 1 > cap) return -1;
          while (r >= 255) { dst[op++] = 255; r -= 255; }
          dst[op++] = (uint8_t)r;
        }
        if (op + lit + 2 > cap) return -1;
        memcpy(dst + op, src + anchor, lit);
        op += lit;
        const int off = ip - ref;
        dst[op++] = (uint8_t)(off & 255);
        dst[op++] = (uint8_t)(off >> 8);
        if (ml >= 15) {
          t |= 15;
          int r = ml - 15;
          if (op + r / 255 + 1 > cap) return -1;
          while (r >= 255) { dst[op++] = 255; r -= 255; }
          dst[op++] = (uint8_t)r;
        } else {
          t |= ml;
        }
        dst[tok] = (uint8_t)t;
        ip += len;
        anchor = ip;
        if (ip < mflimit)
          ht[(int)((zs_ld32(src + ip) * 2654435761u) >> (32 - kZsLzHtBits))] = (uint16_t)ip;
      } else {
        ++ip;
      }
    } else {
      ++ip;
    }
  }
  const int lit = n - anchor;
  int need = 1 + lit + lit / 255 + 1;
  if (op + need > cap) return -1;
  if (lit >= 15) {
    dst[op++] = 0xF0;
    int r = lit - 15;
    while (r >= 255) { dst[op++] = 255; r -= 255; }
    dst[op++] = (uint8_t)r;
  } else {
    dst[op++] = (uint8_t)(lit << 4);
  }
  memcpy(dst + op, src + anchor, lit);
  op += lit;
  return op;
}

inline int zs_lz4_decomp(const uint8_t* src, int n, uint8_t* dst, int cap) {
  int ip = 0, op = 0;
  while (ip < n) {
    const int tok = src[ip++];
    int lit = tok >> 4;
    if (lit == 15) {
      int b;
      do {
        if (ip >= n) return -1;
        b = src[ip++];
        lit += b;
      } while (b == 255);
    }
    if (lit > n - ip || op + lit > cap) return -1;
    memcpy(dst + op, src + ip, lit);
    ip += lit;
    op += lit;
    if (ip >= n) break;
    if (ip + 2 > n) return -1;
    const int off = src[ip] | (src[ip + 1] << 8);
    ip += 2;
    int ml = tok & 15;
    if (ml == 15) {
      int b;
      do {
        if (ip >= n) return -1;
        b = src[ip++];
        ml += b;
      } while (b == 255);
    }
    ml += 4;
    if (off == 0 || off > op || op + ml > cap) return -1;
    const int ref = op - off;
    if (off >= ml) {
      memcpy(dst + op, dst + ref, ml);
      op += ml;
    } else {
      for (int i = 0; i < ml; ++i) dst[op + i] = dst[ref + i];
      op += ml;
    }
  }
  return op;
}

inline int zs_comp_blk(const uint8_t* src, uint8_t* dst, int cap) {
  if (zswap_codec == 2) {
    const int l = zs_lz4_comp(src, (int)kZsBlock, dst, cap, g_zswap.lz_ht);
    if (l > 0 && (uint32_t)l + 64u <= kZsBlock) return l;
    return 0;
  }
  mz_ulong cl = (mz_ulong)cap;
  const int rc = mz_compress2(dst, &cl, src, kZsBlock, (int)zswap_level);
  if (rc == MZ_OK && cl + 64u <= kZsBlock) return (int)cl;
  return 0;
}

inline uint32_t zs_cksum(const uint8_t* p, size_t n) {
  uint64_t h = 0x9E3779B97F4A7C15ULL;
  for (size_t i = 0; i < n; i += 8) {
    uint64_t v; memcpy(&v, p + i, 8);
    h ^= v; h *= 0x100000001b3ULL; h ^= h >> 29;
  }
  return (uint32_t)(h ^ (h >> 32));
}

// ---------------------------------------------------------------------------
// tabla fija de blobs (VA bloque -> (chunk,off,len real)); sin malloc
// ---------------------------------------------------------------------------
inline uint32_t zs_hash(uint64_t k) {
  k ^= k >> 33; k *= 0xff51afd7ed558ccdULL; k ^= k >> 33; k *= 0xc4ceb9fe1a85ec53ULL; k ^= k >> 33;
  return (uint32_t)k;
}
inline ZsSlot* zs_tab_find(uint64_t key) {
  if (!g_zswap.tab || !g_zswap.tab_cap) return nullptr;
  size_t i = (size_t)zs_hash(key) & (g_zswap.tab_cap - 1);
  for (size_t n = 0; n < g_zswap.tab_cap; ++n) {
    ZsSlot& s = g_zswap.tab[i];
    if (s.key == key) return &s;
    if (s.key == 0) return nullptr;
    i = (i + 1) & (g_zswap.tab_cap - 1);
  }
  return nullptr;
}
inline bool zs_tab_put(uint64_t key, uint32_t pack, uint32_t len, uint32_t crc = 0) {
  if (!g_zswap.tab || !g_zswap.tab_cap) return false;
  if ((g_zswap.tab_used + g_zswap.tab_tomb + 1) * 10 > g_zswap.tab_cap * 7) return false;
  size_t i = (size_t)zs_hash(key) & (g_zswap.tab_cap - 1);
  size_t tomb = (size_t)-1;
  for (size_t n = 0; n < g_zswap.tab_cap; ++n) {
    ZsSlot& s = g_zswap.tab[i];
    if (s.key == key) { s.pack = pack; s.len = len; s.crc = crc; return true; }
    if (s.key == 1 && tomb == (size_t)-1) tomb = i;
    if (s.key == 0) {
      size_t at = (tomb != (size_t)-1) ? tomb : i;
      if (tomb != (size_t)-1) g_zswap.tab_tomb--;
      g_zswap.tab[at] = ZsSlot{key, pack, len, crc, 0};
      g_zswap.tab_used++;
      return true;
    }
    i = (i + 1) & (g_zswap.tab_cap - 1);
  }
  if (tomb != (size_t)-1) {
    g_zswap.tab_tomb--;
    g_zswap.tab[tomb] = ZsSlot{key, pack, len, crc, 0};
    g_zswap.tab_used++;
    return true;
  }
  return false;
}
inline void zs_tab_del(uint64_t key) {
  ZsSlot* s = zs_tab_find(key);
  if (!s) return;
  s->key = 1;
  g_zswap.tab_used--;
  g_zswap.tab_tomb++;
}

// ---------------------------------------------------------------------------
// pool de blobs comprimidos (chunks de 4 MiB via VirtualAlloc; sin CRT)
// ---------------------------------------------------------------------------
inline uint32_t zs_round64(uint32_t len) {
  len = (len + 63u) & ~63u;
  return len ? len : 64;
}
inline bool zs_pool_alloc_locked(uint32_t len, uint32_t& pack, uint32_t& out_len) {
  len = zs_round64(len);
  for (size_t i = 0; i < g_zswap.free_spans.size(); ++i) {
    ZsSpan& sp = g_zswap.free_spans[i];
    if (sp.len >= len) {
      pack = (sp.chunk << 22) | sp.off;
      out_len = len;
      sp.off += len; sp.len -= len;
      if (!sp.len) { g_zswap.free_spans[i] = g_zswap.free_spans.back(); g_zswap.free_spans.pop_back(); }
      return true;
    }
  }
  const size_t cap = (size_t)zswap_pool_mb << 20;
  const size_t kChunk = 4u << 20;
  if (g_zswap.chunks.size() < 1024) {
    if (!g_zswap.chunks.empty()) {
      ZsChunk& c = g_zswap.chunks.back();
      if (c.used + len <= c.cap) {
        pack = ((uint32_t)(g_zswap.chunks.size() - 1) << 22) | (uint32_t)c.used;
        out_len = len;
        c.used += len;
        return true;
      }
    }
    if (g_zswap.pool_bytes + len <= cap) {
      size_t ccap = kChunk;
      if (ccap > cap - g_zswap.pool_bytes) ccap = cap - g_zswap.pool_bytes;
      if (ccap < len) ccap = len;
      ccap = (ccap + 4095u) & ~(size_t)4095u;
      if ((ccap >> 22) != 0) ccap = 4u << 20;
      unsigned char* p = (unsigned char*)VirtualAllocFromApp(
          nullptr, ccap, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
      if (!p) return false;
      g_zswap.chunks.push_back(ZsChunk{p, ccap, len});
      g_zswap.pool_bytes += ccap;
      pack = ((uint32_t)(g_zswap.chunks.size() - 1) << 22);
      out_len = len;
      return true;
    }
  }
  return false;
}
inline void zs_pool_free_locked(uint32_t pack, uint32_t len) {
  g_zswap.free_spans.push_back(ZsSpan{pack >> 22, pack & 0x3fffffu, len});
}

// .584: suspend/resume de los DEMAS hilos via ntdll!NtGetNextThread (no
// NtSuspendProcess self, que colgo el proceso en .583). Opcional por cfg.
typedef LONG (NTAPI *ZsNtNextThreadFn)(HANDLE, HANDLE, ULONG, ULONG, ULONG, PHANDLE);
inline ZsNtNextThreadFn zs_nt_next_thread() {
  static const ZsNtNextThreadFn f = []() -> ZsNtNextThreadFn {
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    if (!nt) return nullptr;
    return (ZsNtNextThreadFn)(void*)GetProcAddress(nt, "NtGetNextThread");
  }();
  return f;
}
inline int zs_suspend_others(HANDLE* out, int max) {
  ZsNtNextThreadFn fn = zs_nt_next_thread();
  if (!fn) return -1;
  if (!zswap_suspend) return -2;
  HANDLE cur = GetCurrentProcess();
  const DWORD self = GetCurrentThreadId();
  int n = 0;
  HANDLE th = nullptr;
  bool th_stored = false;
  for (;;) {
    HANDLE nxt = nullptr;
    LONG st = fn(cur, th, 0x0002u /*THREAD_SUSPEND_RESUME*/ | 0x0800u /*QUERY_LIMITED*/,
                 0, 0, &nxt);
    if (th && !th_stored) CloseHandle(th);
    if (st != 0 || !nxt) { th = nullptr; break; }
    th = nxt;
    th_stored = false;
    if (GetThreadId(th) == self) continue;
    if (n >= max) break;
    if (SuspendThread(th) != (DWORD)-1) { out[n++] = th; th_stored = true; }
  }
  if (th && !th_stored) CloseHandle(th);
  return n;
}
inline void zs_resume_others(HANDLE* in, int n) {
  for (int i = 0; i < n; ++i) { ResumeThread(in[i]); CloseHandle(in[i]); }
}

// ---------------------------------------------------------------------------
// restore (bajo mutex): bloque comprimido entero o pagina zero
// ---------------------------------------------------------------------------
inline bool zs_restore_locked(ZsArena* a, uint32_t pi) {
  const uint8_t s = a->st[pi].load(std::memory_order_relaxed);
  if (s == 0) return true;
  if (s == 2) {
    // .580: descomprimir PRIMERO a un buffer host (Z.io, bajo mutex) y recien
    // despues commitear+copiar pagina por pagina: si se hacia commit del bloque
    // entero antes de descomprimir, otros hilos leian ceros/parcial o perdian
    // escrituras sobre las 16 paginas RW expuestas.
    const uint32_t pb = pi & ~(kZsPgPerBlk - 1);
    unsigned char* blk = (unsigned char*)(uintptr_t)(a->base + ((uint64_t)pb << kZsShift));
    unsigned char* tmp = g_zswap.io;
    if (!tmp) return false;
    ZsSlot* sl = zs_tab_find((uint64_t)(uintptr_t)blk);
    uint32_t pack = 0, len = 0;
    bool decoded = false;
    if (sl) {
      pack = sl->pack; len = sl->len;
      const ZsChunk& ch = g_zswap.chunks[pack >> 22];
      const unsigned char* src = ch.p + (pack & 0x3fffffu);
      if (zswap_codec == 2) {
        decoded = zs_lz4_decomp(src, (int)len, tmp, (int)kZsBlock) == (int)kZsBlock;
      } else {
        mz_ulong out = kZsBlock;
        decoded = (mz_uncompress(tmp, &out, src, len) == MZ_OK && out == kZsBlock);
      }
      if (decoded) {
        const uint32_t got = zs_cksum(tmp, kZsBlock);
        if (got != sl->crc) {
          g_zswap.corrupt++;
          if (g_zswap.corrupt <= 8)
            zs_logf("one-local: ZSWAP CORRUPT blk=%p len=%u crc=%08x want=%08x",
                    (void*)blk, len, got, sl->crc);
        }
      }
    }
    if (!decoded) {
      memset(tmp, 0, kZsBlock);
      g_zswap.restore_lost++;
    }
    // .584: suspender los DEMAS hilos (opcional cfg zswap_suspend=1) durante
    // commit+copy del bloque para que nadie lea ceros ni pierda writes.
    HANDLE sh[256];
    const int sn = zs_suspend_others(sh, 256);
    if (sn >= 0) g_zswap.susp_ok++; else if (sn == -1) g_zswap.susp_fail++;
    uint32_t done = 0;
    for (; done < kZsPgPerBlk; ++done) {
      unsigned char* pg = blk + (size_t)done * kZsPage;
      void* r = VirtualAllocFromApp(pg, kZsPage, MEM_COMMIT, PAGE_READWRITE);
      if (!r) break;
      memcpy(pg, tmp + (size_t)done * kZsPage, kZsPage);
    }
    if (done < kZsPgPerBlk) {
      for (uint32_t k = 0; k < done; ++k)
        VirtualFree(blk + (size_t)k * kZsPage, kZsPage, MEM_DECOMMIT);
      if (sn > 0) zs_resume_others(sh, sn);
      return false;
    }
    if (sn > 0) zs_resume_others(sh, sn);
    if (sl) {
      const uint32_t rl = zs_round64(len);
      zs_pool_free_locked(pack, rl);
      g_zswap.pool_live -= rl;
      g_zswap.pool_blobs--;
      zs_tab_del((uint64_t)(uintptr_t)blk);
    }
    for (uint32_t k = 0; k < kZsPgPerBlk; ++k) {
      a->st[pb + k].store(0, std::memory_order_relaxed);
      a->cool[pb + k].store((uint8_t)(zswap_cool_sweeps > 255 ? 255 : zswap_cool_sweeps), std::memory_order_relaxed);
    }
    g_zswap.restores++;
    return true;
  }
  unsigned char* page = (unsigned char*)(uintptr_t)(a->base + ((uint64_t)pi << kZsShift));
  void* r = VirtualAllocFromApp(page, kZsPage, MEM_COMMIT, PAGE_READWRITE);
  if (!r) return false;
  a->st[pi].store(0, std::memory_order_relaxed);
  a->cool[pi].store((uint8_t)(zswap_cool_sweeps > 255 ? 255 : zswap_cool_sweeps), std::memory_order_relaxed);
  g_zswap.restores++;
  return true;
}

// ---------------------------------------------------------------------------
// VEH: (a) escrituras a paginas armadas (READONLY), (b) accesos a paginas
// zero o a cualquier pagina de un bloque comprimido.
// ---------------------------------------------------------------------------
inline LONG WINAPI zswap_veh(EXCEPTION_POINTERS* ep) {
  if (!ep || !ep->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
  if (ep->ExceptionRecord->ExceptionCode != STATUS_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
  if (ep->ExceptionRecord->NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
  if (ep->ExceptionRecord->ExceptionInformation[0] > 1) return EXCEPTION_CONTINUE_SEARCH;
  const uint64_t addr = (uint64_t)ep->ExceptionRecord->ExceptionInformation[1];
  const int n = g_zswap.arena_n.load(std::memory_order_acquire);
  ZsArena* a = nullptr;
  uint32_t pi = 0;
  for (int i = 0; i < n; ++i) {
    ZsArena* c = g_zswap.arenas[i];
    if (addr >= c->base && addr < c->base + c->resv) {
      a = c; pi = (uint32_t)((addr - c->base) >> kZsShift); break;
    }
  }
  if (!a || pi >= a->npages) return EXCEPTION_CONTINUE_SEARCH;
  if (g_zswap.owner_tid.load(std::memory_order_relaxed) == GetCurrentThreadId()) {
    g_zswap.dbg_self.fetch_add(1);
    return EXCEPTION_CONTINUE_SEARCH;
  }

  char lbuf[160];
  bool have_log = false;
  LONG rc = EXCEPTION_CONTINUE_SEARCH;
  g_zswap.mu.lock();
  const uint8_t s = a->st[pi].load(std::memory_order_relaxed);
  unsigned char* page = (unsigned char*)(uintptr_t)(a->base + ((uint64_t)pi << kZsShift));
  if (s == 1 || s == 2) {
    if (zs_restore_locked(a, pi)) {
      if (s == 1) g_zswap.faults_zero++; else g_zswap.faults_comp++;
      rc = EXCEPTION_CONTINUE_EXECUTION;
    } else {
      g_zswap.faults_fail++;
      snprintf(lbuf, sizeof(lbuf), "one-local: ZSWAP restore OOM page=%p state=%u (losing page)", page, (unsigned)s);
      have_log = true;
    }
  } else {
    const uint64_t w = pi >> 6, m = 1ull << (pi & 63);
    if (a->armed[w].load(std::memory_order_relaxed) & m) {
      a->armed[w].fetch_and(~m, std::memory_order_relaxed);
      MEMORY_BASIC_INFORMATION mbi{};
      if (!VirtualQuery((LPCVOID)page, &mbi, sizeof(mbi)) || !(mbi.State & MEM_COMMIT)) {
        g_zswap.faults_other++;
        rc = EXCEPTION_CONTINUE_SEARCH;
      } else {
        a->hot[w].fetch_or(m, std::memory_order_relaxed);
        DWORD old = 0;
        VirtualProtectFromApp(page, kZsPage, PAGE_READWRITE, &old);
        g_zswap.faults_armed++;
        rc = EXCEPTION_CONTINUE_EXECUTION;
      }
    } else {
      MEMORY_BASIC_INFORMATION mbi{};
      if (VirtualQuery((LPCVOID)page, &mbi, sizeof(mbi)) && (mbi.State & MEM_COMMIT) &&
          !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
          (mbi.Protect & 0xFFu) == PAGE_READONLY) {
        DWORD old = 0;
        if (VirtualProtectFromApp(page, kZsPage, PAGE_READWRITE, &old)) {
          g_zswap.faults_armed++;
          rc = EXCEPTION_CONTINUE_EXECUTION;
        } else {
          g_zswap.faults_other++;
        }
      } else if (VirtualQuery((LPCVOID)page, &mbi, sizeof(mbi)) && (mbi.State & MEM_COMMIT) &&
                 !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
        // .574: otro hilo restauro la pagina mientras esperabamos el mutex.
        g_zswap.faults_race++;
        rc = EXCEPTION_CONTINUE_EXECUTION;
      } else {
        g_zswap.faults_other++;
      }
    }
  }
  g_zswap.mu.unlock();
  if (have_log) trt_core_log(lbuf);
  return rc;
}

// ---------------------------------------------------------------------------
// registro de arenas (todas las que aparezcan en el scan)
// ---------------------------------------------------------------------------
inline ZsArena* zs_find_or_add(uint64_t base, uint64_t resv) {
  const int n = g_zswap.arena_n.load(std::memory_order_acquire);
  for (int i = 0; i < n; ++i)
    if (g_zswap.arenas[i]->base == base) return g_zswap.arenas[i];
  if (n >= 16) return nullptr;
  auto* a = new ZsArena();
  a->base = base;
  a->resv = resv;
  a->npages = (uint32_t)(resv >> kZsShift);
  a->st = std::make_unique<std::atomic<uint8_t>[]>(a->npages);
  for (uint32_t i = 0; i < a->npages; ++i) a->st[i].store(0, std::memory_order_relaxed);
  const size_t nw = (a->npages + 63) >> 6;
  a->armed = std::make_unique<std::atomic<uint64_t>[]>(nw);
  a->hot = std::make_unique<std::atomic<uint64_t>[]>(nw);
  a->cool = std::make_unique<std::atomic<uint8_t>[]>(a->npages);
  for (size_t i = 0; i < nw; ++i) {
    a->armed[i].store(0, std::memory_order_relaxed);
    a->hot[i].store(0, std::memory_order_relaxed);
  }
  for (uint32_t i = 0; i < a->npages; ++i) a->cool[i].store(0, std::memory_order_relaxed);
  g_zswap.arenas[n] = a;
  g_zswap.arena_n.store(n + 1, std::memory_order_release);
  return a;
}

// ---------------------------------------------------------------------------
// materializar un rango (kernel-bound buffers): restaura paginas/bloques
// zswap dentro de [buf, buf+size). Se llama desde trt_va_prepare_data_range.
// ---------------------------------------------------------------------------
inline int zswap_materialize_range(const void* buf, size_t size) {
  if (g_zswap.arena_n.load(std::memory_order_acquire) == 0 || !buf || !size) return 1;
  const uint64_t lo = (uint64_t)(uintptr_t)buf;
  const uint64_t hi = lo + size;
  const int n = g_zswap.arena_n.load(std::memory_order_acquire);
  for (int i = 0; i < n; ++i) {
    ZsArena* a = g_zswap.arenas[i];
    if (hi <= a->base || lo >= a->base + a->resv) continue;
    uint64_t s = (lo > a->base) ? lo : a->base;
    uint64_t e = (hi < a->base + a->resv) ? hi : (a->base + a->resv);
    uint32_t p0 = (uint32_t)((s - a->base) >> kZsShift);
    uint32_t p1 = (uint32_t)((e - a->base + kZsPage - 1) >> kZsShift);
    if (p1 > a->npages) p1 = a->npages;
    bool ok = true;
    g_zswap.mu.lock();
    for (uint32_t p = p0; p < p1; ++p) {
      // .579: paginas armadas READONLY -> el kernel no puede escribir en
      // READONLY: marcarlas hot y ponerlas RW antes de devolver el buffer.
      const uint64_t w = p >> 6, m = 1ull << (p & 63);
      if (a->armed[w].load(std::memory_order_relaxed) & m) {
        a->armed[w].fetch_and(~m, std::memory_order_relaxed);
        a->hot[w].fetch_or(m, std::memory_order_relaxed);
        unsigned char* pg = (unsigned char*)(uintptr_t)(a->base + ((uint64_t)p << kZsShift));
        DWORD old = 0;
        VirtualProtectFromApp(pg, kZsPage, PAGE_READWRITE, &old);
        g_zswap.mat_armed++;
      }
      const uint8_t stt = a->st[p].load(std::memory_order_relaxed);
      if (stt == 0) continue;
      if (!zs_restore_locked(a, p)) { ok = false; break; }
    }
    g_zswap.mu.unlock();
    if (!ok) return 0;
  }
  return 1;
}

// ---------------------------------------------------------------------------
// .576: olvidar el estado zswap de un rango (el guest lo decommitea/releasea).
// Sin esto, un bloque comprimido que el guest reusa mas tarde podria restaurar
// datos viejos encima de la memoria nueva -> corrupcion.
// ---------------------------------------------------------------------------
inline int zswap_forget_range(const void* buf, size_t size) {
  if (g_zswap.arena_n.load(std::memory_order_acquire) == 0 || !buf || !size) return 1;
  const uint64_t lo = (uint64_t)(uintptr_t)buf;
  const uint64_t hi = lo + size;
  const int n = g_zswap.arena_n.load(std::memory_order_acquire);
  g_zswap.mu.lock();
  for (int i = 0; i < n; ++i) {
    ZsArena* a = g_zswap.arenas[i];
    if (hi <= a->base || lo >= a->base + a->resv) continue;
    uint64_t s = (lo > a->base) ? lo : a->base;
    uint64_t e = (hi < a->base + a->resv) ? hi : (a->base + a->resv);
    uint32_t p0 = (uint32_t)((s - a->base) >> kZsShift);
    uint32_t p1 = (uint32_t)((e - a->base + kZsPage - 1) >> kZsShift);
    if (p1 > a->npages) p1 = a->npages;
    for (uint32_t p = p0; p < p1; ++p) {
      const uint64_t w = p >> 6, m = 1ull << (p & 63);
      if (a->armed[w].load(std::memory_order_relaxed) & m)
        a->armed[w].fetch_and(~m, std::memory_order_relaxed);
      if (a->hot[w].load(std::memory_order_relaxed) & m)
        a->hot[w].fetch_and(~m, std::memory_order_relaxed);
      const uint8_t stt = a->st[p].load(std::memory_order_relaxed);
      if (!stt) continue;
      if (stt == 2) {
        const uint32_t pb = p & ~(kZsPgPerBlk - 1);
        const bool full = (pb >= p0) && (pb + kZsPgPerBlk <= p1) &&
                          (pb + kZsPgPerBlk <= a->npages);
        if (!full) {
          // .578: el guest decommitea solo PARTE del bloque comprimido:
          // restaurar el bloque entero (no perder las otras paginas).
          zs_restore_locked(a, p);
          continue;
        }
        const uint64_t key = (uint64_t)(uintptr_t)(a->base + ((uint64_t)pb << kZsShift));
        ZsSlot* sl = zs_tab_find(key);
        if (sl) {
          const uint32_t rl = zs_round64(sl->len);
          zs_pool_free_locked(sl->pack, rl);
          g_zswap.pool_live -= rl;
          g_zswap.pool_blobs--;
          zs_tab_del(key);
        }
        for (uint32_t k = 0; k < kZsPgPerBlk; ++k) {
          const uint32_t q = pb + k;
          if (q < a->npages) {
            a->st[q].store(0, std::memory_order_relaxed);
            a->armed[q >> 6].fetch_and(~(1ull << (q & 63)), std::memory_order_relaxed);
            a->hot[q >> 6].fetch_and(~(1ull << (q & 63)), std::memory_order_relaxed);
          }
        }
        p = pb + kZsPgPerBlk - 1;
      } else {
        a->st[p].store(0, std::memory_order_relaxed);
      }
    }
  }
  g_zswap.mu.unlock();
  return 1;
}

// ---------------------------------------------------------------------------
// armado de la ventana (corre en el worker)
// ---------------------------------------------------------------------------
struct ZsExt { uint64_t ab, ar, es, el; };

inline void zs_arm(bool active) {
  auto& Z = g_zswap;
  static std::vector<ZsExt> exts;
  exts.clear();
  exts.reserve(2048);
  trt_va_zswap_scan([](void* ctx, unsigned long long ab, unsigned long long ar,
                       unsigned long long es, unsigned long long el) {
    static_cast<std::vector<ZsExt>*>(ctx)->push_back(ZsExt{ab, ar, es, el});
  }, &exts);
  for (const auto& e : exts) {
    if (zswap_skip_base && e.ab == zswap_skip_base) continue;
    zs_find_or_add(e.ab, e.ar);
  }
  const int n = Z.arena_n.load(std::memory_order_acquire);
  for (int i = 0; i < n; ++i) Z.st[i] = ZsCtx::AStat{};
  uint64_t mat = 0, armed = 0;
  {
  std::lock_guard<std::mutex> lk(Z.mu);
  for (const auto& e : exts) {
    ZsArena* a = nullptr;
    int ai = -1;
    for (int i = 0; i < n; ++i) if (Z.arenas[i]->base == e.ab) { a = Z.arenas[i]; ai = i; break; }
    if (!a || e.es < a->base || e.el == 0) continue;
    uint32_t p0 = (uint32_t)((e.es - a->base) >> kZsShift);
    uint32_t np = (uint32_t)(e.el >> kZsShift);
    if (p0 + np > a->npages) np = a->npages - p0;
    if (!np) continue;
    Z.st[ai].mat += (uint64_t)np * kZsPage;
    mat += (uint64_t)np * kZsPage;
    if (active) {
      // trozos de hasta 256 paginas (1 MiB); el guest puede decommitear paginas.
      uint32_t i = 0;
      while (i < np) {
        if (a->st[p0 + i].load(std::memory_order_relaxed) != 0) { ++i; continue; }
        uint32_t j = i;
        while (j < np && j - i < 256 && a->st[p0 + j].load(std::memory_order_relaxed) == 0) ++j;
        const uint32_t run = j - i;
        unsigned char* ptr = (unsigned char*)(uintptr_t)(a->base + ((uint64_t)(p0 + i) << kZsShift));
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery((LPCVOID)ptr, &mbi, sizeof(mbi)) && (mbi.State & MEM_COMMIT) &&
            mbi.RegionSize >= (SIZE_T)run * kZsPage &&
            !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
            ((mbi.Protect & 0xFFu) == PAGE_READWRITE || (mbi.Protect & 0xFFu) == PAGE_READONLY)) {
          DWORD old = 0;
          if (VirtualProtectFromApp(ptr, (SIZE_T)run * kZsPage, PAGE_READONLY, &old)) {
            for (uint32_t k = 0; k < run; ++k) {
              const uint32_t pi = p0 + i + k;
              a->armed[pi >> 6].fetch_or(1ull << (pi & 63), std::memory_order_relaxed);
            }
            Z.st[ai].armed_pg += run;
            armed += run;
          }
        }
        i = j;
      }
    } else {
      // censo: 1 de cada zswap_stride bloques de 64 KiB
      for (uint32_t i = 0; i + kZsPgPerBlk <= np; i += kZsPgPerBlk) {
        if ((i >> 4) % (zswap_stride ? zswap_stride : 16) != 0) continue;
        bool all0 = true;
        for (uint32_t k = 0; k < kZsPgPerBlk; ++k)
          if (a->st[p0 + i + k].load(std::memory_order_relaxed) != 0) { all0 = false; break; }
        if (!all0) continue;
        unsigned char* ptr = (unsigned char*)(uintptr_t)(a->base + ((uint64_t)(p0 + i) << kZsShift));
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery((LPCVOID)ptr, &mbi, sizeof(mbi)) || !(mbi.State & MEM_COMMIT) ||
            mbi.RegionSize < kZsBlock) continue;
        DWORD old = 0;
        if (!VirtualProtectFromApp(ptr, kZsBlock, PAGE_READONLY, &old)) continue;
        for (uint32_t k = 0; k < kZsPgPerBlk; ++k) {
          const uint32_t pi = p0 + i + k;
          a->armed[pi >> 6].fetch_or(1ull << (pi & 63), std::memory_order_relaxed);
        }
        Z.st[ai].armed_pg += kZsPgPerBlk;
        armed += kZsPgPerBlk;
      }
    }
  }
  Z.arm_priv = priv_mib();
  Z.arms++;
  Z.active = active;
  Z.phase = armed ? 1 : 0;
  Z.arm_tick = GetTickCount64();
  if (Z.phase == 0) Z.next_arm = Z.arm_tick + (uint64_t)zswap_sweep_s * 1000;
  }
  zs_logf("one-local: ZSWAP ARM seq=%u mode=%u priv=%llu arenas=%d exts=%zu mat=%lluM armed=%lluM stride=%u window_ms=%u sweep_s=%u codec=%u level=%u",
          Z.arms, active ? 2u : 1u, (unsigned long long)Z.arm_priv, n, exts.size(),
          (unsigned long long)(mat >> 20), (unsigned long long)(armed * kZsPage >> 20),
          zswap_stride, zswap_window_ms, zswap_sweep_s, zswap_codec, zswap_level);
}

// ---------------------------------------------------------------------------
// fin de ventana: limpia hot, pasa a procesar las paginas aun armadas
// ---------------------------------------------------------------------------
inline void zs_eval() {
  auto& Z = g_zswap;
  const int n = Z.arena_n.load(std::memory_order_acquire);
  uint64_t hot = 0, cold = 0;
  {
    std::lock_guard<std::mutex> lk(Z.mu);
    for (int i = 0; i < n; ++i) {
      ZsArena* a = Z.arenas[i];
      const size_t nw = (a->npages + 63) >> 6;
      for (size_t w = 0; w < nw; ++w) {
        const uint64_t h = a->hot[w].exchange(0, std::memory_order_relaxed);
        if (h) {
          const uint64_t hc = (uint64_t)__builtin_popcountll(h);
          hot += hc; Z.st[i].hot_pg += hc;
        }
        const uint64_t arm = a->armed[w].load(std::memory_order_relaxed);
        const uint64_t weird = arm & h;
        if (weird) a->armed[w].fetch_and(~weird, std::memory_order_relaxed);
        const uint64_t c = (uint64_t)__builtin_popcountll(arm & ~h);
        if (c) { cold += c; Z.st[i].cold_pg += c; }
      }
    }
    Z.proc_t0 = GetTickCount64();
    Z.phase = 2;
  }
  zs_logf("one-local: ZSWAP WINDOW-END seq=%u mode=%u hot=%lluM cold=%lluM",
          Z.arms, Z.active ? 2u : 1u,
          (unsigned long long)(hot * kZsPage >> 20), (unsigned long long)(cold * kZsPage >> 20));
}

// ---------------------------------------------------------------------------
// procesamiento (hilo dedicado): bloques de 64 KiB completos; bloques mixtos
// (con paginas hot/zero) caen a pagina suelta (zero->decommit como siempre).
// ---------------------------------------------------------------------------
inline void zs_fallback_pages(int ai, uint32_t p0, uint32_t p1) {
  auto& Z = g_zswap;
  ZsArena* a = Z.arenas[ai];
  for (uint32_t pi = p0; pi < p1; ++pi) {
    const uint64_t w = pi >> 6, m = 1ull << (pi & 63);
    if (!(a->armed[w].load(std::memory_order_relaxed) & m)) continue;
    unsigned char* page = (unsigned char*)(uintptr_t)(a->base + ((uint64_t)pi << kZsShift));
    Z.mu.lock();
    Z.owner_tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
    if (a->armed[w].load(std::memory_order_relaxed) & m) {
      a->armed[w].fetch_and(~m, std::memory_order_relaxed);
      if (a->st[pi].load(std::memory_order_relaxed) == 0) {
        if (a->cool[pi].load(std::memory_order_relaxed) > 0) {
          a->cool[pi].fetch_sub(1, std::memory_order_relaxed);
          DWORD old = 0; VirtualProtectFromApp(page, kZsPage, PAGE_READWRITE, &old);
          Z.st[ai].skipped++;
          Z.owner_tid.store(0, std::memory_order_relaxed);
          Z.mu.unlock();
          continue;
        }
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery((LPCVOID)page, &mbi, sizeof(mbi)) || !(mbi.State & MEM_COMMIT) ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
            (mbi.Protect & 0xFFu) != PAGE_READONLY) {
          Z.st[ai].skipped++;
        } else {
          memcpy(Z.io, page, kZsPage);
          bool zero = true;
          for (uint32_t k = 0; k < kZsPage; k += 8) {
            uint64_t v; memcpy(&v, Z.io + k, 8);
            if (v) { zero = false; break; }
          }
          if (zero) {
            Z.st[ai].zero_pg++;
            if (Z.active) {
              if (VirtualFree(page, kZsPage, MEM_DECOMMIT)) {
                a->st[pi].store(1, std::memory_order_relaxed);
                Z.st[ai].zero_free_pg++;
                Z.decommits++;
              } else {
                DWORD old = 0; VirtualProtectFromApp(page, kZsPage, PAGE_READWRITE, &old);
                Z.st[ai].skipped++;
              }
            } else {
              DWORD old = 0; VirtualProtectFromApp(page, kZsPage, PAGE_READWRITE, &old);
            }
          } else {
            Z.st[ai].nz_pg++;
            DWORD old = 0; VirtualProtectFromApp(page, kZsPage, PAGE_READWRITE, &old);
            Z.st[ai].skipped++;
          }
        }
      } else {
        DWORD old = 0; VirtualProtectFromApp(page, kZsPage, PAGE_READWRITE, &old);
      }
    }
    Z.owner_tid.store(0, std::memory_order_relaxed);
    Z.mu.unlock();
  }
}

inline void zs_process_block(int ai, uint32_t pi, uint32_t w, uint64_t mask) {
  auto& Z = g_zswap;
  ZsArena* a = Z.arenas[ai];
  unsigned char* blk = (unsigned char*)(uintptr_t)(a->base + ((uint64_t)pi << kZsShift));
  const bool active = Z.active;
  bool partial = false;
  Z.mu.lock();
  Z.owner_tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
  if ((a->armed[w].load(std::memory_order_relaxed) & mask) != mask) {
    partial = true;
  } else {
    a->armed[w].fetch_and(~mask, std::memory_order_relaxed);  // toma posesion del bloque
    bool cool_hit = false;
    for (uint32_t k = 0; k < kZsPgPerBlk; ++k)
      if (a->cool[pi + k].load(std::memory_order_relaxed) > 0) { cool_hit = true; break; }
    if (cool_hit) {
      for (uint32_t k = 0; k < kZsPgPerBlk; ++k)
        if (a->cool[pi + k].load(std::memory_order_relaxed) > 0)
          a->cool[pi + k].fetch_sub(1, std::memory_order_relaxed);
      DWORD old = 0; VirtualProtectFromApp(blk, kZsBlock, PAGE_READWRITE, &old);
      Z.st[ai].skipped += kZsPgPerBlk;
      Z.owner_tid.store(0, std::memory_order_relaxed);
      Z.mu.unlock();
      return;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery((LPCVOID)blk, &mbi, sizeof(mbi)) || !(mbi.State & MEM_COMMIT) ||
        mbi.RegionSize < kZsBlock || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
        (mbi.Protect & 0xFFu) != PAGE_READONLY) {
      Z.st[ai].skipped += kZsPgPerBlk;
    } else {
      memcpy(Z.io, blk, kZsBlock);
      const uint32_t blkcrc = zs_cksum(Z.io, kZsBlock);
      bool zero = true;
      for (uint32_t k = 0; k < kZsBlock; k += 8) {
        uint64_t v; memcpy(&v, Z.io + k, 8);
        if (v) { zero = false; break; }
      }
      if (zero) {
        Z.st[ai].zero_pg += kZsPgPerBlk;
        if (active) {
          if (VirtualFree(blk, kZsBlock, MEM_DECOMMIT)) {
            for (uint32_t k = 0; k < kZsPgPerBlk; ++k)
              a->st[pi + k].store(1, std::memory_order_relaxed);
            Z.st[ai].zero_free_pg += kZsPgPerBlk;
            Z.decommits += kZsPgPerBlk;
          } else {
            DWORD old = 0; VirtualProtectFromApp(blk, kZsBlock, PAGE_READWRITE, &old);
            Z.st[ai].skipped += kZsPgPerBlk;
          }
        } else {
          DWORD old = 0; VirtualProtectFromApp(blk, kZsBlock, PAGE_READWRITE, &old);
        }
      } else {
        Z.st[ai].nz_pg += kZsPgPerBlk;
        bool want = active;
        if (!active) want = (((Z.st[ai].nz_pg >> 4) & 7u) == 1u);  // censo: 1/8
        if (!want) {
          DWORD old = 0; VirtualProtectFromApp(blk, kZsBlock, PAGE_READWRITE, &old);
          Z.st[ai].skipped += kZsPgPerBlk;
        } else {
          const int clen = zs_comp_blk(Z.io, Z.co, (int)(kZsBlock + 4096));
          if (!active) {
            Z.st[ai].zsamp_pg += kZsPgPerBlk;
            Z.st[ai].zsamp_in += kZsBlock;
            Z.st[ai].zsamp_out += clen ? (uint64_t)clen : kZsBlock;
            DWORD old = 0; VirtualProtectFromApp(blk, kZsBlock, PAGE_READWRITE, &old);
          } else if (clen > 0) {
            if (!Z.tab) {
              const size_t cap_bytes = (size_t)zswap_pool_mb << 20;
              size_t want_n = cap_bytes / 1024;
              size_t c = 4096;
              while (c < want_n && c < (1u << 24)) c <<= 1;
              Z.tab = (ZsSlot*)VirtualAllocFromApp(nullptr, c * sizeof(ZsSlot),
                                                   MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
              if (Z.tab) { memset(Z.tab, 0, c * sizeof(ZsSlot)); Z.tab_cap = c; }
            }
            uint32_t pack = 0, outl = 0;
            const bool alloc_ok = Z.tab && zs_pool_alloc_locked((uint32_t)clen, pack, outl);
            if (alloc_ok && zs_tab_put((uint64_t)(uintptr_t)blk, pack, (uint32_t)clen, blkcrc)) {
              memcpy(Z.chunks[pack >> 22].p + (pack & 0x3fffffu), Z.co, clen);
              if (VirtualFree(blk, kZsBlock, MEM_DECOMMIT)) {
                for (uint32_t k = 0; k < kZsPgPerBlk; ++k)
                  a->st[pi + k].store(2, std::memory_order_relaxed);
                Z.st[ai].comp_pg += kZsPgPerBlk;
                Z.st[ai].comp_in += kZsBlock;
                Z.st[ai].comp_out += (uint64_t)clen;
                Z.pool_live += outl;
                Z.pool_blobs++;
                Z.decommits += kZsPgPerBlk;
              } else {
                zs_tab_del((uint64_t)(uintptr_t)blk);
                Z.pool_live -= outl;
                Z.pool_blobs--;
                zs_pool_free_locked(pack, outl);
                DWORD old = 0; VirtualProtectFromApp(blk, kZsBlock, PAGE_READWRITE, &old);
                Z.st[ai].skipped += kZsPgPerBlk;
              }
            } else {
              if (alloc_ok) zs_pool_free_locked(pack, outl);
              DWORD old = 0; VirtualProtectFromApp(blk, kZsBlock, PAGE_READWRITE, &old);
              Z.st[ai].nopool += kZsPgPerBlk;
            }
          } else {
            DWORD old = 0; VirtualProtectFromApp(blk, kZsBlock, PAGE_READWRITE, &old);
            Z.st[ai].skipped += kZsPgPerBlk;
          }
        }
      }
    }
  }
  Z.owner_tid.store(0, std::memory_order_relaxed);
  Z.mu.unlock();
  if (partial) zs_fallback_pages(ai, pi, pi + kZsPgPerBlk);
}

inline void zs_process_all() {
  auto& Z = g_zswap;
  const int n = Z.arena_n.load(std::memory_order_acquire);
  uint64_t blocks_tot = 0;
  for (int i = 0; i < n; ++i) blocks_tot += Z.arenas[i]->npages >> 4;
  uint64_t blocks_done = 0;
  uint64_t last_prog = GetTickCount64();
  for (int ai = 0; ai < n; ++ai) {
    ZsArena* a = Z.arenas[ai];
    const uint32_t nblk = a->npages >> 4;
    for (uint32_t bi = 0; bi < nblk; ++bi) {
      const uint32_t pi = bi << 4;
      const uint32_t w = pi >> 6;
      const uint64_t mask = 0xFFFFull << (pi & 63);
      const uint64_t bits = a->armed[w].load(std::memory_order_relaxed);
      if (!(bits & mask)) continue;
      if ((bits & mask) == mask) {
        bool allres = true;
        for (uint32_t k = 0; k < kZsPgPerBlk; ++k)
          if (a->st[pi + k].load(std::memory_order_relaxed) != 0) { allres = false; break; }
        if (allres) {
          ZsArena* a2 = Z.arenas[ai];
          unsigned char* blk = (unsigned char*)(uintptr_t)(a2->base + ((uint64_t)pi << kZsShift));
          (void)blk;
          // procesa el bloque (puede caer a fallback si otra pagina se toco antes del lock)
          // zs_process_block maneja el caso parcial internamente
          zs_process_block(ai, pi, w, mask);
          blocks_done++;
          const uint64_t now = GetTickCount64();
          if (now - last_prog >= 5000) {
            last_prog = now;
            uint64_t comp_in = 0, comp_out = 0, zfree = 0;
            for (int q = 0; q < n; ++q) {
              comp_in += Z.st[q].comp_in; comp_out += Z.st[q].comp_out; zfree += Z.st[q].zero_free_pg * kZsPage;
            }
            zs_logf("one-local: ZSWAP PROG seq=%u blocks=%llu/%llu pool_live=%lluM comp_in=%lluM comp_out=%lluM zero=%lluM ms=%llu",
                    Z.arms, (unsigned long long)blocks_done, (unsigned long long)blocks_tot,
                    (unsigned long long)(Z.pool_live >> 20), (unsigned long long)(comp_in >> 20),
                    (unsigned long long)(comp_out >> 20), (unsigned long long)(zfree >> 20),
                    (unsigned long long)(now - Z.proc_t0));
          }
          continue;
        }
      }
      zs_fallback_pages(ai, pi, pi + kZsPgPerBlk);
    }
    const uint32_t tail0 = nblk << 4;
    if (tail0 < a->npages) zs_fallback_pages(ai, tail0, a->npages);
  }
  Z.next_arm = Z.arm_tick + (uint64_t)zswap_sweep_s * 1000;
}

inline void zs_finish() {
  auto& Z = g_zswap;
  const int n = Z.arena_n.load(std::memory_order_acquire);
  uint64_t mat = 0, armed = 0, hot = 0, cold = 0, zero = 0, nz = 0, zfree = 0, cpg = 0, cin = 0,
           cout = 0, zsp = 0, zsin = 0, zsout = 0;
  for (int i = 0; i < n; ++i) {
    const auto& s = Z.st[i];
    if (!s.mat) continue;
    mat += s.mat; armed += s.armed_pg * kZsPage; hot += s.hot_pg * kZsPage; cold += s.cold_pg * kZsPage;
    zero += s.zero_pg * kZsPage; nz += s.nz_pg * kZsPage; zfree += s.zero_free_pg * kZsPage;
    cpg += s.comp_pg * kZsPage; cin += s.comp_in; cout += s.comp_out;
    zsp += s.zsamp_pg; zsin += s.zsamp_in; zsout += s.zsamp_out;
    zs_logf("one-local: ZSWAP CENSUS seq=%u mode=%u arena=0x%llx resv=%lluM mat=%lluM armed=%lluM hot=%lluM cold=%lluM cold_zero=%lluM cold_nz=%lluM zero_free=%lluM comp_pg=%llu comp_in=%lluM comp_out=%lluM zsamp_pg=%llu zsamp_out=%lluM skip=%llu nopool=%llu",
            Z.arms, Z.active ? 2u : 1u, (unsigned long long)Z.arenas[i]->base,
            (unsigned long long)(Z.arenas[i]->resv >> 20), (unsigned long long)(s.mat >> 20),
            (unsigned long long)(s.armed_pg * kZsPage >> 20), (unsigned long long)(s.hot_pg * kZsPage >> 20),
            (unsigned long long)(s.cold_pg * kZsPage >> 20), (unsigned long long)(s.zero_pg * kZsPage >> 20),
            (unsigned long long)(s.nz_pg * kZsPage >> 20), (unsigned long long)(s.zero_free_pg * kZsPage >> 20),
            (unsigned long long)s.comp_pg, (unsigned long long)(s.comp_in >> 20),
            (unsigned long long)(s.comp_out >> 20), (unsigned long long)s.zsamp_pg,
            (unsigned long long)(s.zsamp_out >> 20), (unsigned long long)s.skipped, (unsigned long long)s.nopool);
  }
  uint64_t est = 0;
  if (!Z.active && zsin) est = (nz >> 20) - (uint64_t)((double)(nz >> 20) * (double)zsout / (double)zsin);
  const uint64_t now = GetTickCount64();
  const uint64_t priv_now = priv_mib();
  zs_logf("one-local: ZSWAP TOTAL seq=%u mode=%u priv=%llu->%llu mat=%lluM armed=%lluM hot=%lluM cold=%lluM cold_zero=%lluM cold_nz=%lluM zero_freed=%lluM comp_pg=%llu comp_in=%lluM comp_out=%lluM est_free=%lluM pool_live=%lluM pool_alloc=%lluM/%uM blobs=%zu faults_armed=%llu rst_zero=%llu rst_comp=%llu lost=%llu fail=%llu other=%llu race=%llu mat_armed=%llu corrupt=%llu susp_ok=%llu susp_fail=%llu ms=%llu codec=%u level=%u",
          Z.arms, Z.active ? 2u : 1u, (unsigned long long)Z.arm_priv, (unsigned long long)priv_now,
          (unsigned long long)(mat >> 20), (unsigned long long)(armed >> 20),
          (unsigned long long)(hot >> 20), (unsigned long long)(cold >> 20),
          (unsigned long long)(zero >> 20), (unsigned long long)(nz >> 20),
          (unsigned long long)(zfree >> 20), (unsigned long long)(cpg >> kZsShift),
          (unsigned long long)(cin >> 20), (unsigned long long)(cout >> 20),
          (unsigned long long)est, (unsigned long long)(Z.pool_live >> 20),
          (unsigned long long)(Z.pool_bytes >> 20), zswap_pool_mb, Z.pool_blobs,
          (unsigned long long)Z.faults_armed, (unsigned long long)Z.faults_zero,
          (unsigned long long)Z.faults_comp, (unsigned long long)Z.restore_lost,
          (unsigned long long)Z.faults_fail, (unsigned long long)Z.faults_other,
          (unsigned long long)Z.faults_race, (unsigned long long)Z.mat_armed,
          (unsigned long long)Z.corrupt,
          (unsigned long long)Z.susp_ok, (unsigned long long)Z.susp_fail,
          (unsigned long long)(now - Z.proc_t0), zswap_codec, zswap_level);
}

// ---------------------------------------------------------------------------
// hilo dedicado del worker (prioridad baja): ARM -> ventana -> barrido
// ---------------------------------------------------------------------------
inline DWORD WINAPI zs_worker_proc(LPVOID) {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  auto& Z = g_zswap;
  Z.io = (unsigned char*)VirtualAllocFromApp(nullptr, kZsBlock, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  Z.co = (unsigned char*)VirtualAllocFromApp(nullptr, kZsBlock + 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  Z.lz_ht = (uint16_t*)VirtualAllocFromApp(nullptr, ((size_t)1 << kZsLzHtBits) * sizeof(uint16_t),
                                           MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  if (!Z.io || !Z.co || !Z.lz_ht) {
    zs_logf("one-local: ZSWAP worker alloc failed io=%p co=%p ht=%p", (void*)Z.io, (void*)Z.co, (void*)Z.lz_ht);
    return 0;
  }
  for (;;) {
    if (zswap_mode <= 0) { Sleep(100); continue; }
    const uint64_t now = GetTickCount64();
    if (Z.phase == 0) {
      if (now < Z.next_arm) { Sleep(30); continue; }
      if (zswap_high_mb && priv_mib() < zswap_high_mb) { Sleep(50); continue; }
      zs_arm(zswap_mode >= 2);
    } else if (Z.phase == 1) {
      if (now - Z.arm_tick < zswap_window_ms) { Sleep(20); continue; }
      zs_eval();
    } else if (Z.phase == 2) {
      zs_process_all();
      zs_finish();
      Z.phase = 0;
    } else {
      Z.phase = 0;
    }
  }
}

// tick desde el watchdog: solo arranca el VEH + hilo worker (una vez).
inline void zswap_tick() {
  if (zswap_mode <= 0) return;
  auto& Z = g_zswap;
  if (!Z.veh_on) {
    AddVectoredExceptionHandler(1, zswap_veh);
    Z.veh_on = true;
  }
  bool expect = false;
  if (Z.thread_started.compare_exchange_strong(expect, true, std::memory_order_acq_rel)) {
    HANDLE h = CreateThread(nullptr, 1u << 20, zs_worker_proc, nullptr, 0, nullptr);
    if (!h) {
      Z.thread_started.store(false, std::memory_order_release);
      zs_logf("one-local: ZSWAP CreateThread failed");
    }
  }
}

}  // namespace trt_one_s
