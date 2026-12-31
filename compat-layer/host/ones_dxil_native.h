#pragma once
// Native DXIL path for the console's D3D12 runtime.
// Technique from eanjohnson/greenhouse (docs/architecture/dxil-backporter.md,
// docs/writeups/sm66-on-a-65-driver.md): D3D12Core.dll's SM 5.1 ceiling is a
// patchable default, and the driver's DXIL back end (scdxil.dll) compiles
// DXIL <= 6.5 once brought up early and SC_DLL's import slots point at it.
// Reimplemented here from the published behaviour; no greenhouse code copied.
#include <windows.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include "ones_native_wave.h"
#include "../trt/thunk.h"
#include "../trt/ones_gpu.h"
#ifdef TIRAMISU_UWP_HOST
#include "host_log.h"
#endif

namespace trt_one_s {

inline int dxil_native = 0;  // sm51.cfg dxil_native=0/1/2
inline bool pso_cache = true;  // sm51.cfg psocache (LocalState\psocache.bin driver PSO blobs)
inline int pso_cache_mb = 128; // sm51.cfg psocache_mb (0 disables; file size cap in MiB)
inline bool dxil_cap = true;    // sm51.cfg dxil_cap   (D3D12Core SM cap patch master)
inline bool dxil_p1 = true;     // sm51.cfg dxil_p1    (P1: default SM 0x51 -> 0x66)
inline bool dxil_p2 = true;     // sm51.cfg dxil_p2    (P2: clamp 0x60085 -> 0x60065)
inline bool dxil_bed = true;   // sm51.cfg dxil_bed   (scdxil bring-up)
inline bool dxil_scdll = true; // sm51.cfg dxil_scdll (SC_DLL import patch)
inline bool harvest_missing = false; // sm51.cfg harvest (dump raw missing DXIL to LocalState\miss)
inline std::string skip_cs_refs; // sm51.cfg skip_cs_refs=ref[,ref] (diagnostic experiment)
inline bool skip_indirect = false; // sm51.cfg skip_indirect (diagnostic experiment)
inline bool skip_ctr = false; // sm51.cfg skip_ctr (diagnostic experiment)
inline bool stub_missing = false; // sm51.cfg stub_missing (diagnostic: substitute tiny SM5.1 stubs for untranslated shaders)
inline std::string skip_gfx_refs; // sm51.cfg skip_gfx_refs=ref[,ref]: force stub VS/PS for matching tags (diagnostic)
inline bool submit_trace = false; // sm51.cfg submit_trace (diagnostic: fence per ExecuteCommandLists)
inline std::string native_refs; // sm51.cfg native_refs=ref[,ref]: compile those CS via native SM6 toggle instead of catalog
// dxil_native=2 hybrid controls. Native-first needs the D3D12Core cap patch
// (device created at SM 6.6) so no per-PSO [device+0x224] toggle is needed.
inline bool native_wave_blacklist = true; // sm51.cfg native_wave_blacklist: route known Wave-op tags to catalog
inline bool native_fallback = true; // sm51.cfg native_fallback: catalog retry after a healthy-device native failure
inline unsigned native_max_sm = 0x65; // sm51.cfg native_max_sm: scdxil supports DXIL <= 6.5
inline std::string native_blacklist; // sm51.cfg native_blacklist=ref[,ref] (extra tags routed to catalog)
// .392 measured 4.33/6 cores used with parallel=2 (0.84 main + 3.5 workers)
// on the UWP game envelope (4 exclusive + 2 shared CPUs); 4 fills the two
// shared cores without oversubscribing newbe scratch. 6 only if CPU <5 cores.
inline int native_parallel = 4; // sm51.cfg native_parallel=1..8: max concurrent native DXIL creates
inline unsigned pso_timeout_ms_override = 0; // .551 sm51.cfg native_timeout_ms (0 = default)
// lazy_pso: la biblioteca de PSOs del juego (Building Shaders) pide decenas de
// miles de Create*PipelineState con DXIL nativo. En vez de compilarlos todos
// con newbe (serializado en el driver, ~2.6 s medio -> horas), se crea ya un
// PSO placeholder con los stubs SM5.1 (ms) y se guarda el descriptor original;
// el primer bind (SetPipelineState/Reset/ClearState) compila el PSO real.
inline bool lazy_pso = false;      // sm51.cfg lazy_pso=1
inline unsigned lazy_pso_mb = 256; // sm51.cfg lazy_pso_mb: presupuesto de descriptores diferidos
// Contained SEH faults per boot: isolated per tag, native-first stays alive
// until this many distinct faults (d3d12_trace consults the counter).
inline std::atomic<unsigned> native_seh_count{0};
inline constexpr unsigned native_seh_limit = 6;
// Worker timeout/fault flag. d3d12_trace.h raises it with exchange(true) on
// any compile timeout/SEH and checks load() before queueing native work. The
// old permanent bool stranded native-first on catalog/stub for the whole boot
// after one incident; a cooldown window drains the in-flight workers and lets
// fresh tags reach newbe again (the failed tags stay blocked per-tag in the
// blacklist). Once native_seh_count reaches native_seh_limit the abort is
// permanent for the boot: that many contained faults means newbe is unstable.
struct NativeAbortFlag {
  std::atomic<int64_t> until_ms{0};
  static int64_t now_ms() { return static_cast<int64_t>(GetTickCount64()); }
  static int64_t cooldown_ms() {
    static const int64_t v = []() -> int64_t {
      long ms = 0;
      const char* s = getenv("TRT_NATIVE_ABORT_COOLDOWN_MS");
      if (s && *s) ms = strtol(s, nullptr, 10);
      if (ms <= 0) ms = 30000;
      if (ms > 600000) ms = 600000;
      return static_cast<int64_t>(ms);
    }();
    return v;
  }
  bool load(std::memory_order = std::memory_order_seq_cst) const {
    const int64_t u = until_ms.load(std::memory_order_acquire);
    if (u == 0) return false;
    if (native_seh_count.load(std::memory_order_relaxed) >= native_seh_limit) return true;
    return now_ms() < u;
  }
  bool exchange(bool v, std::memory_order = std::memory_order_seq_cst) {
    const bool prev = load();
    if (v) {
      const int64_t now = now_ms();
      const int64_t u = until_ms.load(std::memory_order_relaxed);
      if (u == 0 || now >= u) until_ms.store(now + cooldown_ms(), std::memory_order_release);
    } else {
      until_ms.store(0, std::memory_order_release);
    }
    return prev;
  }
  void store(bool v, std::memory_order = std::memory_order_seq_cst) { exchange(v); }
};
inline NativeAbortFlag native_abort; // worker timeout/fault: native cooldown window
inline bool dxil_cap_ok = false;
inline int dxil_cap_p1_hits = 0, dxil_cap_p2_hits = 0;
inline std::atomic<bool> dxil_device_sm66{false};
inline std::atomic<uint32_t> native_pick_count{0}, native_route_count{0}, native_fail_count{0}, native_fallback_count{0};

inline void dxil_log(const char* msg) { trt_core_log(msg); }

// Caps concurrent newbe/scdxil compilations (driver is fragile/slow under
// parallel load). Catalog SM5.1 creates bypass the gate.
struct NativeCompileGate {
  std::mutex mu;
  std::condition_variable cv;
  int active = 0;
  // Returns false when native_abort was raised while waiting: callers must
  // stop queueing native work immediately instead of waiting for a slot.
  // The timed wait also re-checks after the abort cooldown expires.
  bool acquire() {
    std::unique_lock<std::mutex> lk(mu);
    int lim = native_parallel;
    if (lim < 1) lim = 1;
    if (lim > 8) lim = 8;
    for (;;) {
      if (native_abort.load(std::memory_order_relaxed)) return false;
      if (active < lim) {
        ++active;
        return true;
      }
      cv.wait_for(lk, std::chrono::milliseconds(50));
    }
  }
  void release() {
    {
      std::lock_guard<std::mutex> lk(mu);
      --active;
    }
    cv.notify_one();
  }
  void wake_all() { cv.notify_all(); }
};
inline NativeCompileGate& native_compile_gate() {
  static NativeCompileGate g;
  return g;
}
struct NativeCompileHold {
  bool held = false;
  bool aborted = false;
  explicit NativeCompileHold(bool on) {
    if (on) {
      held = native_compile_gate().acquire();
      aborted = !held;
    }
  }
  ~NativeCompileHold() {
    if (held) native_compile_gate().release();
  }
  NativeCompileHold(const NativeCompileHold&) = delete;
  NativeCompileHold& operator=(const NativeCompileHold&) = delete;
};

// Per-PSO [device+0x224]=0x66 toggle is only valid when D3D12Core was brought
// up with the SM cap patch (P1 default SM + P2 DDI clamp). With dxil_cap=0 /
// catalog-first mode the device keeps SM5.1, and the raw Create*PipelineState
// rejects the toggled value immediately (E_INVALIDARG, ms=0) while the
// unsynchronized write races every other D3D12 call on the device. Mode 1
// hybrid must therefore stay on catalog/stub unless the device is SM6.6.
inline bool dxil_toggle_ok() { return dxil_cap_ok; }
inline bool dxil_native_device_ready() {
  return dxil_device_sm66.load(std::memory_order_acquire) || dxil_cap_ok;
}

// Native-first is only valid when the device actually came up at SM 6.6.
// Otherwise degrade to catalog-first + per-PSO toggle (mode 1) for safety.
inline int dxil_native_effective() {
  if (dxil_native <= 0) return 0;
  if (dxil_native == 1) return 1;
  if (dxil_cap_ok && dxil_device_sm66.load(std::memory_order_acquire)) return 2;
  static std::atomic<unsigned> once{0};
  if (once.fetch_add(1) < 4) {
    char m[176];
    snprintf(m, sizeof(m), "one-local: native mode %d degraded to 1 (cap_ok=%d device_sm66=%d)",
             dxil_native, dxil_cap_ok ? 1 : 0, dxil_device_sm66.load() ? 1 : 0);
    dxil_log(m);
  }
  return 1;
}

inline bool native_ref_has(const std::string& list, const char* tag8) {
  if (!tag8 || list.size() < 8) return false;
  auto ishex = [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
  };
  // Accept both "tag|tag|" and contiguous 8-hex token runs.
  size_t i = 0;
  while (i < list.size()) {
    if (!ishex(list[i])) {
      ++i;
      continue;
    }
    const size_t st = i;
    while (i < list.size() && ishex(list[i])) ++i;
    const size_t len = i - st;
    for (size_t off = 0; off + 8 <= len; off += 8)
      if (list.compare(st + off, 8, tag8) == 0) return true;
  }
  return false;
}

inline std::mutex& native_bl_mu() { static std::mutex m; return m; }
inline std::string& native_bl_loaded() { static std::string s; return s; }
inline std::string& native_bl_hard() { static std::string s; return s; }
// Tags that failed in this boot for any reason (fail/timeout/seh/stub): never
// sent back to newbe until the process restarts. File entries from an older
// boot stay Soft (catalog first).
inline std::string& native_bl_boot() { static std::string s; return s; }
inline std::string native_bl_path() {
#ifdef TIRAMISU_UWP_HOST
  const std::string& ls = longan::log_local_state();
  // v2: only deterministic crashes are persisted. v1 from the catalog-first
  // runs held cascade stubs that would force stubs over native compiles.
  if (!ls.empty()) return ls + "\\native_blacklist2.txt";
#endif
  return "native_blacklist2.txt";
}

inline bool native_bl_reason_is(const char* line, const char* want) {
  // Reason token follows the 8-hex tag (e.g. "3963995e seh" or "0x... stub").
  const char* p = line;
  while (*p == ' ' || *p == '\t') ++p;
  int n = 0;
  while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') { ++p; ++n; }
  if (n < 8) return false;
  while (*p == ' ' || *p == '\t') ++p;
  const char* r = p;
  while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') ++p;
  const size_t len = static_cast<size_t>(p - r);
  const size_t wl = strlen(want);
  return len == wl && _strnicmp(r, want, wl) == 0;
}

inline bool native_bl_reason_hard(const char* line) {
  // .540: "timeout" ya no es permanente. Los timeouts de .520/.530 salieron de
  // la cola envenenada tras un SEH (cpu_ms=0) y dejaron tags baratos (p.ej.
  // PS 567cb8c1) ruteados a catálogo para siempre; mezclado con un VS nativo
  // eso daba 80070057 por PSO. Sólo seh/crash son deterministas.
  return native_bl_reason_is(line, "seh") || native_bl_reason_is(line, "crash");
}

inline std::string& native_bl_stub() { static std::string s; return s; }
inline std::atomic<unsigned>& stub_bl_count() { static std::atomic<unsigned> n{0}; return n; }

inline void native_blacklist_load() {
  static std::once_flag once;
  std::call_once(once, []() {
    const std::string path = native_bl_path();
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return;
    std::lock_guard<std::mutex> lk(native_bl_mu());
    std::string& s = native_bl_loaded();
    std::string& hard = native_bl_hard();
    char line[256];
    size_t ntags = 0, nhard = 0;
    while (fgets(line, sizeof(line), f)) {
      const unsigned char* p = reinterpret_cast<const unsigned char*>(line);
      while (*p == ' ' || *p == '\t') ++p;
      bool ok = true;
      char tb[9] = {};
      for (int i = 0; i < 8; ++i) {
        const char c = static_cast<char>(p[i]);
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
          ok = false;
          break;
        }
        tb[i] = (c >= 'A' && c <= 'F') ? static_cast<char>(c - 'A' + 'a') : c;
      }
      if (!ok) continue;
      const char nx = static_cast<char>(p[8]);
      if (nx && nx != ' ' && nx != '\t' && nx != '\r' && nx != '\n' && nx != '#') continue;
      // Stub blocks are per-boot runtime state only: a tag stubbed by an
      // older boot must never mask a shader native can compile now.
      if (native_bl_reason_is(line, "stub")) continue;
      // .540: timeout entries written by the poisoned .520/.530 gate are inert.
      if (native_bl_reason_is(line, "timeout")) continue;
      const std::string needle = std::string(tb) + "|";
      if (s.find(needle) == std::string::npos) {
        s += needle;
        ++ntags;
      }
      if (native_bl_reason_hard(line) && hard.find(needle) == std::string::npos) {
        hard += needle;
        ++nhard;
      }
    }
    fclose(f);
    if (ntags || nhard) {
      char m[160];
      snprintf(m, sizeof(m), "one-local: native blacklist2 loaded tags=%zu hard=%zu", ntags, nhard);
      dxil_log(m);
    }
  });
}

