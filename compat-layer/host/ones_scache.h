#pragma once
// Driver shader-compile cache shim (scache.dll ShaderCache_* exports).
//
// Technique from eanjohnson/greenhouse docs/writeups/shader-cache-and-bake.md:
// umd12ddi.dll memoizes every shader compile through nine ShaderCache_* exports
// resolved from scache.dll; the provider keeps SCacheS.{idx,val,lock} on disk
// (default 16 MiB in the app container folder). The D3D12 PSO blob/library APIs
// are fatal on this console (GetCachedBlob/CreatePipelineLibrary remove the
// device), but this driver-level cache below them works.
//
// The driver resolves the provider lazily during the first device creation and
// latches "cache disabled" in silence on any failure, so the shim must be in
// place before D3D12CreateDevice: we preload umd12ddi ourselves, patch its
// LoadLibraryW/GetProcAddress IAT entries, resize the Create descriptor and
// (mode 3) redirect the store folder to a writable path with room.
#include <windows.h>
#include <objbase.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <string>
#include "../trt/thunk.h"
#ifdef TIRAMISU_UWP_HOST
#include "host_log.h"
#endif

namespace trt_one_s {

// sm51.cfg: scache=0 off, 1 intercept/count only, 2 + resize descriptor,
// 3 + redirect store to scache_dir (default <LocalState>\scache).
inline int scache_mode = 0;
inline unsigned scache_x = 1;
inline std::string scache_dir;

inline void scache_log(const char* text) { trt_core_log(text); }

enum { kScCount = 9 };
inline const char* const kScNames[kScCount] = {
    "ShaderCache_Create",         "ShaderCache_Destroy",        "ShaderCache_ComputeLocalHashKey",
    "ShaderCache_FindLocalValue", "ShaderCache_AddLocalValue",  "ShaderCache_FreeValue",
    "ShaderCache_FindRemoteValue","ShaderCache_AddRemoteValue", "ShaderCache_Flush",
};
using ScFn5 = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
inline ScFn5 g_sc_real[kScCount] = {};
inline std::atomic<unsigned> g_sc_calls[kScCount];
inline std::atomic<unsigned> g_sc_nz[kScCount];
inline std::atomic<unsigned> g_sc_zero[kScCount];
inline std::atomic<unsigned> g_sc_total{0};
inline std::atomic<bool> g_sc_poisoned{false};
// .553: serializa llamadas al provider vs Flush (flush concurrente corrompia SCacheS)
inline std::shared_mutex g_sc_rw;
inline HMODULE g_sc_mod = nullptr;
inline std::wstring g_sc_store_w;
inline std::wstring g_sc_store_name;
inline std::wstring g_sc_store_name_tmp;
inline std::wstring g_sc_folder_w;

inline std::wstring scache_utf8_to_wide(const std::string& s) {
  if (s.empty()) return std::wstring();
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
  if (n <= 1) return std::wstring();
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
  w.resize(static_cast<size_t>(n - 1));
  return w;
}

inline std::string scache_ascii(const wchar_t* w) {
  std::string s;
  if (!w) return s;
  for (; *w && s.size() < 200; ++w) s.push_back(*w < 128 ? static_cast<char>(*w) : '?');
  return s;
}

// Same IAT swap as dxil_patch_import, but keeps the original target so the
// shim can forward every call unchanged.
inline bool scache_patch_import(HMODULE mod, const char* fn, void* repl, void** orig) {
  if (!mod || !fn || !repl) return false;
  auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(mod);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
  auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(
      reinterpret_cast<unsigned char*>(mod) + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
  auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  if (!dir.Size) return false;
  bool any = false;
  auto* imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(
      reinterpret_cast<unsigned char*>(mod) + dir.VirtualAddress);
  for (; imp->Name; ++imp) {
    if (!imp->FirstThunk) continue;
    auto* ft = reinterpret_cast<IMAGE_THUNK_DATA64*>(
        reinterpret_cast<unsigned char*>(mod) + imp->FirstThunk);
    auto* oft = reinterpret_cast<IMAGE_THUNK_DATA64*>(
        reinterpret_cast<unsigned char*>(mod) +
        (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
    for (; oft->u1.AddressOfData; ++oft, ++ft) {
      if (IMAGE_SNAP_BY_ORDINAL64(oft->u1.Ordinal)) continue;
      auto* ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(
          reinterpret_cast<unsigned char*>(mod) + oft->u1.AddressOfData);
      if (strcmp(reinterpret_cast<const char*>(ibn->Name), fn) != 0) continue;
      DWORD old = 0;
      if (!VirtualProtect(&ft->u1.Function, sizeof(void*), PAGE_READWRITE, &old)) continue;
      const uint64_t oldp = static_cast<uint64_t>(ft->u1.Function);
      if (orig && !*orig) *orig = reinterpret_cast<void*>(ft->u1.Function);
      ft->u1.Function = static_cast<ULONG_PTR>(reinterpret_cast<uintptr_t>(repl));
      DWORD tmp = 0;
      VirtualProtect(&ft->u1.Function, sizeof(void*), old, &tmp);
      char pm[200];
      snprintf(pm, sizeof(pm), "one-local: SCACHE patch %s slot=%p old=%llx new=%p",
               fn, static_cast<void*>(&ft->u1.Function),
               static_cast<unsigned long long>(oldp), repl);
      scache_log(pm);
      any = true;
    }
  }
  return any;
}

// Runs one forwarded provider call under SEH. The frame holds only scalars so
// clang-cl accepts __try; a fault is turned into "miss" (0) and disables the
// cache for the rest of the process. A miss is always correct: the driver
// compiles the shader itself.
inline bool scache_call_seh(ScFn5 f, uint64_t a, uint64_t b, uint64_t c, uint64_t d,
                            uint64_t e, uint64_t* out) {
  __try {
    *out = f(a, b, c, d, e);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    *out = 0;
    return false;
  }
}

inline bool scache_read_desc(const void* src, unsigned char* dst) {
  __try {
    memcpy(dst, src, 0x40);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

inline void scache_write_marker() {
  if (g_sc_store_w.empty()) return;
  const std::wstring path = g_sc_store_w + L"\\scache_bad.txt";
  HANDLE h = CreateFile2(path.c_str(), GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
  if (h != INVALID_HANDLE_VALUE) {
    DWORD w = 0;
    const char text[] = "scache fault";
    WriteFile(h, text, sizeof(text) - 1, &w, nullptr);
    CloseHandle(h);
  }
}

inline void scache_quarantine_store() {
  if (g_sc_store_w.empty()) return;
  const std::wstring marker = g_sc_store_w + L"\\scache_bad.txt";
  if (GetFileAttributesW(marker.c_str()) == INVALID_FILE_ATTRIBUTES) return;
  int moved = 0;
  for (const wchar_t* ext : {L".idx", L".val", L".lock"}) {
    const std::wstring from = g_sc_store_w + L"\\SCacheS" + ext;
    const std::wstring to = from + L".bad";
    if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) ++moved;
  }
  DeleteFileW(marker.c_str());
  char m[192];
  snprintf(m, sizeof(m), "one-local: SCACHE store quarantined after last fault moved=%d", moved);
  scache_log(m);
}

inline bool scache_peek_u64(const void* ptr, uint64_t* out) {
  if (!ptr || !out) return false;
  __try {
    *out = *reinterpret_cast<const volatile uint64_t*>(ptr);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    *out = 0;
    return false;
  }
}

// Read up to 31 wide chars from a pointer we did not create (the driver's
// descriptor stores a literal pointer at +0x18). Guarded so a layout change
// cannot fault the host; only used for the log line, not for decisions.
inline bool scache_read_wname(uint64_t ptr, wchar_t* out, size_t cap) {
  if (!ptr || !out || cap < 2) return false;
  bool ok = false;
  __try {
    size_t i = 0;
    const wchar_t* p = reinterpret_cast<const wchar_t*>(static_cast<uintptr_t>(ptr));
    for (; i + 1 < cap && i < 31; ++i) {
      out[i] = p[i];
      if (!p[i]) break;
    }
    out[i] = 0;
    ok = true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    ok = false;
  }
  return ok;
}

// Copy the driver's Create descriptor, log its raw words, resize the five
// store geometry fields (when mode >= 2) and point the store name at our
// chosen folder. Called on EVERY Create: this driver creates a probe store,
// destroys it, then creates the real one.
inline uint64_t scache_adjust_desc(uint64_t desc, unsigned char* tmp, unsigned n) {
  if (!desc) return desc;
  if (!scache_read_desc(reinterpret_cast<const void*>(static_cast<uintptr_t>(desc)), tmp)) {
    scache_log("one-local: SCACHE Create descriptor unreadable -- forwarding original");
    return desc;
  }
  if (n <= 3) {
    uint64_t q[8];
    memcpy(q, tmp, sizeof(q));
    char raw[300];
    snprintf(raw, sizeof(raw),
             "one-local: SCACHE desc #%u q0=%llx q2=%llx q3=%llx q4=%llx q5=%llx q6=%llx",
             n, static_cast<unsigned long long>(q[0]), static_cast<unsigned long long>(q[2]),
             static_cast<unsigned long long>(q[3]), static_cast<unsigned long long>(q[4]),
             static_cast<unsigned long long>(q[5]), static_cast<unsigned long long>(q[6]));
    scache_log(raw);
    wchar_t nm[32] = {};
    const uint64_t namep = *reinterpret_cast<const uint64_t*>(tmp + 0x18);
    if (scache_read_wname(namep, nm, 32)) {
      char nl[160];
      snprintf(nl, sizeof(nl), "one-local: SCACHE desc #%u store name ptr=%llx name=%s",
               n, static_cast<unsigned long long>(namep), scache_ascii(nm).c_str());
      scache_log(nl);
    }
  }
  if (scache_mode >= 2) {
    unsigned x = scache_x;
    if (x < 1) x = 1;
    if (x > 256) x = 256;
    if (x > 1) {
      static const struct { unsigned off; unsigned dflt; const char* name; } fields[] = {
          {0x28, 0x100000u, "bytes0"}, {0x2c, 0x80u, "entries0"},
          {0x30, 0x10000u, "bytes1"},  {0x34, 0x10u, "entries1"},
          {0x38, 0x1000000u, "bytes2"},
      };
      char line[320];
      int len = snprintf(line, sizeof(line), "one-local: SCACHE Create #%u resize x%u", n, x);
      for (const auto& f : fields) {
        unsigned* p = reinterpret_cast<unsigned*>(tmp + f.off);
        const unsigned in = *p;
        const unsigned long long base = in ? static_cast<unsigned long long>(in)
                                           : static_cast<unsigned long long>(f.dflt);
        unsigned long long out = base * static_cast<unsigned long long>(x);
        if (out > 0xF0000000ull) out = 0xF0000000ull;
        *p = static_cast<unsigned>(out);
        if (len > 0 && static_cast<size_t>(len) < sizeof(line) - 1) {
          const int w = snprintf(line + len, sizeof(line) - static_cast<size_t>(len),
                                 " %s=%llu->%llu", f.name, base, out);
          if (w > 0) len += w;
        }
      }
      scache_log(line);
    }
  }
  if (scache_mode >= 3 && !g_sc_store_name.empty()) {
    // Create #1 is a short-lived store the driver destroys right away; keep it
    // on its own files so destroying it never removes the long-lived store
    // (Create #2 == SCacheS) that carries the compile cache across boots.
    const std::wstring& want = (n == 1 && !g_sc_store_name_tmp.empty())
                                   ? g_sc_store_name_tmp : g_sc_store_name;
    const uint64_t namep = reinterpret_cast<uint64_t>(
        reinterpret_cast<uintptr_t>(want.c_str()));
    memcpy(tmp + 0x18, &namep, sizeof(namep));
    uint64_t chk = 0;
    memcpy(&chk, tmp + 0x18, sizeof(chk));
    uint64_t single = 0;
    if (g_sc_mod)
      scache_peek_u64(reinterpret_cast<const unsigned char*>(g_sc_mod) + 0xbb08, &single);
    const unsigned fbefore = tmp[0x10];
    // Bit 2 of the flags byte makes Create return the process-global singleton
    // before the path builder runs. Clear it so every Create builds a store
    // with our folder/name.
    tmp[0x10] = static_cast<unsigned char>(tmp[0x10] & ~0x04u);
    char om[260];
    snprintf(om, sizeof(om),
             "one-local: SCACHE desc #%u override q3=%llx name=%s flags=%02x->%02x singleton=%llx",
             n, static_cast<unsigned long long>(chk), scache_ascii(want.c_str()).c_str(),
             fbefore, static_cast<unsigned>(tmp[0x10]), static_cast<unsigned long long>(single));
    scache_log(om);
  }
  return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(tmp));
}

inline void scache_census_log(const char* why) {
  unsigned long long idx_b = 0, val_b = 0;
  if (!g_sc_store_w.empty()) {
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExW((g_sc_store_w + L"\\SCacheS.idx").c_str(),
                             GetFileExInfoStandard, &fa))
      idx_b = (static_cast<unsigned long long>(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;
    if (GetFileAttributesExW((g_sc_store_w + L"\\SCacheS.val").c_str(),
                             GetFileExInfoStandard, &fa))
      val_b = (static_cast<unsigned long long>(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;
  }
  char m[512];
  snprintf(m, sizeof(m),
           "one-local: SCACHE census (%s) total=%u FindLocal=zero%u/nz%u/tot%u AddLocal=%u "
           "FindRemote=zero%u/nz%u/tot%u AddRemote=%u Create=%u ComputeKey=%u Free=%u Flush=%u "
           "idx_kb=%llu val_mb=%llu",
           why ? why : "?", g_sc_total.load(std::memory_order_relaxed),
           g_sc_zero[3].load(std::memory_order_relaxed), g_sc_nz[3].load(std::memory_order_relaxed),
           g_sc_calls[3].load(std::memory_order_relaxed),
           g_sc_calls[4].load(std::memory_order_relaxed),
           g_sc_zero[6].load(std::memory_order_relaxed), g_sc_nz[6].load(std::memory_order_relaxed),
           g_sc_calls[6].load(std::memory_order_relaxed),
           g_sc_calls[7].load(std::memory_order_relaxed),
           g_sc_calls[0].load(std::memory_order_relaxed),
           g_sc_calls[2].load(std::memory_order_relaxed),
           g_sc_calls[5].load(std::memory_order_relaxed),
           g_sc_calls[8].load(std::memory_order_relaxed),
           idx_b >> 10, val_b >> 20);
  scache_log(m);
}

inline uint64_t scache_dispatch(int i, uint64_t a, uint64_t b, uint64_t c, uint64_t d,
                                uint64_t e) {
  if (i < 0 || i >= kScCount) return 0;
  const unsigned n = g_sc_calls[i].fetch_add(1, std::memory_order_relaxed) + 1;
  const unsigned t = g_sc_total.fetch_add(1, std::memory_order_relaxed) + 1;
  ScFn5 f = g_sc_real[i];
  unsigned char tmp[0x40];
  const uint64_t orig = a;
  if (i == 0) a = scache_adjust_desc(a, tmp, n);
  if (g_sc_poisoned.load(std::memory_order_relaxed) && i != 0 && i != 2) return 0;
  if (!f) return 0;
  uint64_t r = 0;
  bool ok = false;
  {
    std::shared_lock<std::shared_mutex> sl(g_sc_rw);
    ok = scache_call_seh(f, a, b, c, d, e, &r);
  }
  if (!ok) {
    r = 0;
    if (!g_sc_poisoned.exchange(true, std::memory_order_relaxed)) {
      char m[224];
      snprintf(m, sizeof(m),
               "one-local: SCACHE FAULT in %s -- driver shader cache off for this run",
               kScNames[i]);
      scache_log(m);
      scache_write_marker();
    }
  }
  if (i == 0 && a != orig && r != 0) {
    char m[192];
    snprintf(m, sizeof(m),
             "one-local: SCACHE Create #%u failed with adjusted store hr=%08lx -> retry default",
             n, static_cast<unsigned long>(r));
    scache_log(m);
    uint64_t r2 = 0;
    bool ok2 = false;
    {
      std::shared_lock<std::shared_mutex> sl(g_sc_rw);
      ok2 = scache_call_seh(f, orig, b, c, d, e, &r2);
    }
    if (ok2) {
      r = r2;
    } else {
      r = 0;
    }
    snprintf(m, sizeof(m), "one-local: SCACHE Create #%u fallback -> %08lx",
             n, static_cast<unsigned long>(r));
    scache_log(m);
  }
  if (r) g_sc_nz[i].fetch_add(1, std::memory_order_relaxed);
  else g_sc_zero[i].fetch_add(1, std::memory_order_relaxed);
  // Persist additions eagerly: the driver normally flushes on suspend/exit,
  // but dev runs are force-stopped and would lose the in-memory store tail.
  if (i == 4 && r == 0) {
    static std::atomic<unsigned> adds{0};
    const unsigned k = adds.fetch_add(1, std::memory_order_relaxed) + 1;
    ScFn5 fl = g_sc_real[8];
    if (fl && (k % 8) == 0) {
      uint64_t fr = 0;
      bool fok = false;
      {
        std::unique_lock<std::shared_mutex> ul(g_sc_rw);
        fok = scache_call_seh(fl, a, 0, 0, 0, 0, &fr);
      }
      if (!fok) {
        if (!g_sc_poisoned.exchange(true, std::memory_order_relaxed)) {
          scache_log("one-local: SCACHE FAULT in Flush -- driver shader cache off for this run");
          scache_write_marker();
        }
      }
    }
  }
  if (n <= 4 || (n <= 16 && (i == 3 || i == 6))) {
    char m[288];
    snprintf(m, sizeof(m),
             "one-local: SCACHE %s #%u a=%llx b=%llx c=%llx d=%llx e=%llx -> %llx",
             kScNames[i] + 12, n, static_cast<unsigned long long>(a),
             static_cast<unsigned long long>(b), static_cast<unsigned long long>(c),
             static_cast<unsigned long long>(d), static_cast<unsigned long long>(e),
             static_cast<unsigned long long>(r));
    scache_log(m);
  }
  if (t % 128 == 0) scache_census_log("periodic");
  return r;
}

inline uint64_t scache_t0(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) {
  return scache_dispatch(0, a, b, c, d, e);
}
inline uint64_t scache_t1(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) {
  return scache_dispatch(1, a, b, c, d, e);
}
inline uint64_t scache_t2(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) {
  return scache_dispatch(2, a, b, c, d, e);
}
inline uint64_t scache_t3(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) {
  return scache_dispatch(3, a, b, c, d, e);
}
inline uint64_t scache_t4(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) {
  return scache_dispatch(4, a, b, c, d, e);
}
inline uint64_t scache_t5(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) {
  return scache_dispatch(5, a, b, c, d, e);
}
inline uint64_t scache_t6(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) {
  return scache_dispatch(6, a, b, c, d, e);
}
inline uint64_t scache_t7(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) {
  return scache_dispatch(7, a, b, c, d, e);
}
inline uint64_t scache_t8(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) {
  return scache_dispatch(8, a, b, c, d, e);
}
inline void* const g_sc_thunk[kScCount] = {
    reinterpret_cast<void*>(&scache_t0), reinterpret_cast<void*>(&scache_t1),
    reinterpret_cast<void*>(&scache_t2), reinterpret_cast<void*>(&scache_t3),
    reinterpret_cast<void*>(&scache_t4), reinterpret_cast<void*>(&scache_t5),
    reinterpret_cast<void*>(&scache_t6), reinterpret_cast<void*>(&scache_t7),
    reinterpret_cast<void*>(&scache_t8),
};

using ScLlwFn = HMODULE(WINAPI*)(LPCWSTR);
using ScGpaFn = FARPROC(WINAPI*)(HMODULE, LPCSTR);
using ScAcfpFn = HRESULT(WINAPI*)(PCWSTR, PWSTR*);
using ScOptFn = BOOL(WINAPI*)(HANDLE, DWORD, PHANDLE);
using ScGtiFn = BOOL(WINAPI*)(HANDLE, DWORD, LPVOID, DWORD, PDWORD);
using ScCstFn = BOOL(WINAPI*)(PVOID, PWSTR*);
inline ScLlwFn g_sc_llw_orig = nullptr;
inline ScGpaFn g_sc_gpa_orig = nullptr;
inline ScAcfpFn g_sc_acfp_orig = nullptr;
inline ScOptFn g_sc_opt_orig = nullptr;
inline ScGtiFn g_sc_gti_orig = nullptr;
inline ScCstFn g_sc_cst_orig = nullptr;
inline HRESULT WINAPI scache_hook_acfp(PCWSTR sid, PWSTR* out);

inline void scache_hook_note(const char* what) {
  static std::atomic<unsigned> once[8];
  static std::atomic<unsigned> slot{0};
  (void)once;
  char m[160];
  snprintf(m, sizeof(m), "one-local: SCACHE hook %s", what);
  scache_log(m);
}

// scache builds its store path with GetCurrentProcess -> OpenProcessToken ->
// GetTokenInformation(TokenAppContainerSid=31) -> ConvertSidToStringSidW ->
// GetAppContainerFolderPath. On this host the token query returns nothing
// (no app-container SID), the provider silently keeps a memory-only store and
// no files ever reach disk. Make that prefix succeed for scache only: a dummy
// handle, a valid LocalSystem SID, and the patched folder hook supplies the
// real directory.
inline BOOL WINAPI scache_hook_openproctoken(HANDLE proc, DWORD access, PHANDLE out) {
  static std::atomic<unsigned> cnt{0};
  const unsigned c = cnt.fetch_add(1, std::memory_order_relaxed) + 1;
  if (c <= 4) {
    char m[160];
    snprintf(m, sizeof(m), "one-local: SCACHE openproctoken #%u access=%lx out=%d",
             c, static_cast<unsigned long>(access), out ? 1 : 0);
    scache_log(m);
  }
  (void)proc;
  (void)access;
  if (out) {
    *out = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(0x5343));
    return TRUE;
  }
  return g_sc_opt_orig ? g_sc_opt_orig(proc, access, out) : FALSE;
}

inline BOOL WINAPI scache_hook_gettokeninfo(HANDLE tok, DWORD cls, LPVOID info, DWORD len,
                                            PDWORD ret) {
  static std::atomic<unsigned> cnt{0};
  const unsigned c = cnt.fetch_add(1, std::memory_order_relaxed) + 1;
  if (c <= 4) {
    char m[200];
    snprintf(m, sizeof(m), "one-local: SCACHE gettokeninfo #%u cls=%lu len=%lu info=%d ret=%d",
             c, static_cast<unsigned long>(cls), static_cast<unsigned long>(len),
             info ? 1 : 0, ret ? 1 : 0);
    scache_log(m);
  }
  if (cls == 31 && info && len >= sizeof(void*)) {  // TokenAppContainerSid
    alignas(8) static unsigned char sid[16] = {1, 1, 0, 0, 0, 0, 0, 5, 18, 0, 0, 0};
    *reinterpret_cast<void**>(info) = static_cast<void*>(sid);
    if (ret) *ret = static_cast<DWORD>(sizeof(void*));
    return TRUE;
  }
  return g_sc_gti_orig ? g_sc_gti_orig(tok, cls, info, len, ret) : FALSE;
}

inline BOOL WINAPI scache_hook_convertsid(PVOID sid, PWSTR* out) {
  static std::atomic<unsigned> cnt{0};
  const unsigned c = cnt.fetch_add(1, std::memory_order_relaxed) + 1;
  if (c <= 4) {
    char m[160];
    snprintf(m, sizeof(m), "one-local: SCACHE convertsid #%u sid=%p out=%d", c, sid,
             out ? 1 : 0);
    scache_log(m);
  }
  (void)sid;
  static const wchar_t kSid[] = L"S-1-5-18";
  if (!out) return FALSE;
  const size_t n = (sizeof(kSid) / sizeof(kSid[0]));
  PWSTR p = static_cast<PWSTR>(LocalAlloc(LMEM_FIXED, n * sizeof(wchar_t)));
  if (!p) return FALSE;
  memcpy(p, kSid, n * sizeof(wchar_t));
  *out = p;
  return TRUE;
}
inline std::atomic<bool> g_sc_redirect_patched{false};

inline HMODULE WINAPI scache_hook_llw(LPCWSTR name) {
  HMODULE h = g_sc_llw_orig ? g_sc_llw_orig(name) : LoadLibraryW(name);
  if (name) {
    const wchar_t* base = wcsrchr(name, L'\\');
    base = base ? base + 1 : name;
    if (_wcsicmp(base, L"scache.dll") == 0 || _wcsicmp(base, L"scache_lnm.dll") == 0) {
      char m[208];
      snprintf(m, sizeof(m), "one-local: SCACHE umd LoadLibraryW %s -> %p err=%lu",
               scache_ascii(base).c_str(), reinterpret_cast<void*>(h),
               static_cast<unsigned long>(h ? 0 : GetLastError()));
      scache_log(m);
      if (h && !g_sc_mod) {
        g_sc_mod = h;
        int found = 0;
        for (int i = 0; i < kScCount; ++i) {
          FARPROC p = GetProcAddress(h, kScNames[i]);
          if (p) {
            g_sc_real[i] = reinterpret_cast<ScFn5>(p);
            ++found;
          }
        }
        snprintf(m, sizeof(m), "one-local: SCACHE late exports=%d/%d", found, kScCount);
        scache_log(m);
      }
      if (h && scache_mode >= 3 && !g_sc_redirect_patched.load(std::memory_order_relaxed)) {
        bool ok = scache_patch_import(h, "GetAppContainerFolderPath",
                                      reinterpret_cast<void*>(&scache_hook_acfp),
                                      reinterpret_cast<void**>(&g_sc_acfp_orig));
        g_sc_redirect_patched.store(true, std::memory_order_relaxed);
        char r[128];
        snprintf(r, sizeof(r), "one-local: SCACHE late redirect acfp=%d", ok ? 1 : 0);
        scache_log(r);
      }
    }
  }
  return h;
}

inline FARPROC WINAPI scache_hook_gpa(HMODULE h, LPCSTR fn) {
  FARPROC p = g_sc_gpa_orig ? g_sc_gpa_orig(h, fn) : GetProcAddress(h, fn);
  if (h && h == g_sc_mod && fn && reinterpret_cast<uintptr_t>(fn) > 0xffff) {
    for (int i = 0; i < kScCount; ++i) {
      if (strcmp(fn, kScNames[i]) != 0) continue;
      if (!p) {
        char m[176];
        snprintf(m, sizeof(m), "one-local: SCACHE GetProcAddress %s -> NULL", fn);
        scache_log(m);
        break;
      }
      g_sc_real[i] = reinterpret_cast<ScFn5>(p);
      static std::atomic<unsigned> once[kScCount];
      if (once[i].fetch_add(1, std::memory_order_relaxed) == 0) {
        char m[224];
        snprintf(m, sizeof(m), "one-local: SCACHE intercept %s real=%p thunk=%p",
                 kScNames[i] + 12, reinterpret_cast<void*>(p), g_sc_thunk[i]);
        scache_log(m);
      }
      return static_cast<FARPROC>(g_sc_thunk[i]);
    }
  }
  return p;
}

inline HRESULT WINAPI scache_hook_acfp(PCWSTR sid, PWSTR* out) {
  static std::atomic<unsigned> cnt{0};
  const unsigned c = cnt.fetch_add(1, std::memory_order_relaxed) + 1;
  if (c <= 4) {
    char m[160];
    snprintf(m, sizeof(m), "one-local: SCACHE acfp #%u out=%d sid=%d", c, out ? 1 : 0,
             sid ? 1 : 0);
    scache_log(m);
  }
  (void)sid;
  const std::wstring& dir = g_sc_store_w;
  if (out && !dir.empty()) {
    const size_t n = dir.size() + 1;
    PWSTR p = static_cast<PWSTR>(CoTaskMemAlloc(n * sizeof(wchar_t)));
    if (p) {
      memcpy(p, dir.c_str(), n * sizeof(wchar_t));
      *out = p;
      char m[300];
      snprintf(m, sizeof(m), "one-local: SCACHE store path redirected folder=%s",
               scache_ascii(dir.c_str()).c_str());
      scache_log(m);
      return S_OK;
    }
  }
  return g_sc_acfp_orig ? g_sc_acfp_orig(sid, out) : E_FAIL;
}

inline HMODULE scache_load_dll(const wchar_t* name) {
  HMODULE h = LoadLibraryW(name);
  if (h) return h;
  wchar_t sys[MAX_PATH] = {};
  const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
  if (n && n < MAX_PATH) {
    std::wstring full(sys, n);
    full += L"\\";
    full += name;
    h = LoadLibraryW(full.c_str());
  }
  return h;
}

inline void scache_install() {
  if (scache_mode <= 0) return;
  static std::once_flag once;
  std::call_once(once, []() {
    char m[360];
    std::wstring store;
    if (!scache_dir.empty()) store = scache_utf8_to_wide(scache_dir);
#ifdef TIRAMISU_UWP_HOST
    if (store.empty() && scache_mode >= 3) {
      const std::string& ls = longan::log_local_state();
      if (!ls.empty()) store = scache_utf8_to_wide(ls + "\\scache");
    }
#endif
    if (store.empty()) store = L"scache";
    if (scache_mode >= 3) {
      DWORD mk = CreateDirectoryW(store.c_str(), nullptr) ? 0 : GetLastError();
      if (mk == ERROR_ALREADY_EXISTS) mk = 0;
      if (mk != 0) {
        // A missing subfolder (e.g. D:\DevelopmentFiles on a non-dev console)
        // must not cost the cache: fall back to the parent that already exists.
        const size_t slash = store.find_last_of(L'\\');
        if (slash != std::wstring::npos && slash > 2) {
          const std::wstring parent = store.substr(0, slash);
          DWORD mk2 = CreateDirectoryW(parent.c_str(), nullptr) ? 0 : GetLastError();
          if (mk2 == ERROR_ALREADY_EXISTS) mk2 = 0;
          if (mk2 == 0) store = parent;
        }
      }
    }
    g_sc_store_w = store;
    g_sc_folder_w = store;
    g_sc_store_name = L"SCacheS";
    g_sc_store_name_tmp = L"SCacheTmp";

    if (scache_mode >= 3) {
      DWORD mk = 1;
      if (GetFileAttributesW(store.c_str()) != INVALID_FILE_ATTRIBUTES) mk = 0;
      ULARGE_INTEGER fr{}, tot{}, dr{}, dt{};
      const BOOL fr_ok = GetDiskFreeSpaceExW(store.c_str(), &fr, &tot, nullptr);
      const BOOL d_ok = GetDiskFreeSpaceExW(L"D:\\", &dr, &dt, nullptr);
      snprintf(m, sizeof(m),
               "one-local: SCACHE disk dir=%s mk=%s free_mb=%llu total_mb=%llu d_free_mb=%llu d_ok=%d",
               scache_ascii(store.c_str()).c_str(),
               mk == 0 ? "ok" : (mk == ERROR_ALREADY_EXISTS ? "exists" : "err"),
               static_cast<unsigned long long>(fr_ok ? (fr.QuadPart >> 20) : 0),
               static_cast<unsigned long long>(fr_ok ? (tot.QuadPart >> 20) : 0),
               static_cast<unsigned long long>(d_ok ? (dr.QuadPart >> 20) : 0), d_ok ? 1 : 0);
      scache_log(m);
      scache_quarantine_store();
      unsigned long long sizes[3] = {0, 0, 0};
      const wchar_t* exts[3] = {L".idx", L".val", L".lock"};
      for (int i = 0; i < 3; ++i) {
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        const std::wstring fp = store + L"\\SCacheS" + exts[i];
        if (GetFileAttributesExW(fp.c_str(), GetFileExInfoStandard, &fa))
          sizes[i] = (static_cast<unsigned long long>(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;
      }
      snprintf(m, sizeof(m),
               "one-local: SCACHE store existing idx=%llu val=%llu lock=%llu bytes",
               sizes[0], sizes[1], sizes[2]);
      scache_log(m);
    }

    // Resolve the provider ourselves first: the driver will LoadLibraryW the
    // same module and its GetProcAddress calls are intercepted below.
    HMODULE sc = GetModuleHandleW(L"scache.dll");
    if (!sc) sc = scache_load_dll(L"scache.dll");
    const DWORD sc_err = sc ? 0 : GetLastError();
    g_sc_mod = sc;
    int found = 0;
    if (sc) {
      for (int i = 0; i < kScCount; ++i) {
        FARPROC p = GetProcAddress(sc, kScNames[i]);
        if (p) {
          g_sc_real[i] = reinterpret_cast<ScFn5>(p);
          ++found;
        }
      }
    }
    snprintf(m, sizeof(m),
             "one-local: SCACHE probe scache.dll=%p err=%lu exports=%d/%d",
             reinterpret_cast<void*>(sc), static_cast<unsigned long>(sc_err), found, kScCount);
    scache_log(m);
    if (sc) {
      // Keep a copy for offline import/disassembly analysis (the provider's
      // path logic differs from the documented build; do not guess offsets).
      wchar_t src[MAX_PATH] = {};
      const DWORD sl = GetModuleFileNameW(sc, src, MAX_PATH);
      if (sl && sl < MAX_PATH) {
        std::wstring dst;
#ifdef TIRAMISU_UWP_HOST
        const std::string& ls = longan::log_local_state();
        if (!ls.empty()) dst = scache_utf8_to_wide(ls + "\\scache_dll.bin");
#endif
        if (!dst.empty()) {
          const BOOL cp = CopyFileW(src, dst.c_str(), FALSE);
          char dm[260];
          snprintf(dm, sizeof(dm), "one-local: SCACHE dump module=%s ok=%d err=%lu%s",
                   scache_ascii(wcsrchr(src, L'\\') ? wcsrchr(src, L'\\') + 1 : src).c_str(),
                   cp ? 1 : 0, static_cast<unsigned long>(cp ? 0 : GetLastError()),
                   cp ? "" : " (using loaded module only)");
          scache_log(dm);
        }
      }
    }

    bool acfp = false, opt = false, gti = false, cst = false;
    if (scache_mode >= 3 && sc) {
      acfp = scache_patch_import(sc, "GetAppContainerFolderPath",
                                 reinterpret_cast<void*>(&scache_hook_acfp),
                                 reinterpret_cast<void**>(&g_sc_acfp_orig));
      opt = scache_patch_import(sc, "OpenProcessToken",
                                reinterpret_cast<void*>(&scache_hook_openproctoken),
                                reinterpret_cast<void**>(&g_sc_opt_orig));
      gti = scache_patch_import(sc, "GetTokenInformation",
                                reinterpret_cast<void*>(&scache_hook_gettokeninfo),
                                reinterpret_cast<void**>(&g_sc_gti_orig));
      cst = scache_patch_import(sc, "ConvertSidToStringSidW",
                                reinterpret_cast<void*>(&scache_hook_convertsid),
                                reinterpret_cast<void**>(&g_sc_cst_orig));
      if (acfp) g_sc_redirect_patched.store(true, std::memory_order_relaxed);
      HANDLE tk = nullptr;
      BOOL tkok = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tk);
      DWORD tkerr = tkok ? 0 : GetLastError();
      if (tk) CloseHandle(tk);
      snprintf(m, sizeof(m),
               "one-local: SCACHE redirect IAT acfp=%d opt=%d gti=%d cst=%d open_token=%d err=%lu dir=%s",
               acfp ? 1 : 0, opt ? 1 : 0, gti ? 1 : 0, cst ? 1 : 0, tkok ? 1 : 0,
               static_cast<unsigned long>(tkerr),
               scache_dir.empty() ? "(default)" : scache_dir.c_str());
      scache_log(m);
    }

    // Take the UMD by the hand before D3D12Core does: preload it, then patch
    // its resolver imports so every ShaderCache_* name comes back as a thunk.
    HMODULE umd = GetModuleHandleW(L"umd12ddi.dll");
    const bool preloaded = !umd;
    if (!umd) umd = scache_load_dll(L"umd12ddi.dll");
    const DWORD umd_err = umd ? 0 : GetLastError();
    bool llw = false, gpa = false;
    if (umd) {
      llw = scache_patch_import(umd, "LoadLibraryW",
                                reinterpret_cast<void*>(&scache_hook_llw),
                                reinterpret_cast<void**>(&g_sc_llw_orig));
      gpa = scache_patch_import(umd, "GetProcAddress",
                                reinterpret_cast<void*>(&scache_hook_gpa),
                                reinterpret_cast<void**>(&g_sc_gpa_orig));
    }
    snprintf(m, sizeof(m),
             "one-local: SCACHE install mode=%d x=%u umd=%p preloaded=%d err=%lu llw=%d gpa=%d",
             scache_mode, scache_x, reinterpret_cast<void*>(umd), preloaded ? 1 : 0,
             static_cast<unsigned long>(umd_err), llw ? 1 : 0, gpa ? 1 : 0);
    scache_log(m);
  });
}

}  // namespace trt_one_s