inline void native_blacklist_persist(uint32_t tag, const char* reason) {
  native_blacklist_load();
  // .540: sólo seh/crash se persisten; un timeout (cola bloqueada por otro
  // fault) bloquea el tag en este boot pero se reintenta en el siguiente.
  const bool hard = reason && (_stricmp(reason, "seh") == 0 || _stricmp(reason, "crash") == 0);
  const bool stub = reason && _stricmp(reason, "stub") == 0;
  char tb[9];
  snprintf(tb, sizeof(tb), "%08x", tag);
  const std::string needle = std::string(tb) + "|";
  bool added = false, persist = false;
  {
    std::lock_guard<std::mutex> lk(native_bl_mu());
    if (native_bl_boot().find(needle) == std::string::npos) native_bl_boot() += needle;
    if (stub) {
      std::string& st = native_bl_stub();
      if (st.find(needle) == std::string::npos) {
        st += needle;
        stub_bl_count().fetch_add(1, std::memory_order_release);
        added = true;
      }
    } else {
      // Every non-stub failure blocks the tag for the rest of the boot, so a
      // failed tag is never sent to newbe again.
      std::string& s = native_bl_loaded();
      if (s.find(needle) == std::string::npos) {
        s += needle;
        added = true;
      }
      // Only seh/crash/timeout survive a reboot. fail/abort state stays in
      // memory so the next boot (or fixed build) can retry.
      if (hard) {
        std::string& h = native_bl_hard();
        if (h.find(needle) == std::string::npos) {
          h += needle;
          added = true;
          persist = true;
        }
      }
    }
  }
  if (persist) {
    static std::mutex file_mu;
    std::lock_guard<std::mutex> lk(file_mu);
    const std::string path = native_bl_path();
    if (FILE* f = fopen(path.c_str(), "a")) {
      fprintf(f, "%08x %s\n", tag, reason ? reason : "crash");
      fclose(f);
    }
  }
  if (!added) return;
  static std::atomic<unsigned> logs{0};
  if (logs.fetch_add(1) < 64) {
    char m[192];
    snprintf(m, sizeof(m), "one-local: native blacklist +%08x reason=%s%s", tag,
             reason ? reason : "fail", persist ? "" : " runtime");
    dxil_log(m);
  }
}

inline bool stub_tag_blocked(uint32_t tag) {
  native_blacklist_load();  // fill persisted stub entries before the count gate
  if (stub_bl_count().load(std::memory_order_acquire) == 0) return false;
  char tb[9];
  snprintf(tb, sizeof(tb), "%08x", tag);
  std::lock_guard<std::mutex> lk(native_bl_mu());
  return native_ref_has(native_bl_stub(), tb);
}

// Hard = never send to newbe (deterministic crash/unsupported). Soft = prefer
// catalog and stay there (failed tags are never retried native).
enum class NativeBlock { Allow, Soft, Hard };

// Tags whose catalog SM5.1 translation also faults newbe on an SM6.6 device
// (0a03a696: CS 15248->62612 SEH on every create in .389b; ea3d7dad is the
// same family). Native-first with stubs on goes straight to the stage stub.
inline bool native_tag_force_stub(uint32_t tag) {
  return tag == 0x0a03a696u || tag == 0xea3d7dadu;
}

inline NativeBlock native_tag_block(uint32_t tag, unsigned sm, const char** why = nullptr) {
  char tb[9];
  snprintf(tb, sizeof(tb), "%08x", tag);
  if (tag == 0xfdcbb54du || tag == 0xcddfc901u) {
    if (why) *why = "poison";
    return NativeBlock::Hard;
  }
  // Deterministic newbe/scdxil null-deref (newbe+0x8ecb3, 49 8b 08, r8=0)
  // reproduced on the 27108-byte CS 3963995e (.332-.336/.359/.387b), on the
  // .388 graphics pair f20df5fc/0e6cc934, and the .389b CS pair
  // 0a03a696/ea3d7dad. All have catalog SM5.1 translations, so routing them
  // to the catalog is safe (0a03a696 is additionally stubbed in mode 2).
  // .392 gfx pair 71e5587d/fbd19fca: SEH in newbe.DLL (0xc0000005, cmp [rcx],0
  // rcx=...ff000) at 59 min. Both tags have SM5.1 catalog entries; they stay
  // hard-blocked here so even a fresh LocalState never sends them to newbe.
  if (tag == 0x3963995eu || tag == 0xf20df5fcu || tag == 0x0e6cc934u ||
      tag == 0x0a03a696u || tag == 0xea3d7dadu ||
      tag == 0x71e5587du || tag == 0xfbd19fcau) {
    if (why) *why = "crash";
    return NativeBlock::Hard;
  }
  if (sm > native_max_sm) {
    if (why) *why = "sm";
    return NativeBlock::Hard;
  }
  if (native_wave_blacklist) {
    for (unsigned i = 0; i < kNativeWaveTagCount; ++i) {
      if (strcmp(kNativeWaveTags[i], tb) == 0) {
        if (why) *why = "wave";
        return NativeBlock::Hard;
      }
    }
  }
  if (native_ref_has(native_blacklist, tb)) {
    if (why) *why = "cfg";
    return NativeBlock::Hard;
  }
  native_blacklist_load();
  {
    std::lock_guard<std::mutex> lk(native_bl_mu());
    if (native_ref_has(native_bl_hard(), tb)) {
      if (why) *why = "crash";
      return NativeBlock::Hard;
    }
    if (native_ref_has(native_bl_boot(), tb)) {
      if (why) *why = "failed";
      return NativeBlock::Hard;
    }
    if (native_ref_has(native_bl_loaded(), tb)) {
      if (why) *why = "persisted";
      return NativeBlock::Soft;
    }
  }
  return NativeBlock::Allow;
}

inline bool native_tag_blocked(uint32_t tag, unsigned sm, const char** why = nullptr) {
  return native_tag_block(tag, sm, why) != NativeBlock::Allow;
}

inline void native_stats_log(const char* why) {
  char m[224];
  snprintf(m, sizeof(m), "one-local: native stats %s picks=%u routed=%u fail=%u fallback=%u seh=%u",
           why ? why : "?", native_pick_count.load(), native_route_count.load(),
           native_fail_count.load(), native_fallback_count.load(),
           native_seh_count.load(std::memory_order_relaxed));
  dxil_log(m);
}

inline void native_log_pick(unsigned stage, uint32_t tag, unsigned sm, size_t len) {
  const uint32_t n = native_pick_count.fetch_add(1) + 1;
  if (n <= 256) {
    char m[192];
    snprintf(m, sizeof(m),
             "one-local: native pick stage=%u ref=%08x sm=%02x bytes=%llu",
             stage, tag, sm, static_cast<unsigned long long>(len));
    dxil_log(m);
  } else if (n == 512 || n == 1024 || n == 2048 || n == 4096 || (n % 4096) == 0) {
    native_stats_log("pick");
  }
}

inline void native_log_routed(unsigned stage, uint32_t tag, unsigned sm, size_t len,
                              const char* why) {
  const uint32_t n = native_route_count.fetch_add(1) + 1;
  if (n <= 256) {
    char m[208];
    snprintf(m, sizeof(m),
             "one-local: native -> catalog stage=%u ref=%08x sm=%02x bytes=%llu reason=%s",
             stage, tag, sm, static_cast<unsigned long long>(len), why ? why : "?");
    dxil_log(m);
  } else if (n == 512 || n == 1024 || n == 2048 || n == 4096 || (n % 4096) == 0) {
    native_stats_log("route");
  }
}

inline void native_log_fail(unsigned stage, uint32_t tag, unsigned sm, HRESULT hr,
                            HRESULT removed, const char* why) {
  const uint32_t n = native_fail_count.fetch_add(1) + 1;
  if (n <= 96) {
    char m[224];
    snprintf(m, sizeof(m),
             "one-local: native fail stage=%u ref=%08x sm=%02x hr=%08lx removed=%08lx reason=%s",
             stage, tag, sm, static_cast<unsigned long>(hr),
             static_cast<unsigned long>(removed), why ? why : "?");
    dxil_log(m);
  }
}

inline void native_log_fallback(bool ok, unsigned stage, uint32_t tag_a, uint32_t tag_b,
                                HRESULT hr, const char* why) {
  const uint32_t n = native_fallback_count.fetch_add(1) + 1;
  if (n <= 96) {
    char m[224];
    if (stage == 5)
      snprintf(m, sizeof(m), "one-local: native fallback %s cs=%08x hr=%08lx reason=%s",
               ok ? "ok" : "fail", tag_a, static_cast<unsigned long>(hr),
               why ? why : "?");
    else if (stage == 0 || stage == 1)
      snprintf(m, sizeof(m),
               "one-local: native fallback %s vs=%08x ps=%08x hr=%08lx reason=%s",
               ok ? "ok" : "fail", tag_a, tag_b, static_cast<unsigned long>(hr),
               why ? why : "?");
    else
      snprintf(m, sizeof(m), "one-local: native fallback %s stream hr=%08lx reason=%s",
               ok ? "ok" : "fail", static_cast<unsigned long>(hr), why ? why : "?");
    dxil_log(m);
  }
  if (!ok) native_stats_log("fallback-fail");
}

inline int dxil_scan_patch(HMODULE mod, const char* what,
                           const unsigned char* pat, int patLen,
                           const unsigned char* rep, int repLen, int repAt) {
  if (!mod) return 0;
  auto* dos = (IMAGE_DOS_HEADER*)mod;
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
  auto* nt = (IMAGE_NT_HEADERS64*)((unsigned char*)mod + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
  auto* sec = IMAGE_FIRST_SECTION(nt);
  int hits = 0;
  for (unsigned s = 0; s < nt->FileHeader.NumberOfSections; ++s, ++sec) {
    if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
    unsigned char* p = (unsigned char*)mod + sec->VirtualAddress;
    size_t len = sec->Misc.VirtualSize;
    if (len < (size_t)patLen) continue;
    for (size_t i = 0; i + (size_t)patLen <= len; ++i) {
      if (p[i] != pat[0] || memcmp(p + i, pat, (size_t)patLen) != 0) continue;
      unsigned char* site = p + i + repAt;
      DWORD old = 0;
      if (!VirtualProtect(site, (SIZE_T)repLen, PAGE_EXECUTE_READWRITE, &old)) {
        char m[160];
        snprintf(m, sizeof(m), "DXILCAP %s VirtualProtect failed err=%08lx",
                 what, (unsigned long)GetLastError());
        dxil_log(m);
        continue;
      }
      memcpy(site, rep, (size_t)repLen);
      DWORD tmp = 0;
      VirtualProtect(site, (SIZE_T)repLen, old, &tmp);
      FlushInstructionCache(GetCurrentProcess(), site, (SIZE_T)repLen);
      ++hits;
    }
  }
  return hits;
}

// Raise D3D12Core's shader-model default/clamp to SM 6.6 (0x66 / DDI 0x60065).
// Patterns are instruction encodings, not RVAs, so a console update that moves
// the function still matches (and a mismatch is logged, never guessed).
inline void dxil_patch_cap() {
  if (dxil_cap_ok) return;
  static bool done = false;
  if (done) return;
  // Hybrid catalog-first (mode 1) must keep the device at SM 5.1: with the
  // SM 6.6 cap the UMD also sends catalog SM5.1 PSOs through the newbe path
  // (.389b: SEH on a 62 KB translated CS), which is slow and fragile. Mode 1
  // reaches native only for catalog misses via the per-PSO toggle.
  if (dxil_native == 1) {
    done = true;
    dxil_log("DXILCAP skipped: catalog-first mode keeps device SM5.1");
    return;
  }
  HMODULE core = GetModuleHandleW(L"D3D12Core.dll");
  if (!core) core = LoadLibraryW(L"D3D12Core.dll");
  if (!core) {
    // D3D12Core may not be loaded yet on first call: retry before device
    // creation instead of sealing the failure permanently (log capped).
    static std::atomic<unsigned> tries{0};
    if (tries.fetch_add(1) < 4) dxil_log("DXILCAP no D3D12Core -- will retry");
    return;
  }
  done = true;
  // P1: mov dword ptr [rcx+0x104], 0x51  ->  ..., 0x66
  const unsigned char p1[10] = {0xC7, 0x81, 0x04, 0x01, 0x00, 0x00, 0x51, 0x00, 0x00, 0x00};
  const unsigned char r1[4] = {0x66, 0x00, 0x00, 0x00};
  int n1 = 0, n2 = 0;
  if (dxil_p1) n1 = dxil_scan_patch(core, "P1default", p1, 10, r1, 4, 6);
  // P2: mov eax, 0x60085 ; cmp r14d, eax ; cmovl eax, r14d
  //  -> mov eax, 0x60065 ; cmp r14d, eax ; nop dword ptr [rax]
  const unsigned char p2[12] = {0xB8, 0x85, 0x00, 0x06, 0x00, 0x44, 0x3B, 0xF0,
                                0x41, 0x0F, 0x4C, 0xC6};
  const unsigned char r2[11] = {0x65, 0x00, 0x06, 0x00, 0x44, 0x3B, 0xF0,
                                0x0F, 0x1F, 0x40, 0x00};
  if (dxil_p2) n2 = dxil_scan_patch(core, "P2clamp", p2, 12, r2, 11, 1);
  dxil_cap_p1_hits = n1;
  dxil_cap_p2_hits = n2;
  dxil_cap_ok = (!dxil_p1 || n1 > 0) && (!dxil_p2 || n2 > 0) && (n1 + n2 > 0);
  char m[192];
  snprintf(m, sizeof(m), "DXILCAP D3D12Core=%p P1=%d P2=%d ok=%d", (void*)core, n1, n2,
           dxil_cap_ok ? 1 : 0);
  dxil_log(m);
  if (!dxil_cap_ok)
    dxil_log("DXILCAP pattern mismatch: native mode 2 will degrade to mode 1");
}

inline FARPROC dxil_export(HMODULE mod, const char* name) {
  if (!mod || !name) return nullptr;
  auto* base = (unsigned char*)mod;
  auto* dos = (IMAGE_DOS_HEADER*)base;
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
  auto* nt = (IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) return nullptr;
  auto& d = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
  if (!d.Size) return nullptr;
  auto* ed = (IMAGE_EXPORT_DIRECTORY*)(base + d.VirtualAddress);
  DWORD* fns = (DWORD*)(base + ed->AddressOfFunctions);
  DWORD rva = 0;
  if (!HIWORD(name)) {
    DWORD i = (DWORD)(ULONG_PTR)name - ed->Base;
    if (i < ed->NumberOfFunctions) rva = fns[i];
  } else {
    DWORD* nms = (DWORD*)(base + ed->AddressOfNames);
    WORD* ord = (WORD*)(base + ed->AddressOfNameOrdinals);
    for (DWORD i = 0; i < ed->NumberOfNames; ++i) {
      if (strcmp((const char*)(base + nms[i]), name) == 0) {
        rva = fns[ord[i]];
        break;
      }
    }
  }
  if (!rva) return nullptr;
  return (FARPROC)(base + rva);
}

inline BOOL dxil_call_dllmain(void* entry, void* base) {
  using DllMainFn = BOOL(WINAPI*)(HINSTANCE, DWORD, LPVOID);
  BOOL r = FALSE;
  __try { r = ((DllMainFn)entry)((HINSTANCE)base, DLL_PROCESS_ATTACH, nullptr); }
  __except (EXCEPTION_EXECUTE_HANDLER) { r = FALSE; }
  return r;
}

// Map a DLL image ourselves: no loader lock, no dependency resolution through
// the app container's loader (which is what makes scdxil's DllMain fail).
inline HMODULE dxil_selfmap(const wchar_t* path) {
  char utf8[MAX_PATH * 4] = {};
  int n8 = WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8, sizeof(utf8), nullptr, nullptr);
  if (n8 <= 0) {
    dxil_log("SELFMAP path convert failed");
    return nullptr;
  }
  FILE* f = fopen(utf8, "rb");
  if (!f) {
    dxil_log("SELFMAP open failed");
    return nullptr;
  }
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (sz < 0x200 || sz > 64 * 1024 * 1024) {
    fclose(f);
    dxil_log("SELFMAP bad size");
    return nullptr;
  }
  std::vector<unsigned char> file((size_t)sz);
  size_t got = fread(file.data(), 1, file.size(), f);
  fclose(f);
  if (got != file.size()) {
    dxil_log("SELFMAP read failed");
    return nullptr;
  }
  auto* dos = (IMAGE_DOS_HEADER*)file.data();
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
  auto* nt = (IMAGE_NT_HEADERS64*)(file.data() + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE ||
      nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
    dxil_log("SELFMAP not PE64");
    return nullptr;
  }
  const size_t imageSize = nt->OptionalHeader.SizeOfImage;
  auto* base = (unsigned char*)VirtualAlloc(nullptr, imageSize,
                                            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  if (!base) {
    dxil_log("SELFMAP VirtualAlloc failed");
    return nullptr;
  }
  memcpy(base, file.data(), nt->OptionalHeader.SizeOfHeaders);
  auto* sec = IMAGE_FIRST_SECTION(nt);
  for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
    if (!sec->SizeOfRawData || !sec->PointerToRawData) continue;
    size_t n = sec->SizeOfRawData;
    if (sec->Misc.VirtualSize && n > sec->Misc.VirtualSize) n = sec->Misc.VirtualSize;
    if (sec->VirtualAddress + n > imageSize) continue;
    memcpy(base + sec->VirtualAddress, file.data() + sec->PointerToRawData, n);
  }
  // Base relocations.
  const uintptr_t delta = (uintptr_t)base - (uintptr_t)nt->OptionalHeader.ImageBase;
  if (delta) {
    auto& rel = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    if (rel.VirtualAddress && rel.Size) {
      auto* blk = (IMAGE_BASE_RELOCATION*)(base + rel.VirtualAddress);
      auto* end = (unsigned char*)blk + rel.Size;
      while ((unsigned char*)blk + sizeof(IMAGE_BASE_RELOCATION) <= end &&
             blk->SizeOfBlock >= sizeof(IMAGE_BASE_RELOCATION)) {
        unsigned n = (blk->SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(WORD);
        auto* entries = (WORD*)(blk + 1);
        for (unsigned i = 0; i < n; ++i) {
          unsigned type = entries[i] >> 12;
          unsigned off = entries[i] & 0xfff;
          auto* p = (unsigned char*)blk + off;
          if (type == IMAGE_REL_BASED_DIR64) *(uint64_t*)p += delta;
          else if (type == IMAGE_REL_BASED_HIGHLOW) *(uint32_t*)p += (uint32_t)delta;
        }
        blk = (IMAGE_BASE_RELOCATION*)((unsigned char*)blk + blk->SizeOfBlock);
      }
    }
  }
  // Imports.
  auto& imp = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  if (imp.VirtualAddress) {
    auto* desc = (IMAGE_IMPORT_DESCRIPTOR*)(base + imp.VirtualAddress);
    for (; desc->Name; ++desc) {
      const char* dll = (const char*)(base + desc->Name);
      HMODULE mod = LoadLibraryA(dll);
      if (!mod) {
        char m[160];
        snprintf(m, sizeof(m), "SELFMAP import dll %s failed err=%08lx", dll,
                 (unsigned long)GetLastError());
        dxil_log(m);
        VirtualFree(base, 0, MEM_RELEASE);
        return nullptr;
      }
      auto* oft = (IMAGE_THUNK_DATA64*)(base + (desc->OriginalFirstThunk
                                                    ? desc->OriginalFirstThunk
                                                    : desc->FirstThunk));
      auto* ft = (IMAGE_THUNK_DATA64*)(base + desc->FirstThunk);
      for (; oft->u1.AddressOfData; ++oft, ++ft) {
        FARPROC fn = nullptr;
        if (IMAGE_SNAP_BY_ORDINAL64(oft->u1.Ordinal)) {
          fn = GetProcAddress(mod, (LPCSTR)IMAGE_ORDINAL64(oft->u1.Ordinal));
        } else {
          auto* ibn = (IMAGE_IMPORT_BY_NAME*)(base + oft->u1.AddressOfData);
          fn = GetProcAddress(mod, (LPCSTR)ibn->Name);
        }
        if (!fn) {
          char m[192];
          snprintf(m, sizeof(m), "SELFMAP import %s!%s unresolved", dll,
                   IMAGE_SNAP_BY_ORDINAL64(oft->u1.Ordinal) ? "#ordinal" : "?");
          dxil_log(m);
          VirtualFree(base, 0, MEM_RELEASE);
          return nullptr;
        }
        ft->u1.Function = (ULONG_PTR)fn;
      }
    }
  }
  // Delay imports (resolve eagerly; the delay IAT is writable here).
  auto& dimp = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
  if (dimp.VirtualAddress && dimp.Size) {
    auto* dd = (IMAGE_DELAYLOAD_DESCRIPTOR*)(base + dimp.VirtualAddress);
    for (; dd->DllNameRVA; ++dd) {
      const char* dll = (const char*)(base + dd->DllNameRVA);
      HMODULE mod = LoadLibraryA(dll);
      if (!mod) continue;
      auto* ints = (IMAGE_THUNK_DATA64*)(base + dd->ImportNameTableRVA);
      auto* iat = (IMAGE_THUNK_DATA64*)(base + dd->ImportAddressTableRVA);
      for (; ints->u1.AddressOfData; ++ints, ++iat) {
        FARPROC fn = nullptr;
        if (IMAGE_SNAP_BY_ORDINAL64(ints->u1.Ordinal)) {
          fn = GetProcAddress(mod, (LPCSTR)IMAGE_ORDINAL64(ints->u1.Ordinal));
        } else {
          auto* ibn = (IMAGE_IMPORT_BY_NAME*)(base + ints->u1.AddressOfData);
          fn = GetProcAddress(mod, (LPCSTR)ibn->Name);
        }
        if (fn) iat->u1.Function = (ULONG_PTR)fn;
      }
    }
  }
  // Section protections.
  sec = IMAGE_FIRST_SECTION(nt);
  for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
    DWORD prot = PAGE_READONLY;
    if (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) {
      prot = (sec->Characteristics & IMAGE_SCN_MEM_WRITE) ? PAGE_EXECUTE_READWRITE
                                                          : PAGE_EXECUTE_READ;
    } else if (sec->Characteristics & IMAGE_SCN_MEM_WRITE) {
      prot = PAGE_READWRITE;
    }
    DWORD old = 0;
    size_t n = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
    if (n) VirtualProtect(base + sec->VirtualAddress, n, prot, &old);
  }
  FlushInstructionCache(GetCurrentProcess(), base, imageSize);
  // DllMain: try it, log the result, keep the mapping either way (the real
  // LoadLibrary path is the one that refuses inside the container).
  if (nt->OptionalHeader.AddressOfEntryPoint) {
    BOOL r = dxil_call_dllmain(base + nt->OptionalHeader.AddressOfEntryPoint, base);
    char m[96];
    snprintf(m, sizeof(m), "SELFMAP DllMain -> %d", r ? 1 : 0);
    dxil_log(m);
  }
  return (HMODULE)base;
}

inline HMODULE dxil_scdxil = nullptr;
inline bool dxil_scdxil_self = false;

inline HMODULE WINAPI dxil_bed_loadlibraryw(LPCWSTR n) {
  if (n && dxil_scdxil) {
    const wchar_t* b1 = wcsrchr(n, L'\\');
    const wchar_t* b = b1 ? b1 + 1 : n;
    if (_wcsicmp(b, L"scdxil.dll") == 0) return dxil_scdxil;
  }
  return LoadLibraryW(n);
}

inline FARPROC WINAPI dxil_bed_getprocaddress(HMODULE h, LPCSTR name) {
  if (h && h == dxil_scdxil && dxil_scdxil_self && name && HIWORD(name))
    return dxil_export(h, name);
  return GetProcAddress(h, name);
}

inline void dxil_bringup() {
  static bool done = false;
  if (done) return;
  done = true;
  if (HMODULE h = GetModuleHandleW(L"scdxil.dll")) {
    dxil_scdxil = h;
    dxil_log("SCDXIL already loaded");
  } else {
    wchar_t sys[MAX_PATH] = {};
    UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring full;
    if (n && n < MAX_PATH) {
      full = sys;
      full += L"\\scdxil.dll";
    }
    if (full.empty()) {
      dxil_log("SCDXIL no system dir");
      return;
    }
    HMODULE h2 = LoadLibraryW(full.c_str());
    if (h2) {
      dxil_scdxil = h2;
      dxil_log("SCDXIL real load OK");
    } else {
      DWORD err = GetLastError();
      char m[128];
      snprintf(m, sizeof(m), "SCDXIL real load failed err=%08lx -- self-mapping",
               (unsigned long)err);
      dxil_log(m);
      HMODULE sm = dxil_selfmap(full.c_str());
      if (sm) {
        dxil_scdxil = sm;
        dxil_scdxil_self = true;
        dxil_log("SCDXIL SELF-MAPPED");
      } else {
        dxil_log("SCDXIL self-map FAILED");
        return;
      }
    }
  }
  if (!dxil_scdxil) return;
  if (!dxil_scdxil_self) {
    HMODULE keep = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                       (LPCWSTR)dxil_scdxil, &keep);
  }
  FARPROC q = dxil_scdxil_self ? dxil_export(dxil_scdxil, "SCDxil_IsStageSupportedByNewBE")
                               : GetProcAddress(dxil_scdxil, "SCDxil_IsStageSupportedByNewBE");
  char m[160];
  snprintf(m, sizeof(m), "SCDXIL SCDxil_IsStageSupportedByNewBE -> %p", (void*)q);
  dxil_log(m);
}

inline int dxil_patch_import(HMODULE mod, const char* target, void* repl) {
  if (!mod) return 0;
  auto* base = (unsigned char*)mod;
  auto* dos = (IMAGE_DOS_HEADER*)base;
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
  auto* nt = (IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
  auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  if (!dir.Size) return 0;
  int patched = 0;
  auto* imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress);
  for (; imp->Name; ++imp) {
    if (!imp->OriginalFirstThunk) continue;
    auto* oft = (IMAGE_THUNK_DATA64*)(base + imp->OriginalFirstThunk);
    auto* ft = (IMAGE_THUNK_DATA64*)(base + imp->FirstThunk);
    for (; oft->u1.AddressOfData; ++oft, ++ft) {
      if (IMAGE_SNAP_BY_ORDINAL64(oft->u1.Ordinal)) continue;
      auto* ibn = (IMAGE_IMPORT_BY_NAME*)(base + oft->u1.AddressOfData);
      if (strcmp((const char*)ibn->Name, target) != 0) continue;
      DWORD old = 0;
      if (VirtualProtect(&ft->u1.Function, sizeof(void*), PAGE_READWRITE, &old)) {
        ft->u1.Function = (ULONG_PTR)repl;
        DWORD tmp = 0;
        VirtualProtect(&ft->u1.Function, sizeof(void*), old, &tmp);
        ++patched;
      }
    }
  }
  return patched;
}

// The console UMD walks backwards from a shader chunk pointer in 4-byte steps
// looking for the DXBC magic (umd12ddi 0x508a0: `cmp [rbx],'DXBC'` /
// `sub rbx,4`). The game's DXIL containers have odd chunk offsets (e.g. VS
// DXIL@0x9e5 -> payload@0x9ed), so the 4-byte walk steps over the magic and
// runs off the allocation. Patch the walk to 1 byte: the container validates
// itself and the DXIL chunk pointer match rejects false hits.
inline void dxil_patch_umd_scan() {
  static bool done = false;
  if (done) return;
  HMODULE umd = GetModuleHandleW(L"umd12ddi.dll");
  if (!umd) return;  // not loaded yet; retry on the next call
  done = true;
  auto* base = (unsigned char*)umd;
  auto* dos = (IMAGE_DOS_HEADER*)base;
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
  auto* nt = (IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) return;
  const unsigned char sig[8] = {0x81, 0x3B, 0x44, 0x58, 0x42, 0x43, 0x0F, 0x85};
  const unsigned char step[5] = {0x48, 0x83, 0xEB, 0x04, 0xE9};
  int hits = 0;
  auto* sec = IMAGE_FIRST_SECTION(nt);
  for (unsigned s = 0; s < nt->FileHeader.NumberOfSections; ++s, ++sec) {
    if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
    unsigned char* p = base + sec->VirtualAddress;
    size_t len = sec->Misc.VirtualSize;
    for (size_t i = 0; i + sizeof(sig) <= len; ++i) {
      if (memcmp(p + i, sig, sizeof(sig)) != 0) continue;
      size_t limit = (len - i > 0x200) ? 0x200 : len - i;
      for (size_t j = sizeof(sig); j + sizeof(step) <= limit; ++j) {
        if (memcmp(p + i + j, step, sizeof(step)) != 0) continue;
        unsigned char* site = p + i + j + 3;
        DWORD old = 0;
        if (!VirtualProtect(site, 1, PAGE_EXECUTE_READWRITE, &old)) break;
        *site = 0x01;
        DWORD tmp = 0;
        VirtualProtect(site, 1, old, &tmp);
        FlushInstructionCache(GetCurrentProcess(), site, 1);
        ++hits;
        break;
      }
    }
  }
  char m[128];
  snprintf(m, sizeof(m), "DXILCAP UMD scan-step=%d", hits);
  dxil_log(m);
}

inline bool dxil_patch_scdll() {
  static bool done = false;
  dxil_patch_umd_scan();
  if (done) return true;
  if (!dxil_scdll) return false;
  if (!dxil_scdxil) return false;
  HMODULE sc = GetModuleHandleA("SC_DLL.dll");
  if (!sc) return false;
  int n = dxil_patch_import(sc, "LoadLibraryW", (void*)&dxil_bed_loadlibraryw);
  n += dxil_patch_import(sc, "GetProcAddress", (void*)&dxil_bed_getprocaddress);
  char m[128];
  snprintf(m, sizeof(m), "SCDXIL SC_DLL imports patched x%d", n);
  dxil_log(m);
  if (n) done = true;
  return n != 0;
}

inline void dxil_install() {
  // Native-first (mode 2) requires the device to come up at SM 6.6: without
  // the cap patch the original DXIL never reaches newbe. Honour dxil_native=2
  // even if dxil_cap=0 was left in the cfg; mode 1 keeps SM 5.1 (dxil_patch_cap
  // skips there) so catalog SM5.1 shaders stay on the legacy path.
  if (dxil_cap || dxil_native >= 2) dxil_patch_cap();
  if (dxil_bed) dxil_bringup();
  dxil_patch_umd_scan();
}

}  // namespace trt_one_s
