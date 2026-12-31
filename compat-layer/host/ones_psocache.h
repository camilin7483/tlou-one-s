#pragma once
// Persistent driver PSO blob cache (LocalState\psocache.bin).
//
// The bridge already persists the pipeline *library index* (ones_index.h): a
// list of name -> recipe fingerprints the guest re-serializes through
// IndexLibrary::Serialize. That index only knows how to rebuild a PSO by
// calling Create*PipelineState again, which recompiles every translated SM5.1
// shader and every native DXIL shader on each boot (~120 s of warmup in .366).
//
// This file adds the missing half: the driver's own cached blob for a created
// PSO (ID3D12PipelineState::GetCachedBlob), stored on disk keyed by the exact
// recipe hash and replayed as CachedPSO in the descriptor. D3D12Core/UMD reuse
// the compiled pipeline instead of compiling the shaders again. No
// CreatePipelineLibrary calls are made (that API lost the device on this
// console in .326/.327).
//
// Trust model: the file is a cache hint only. The recipe hash covers every
// field of the final descriptor (translated shader bytes, root signature tag,
// states, formats), so an entry can only match an identical PSO. The whole
// file is bound to the current driver modules (umd12ddi/D3D12Core PE stamp),
// adapter LUID and the host DXIL knobs; a mismatch discards the file. Every
// blob is checksum-verified before being handed to the driver, and any failed
// cached create is retried once without the blob on a healthy device.
//
// DESHABILITADO en esta consola: la llamada al driver que produce el blob
// (ID3D12PipelineState::GetCachedBlob) remueve el device. Ver
// kNativeBlobStoreUsable abajo; psocache=1 se acepta pero no hace nada.
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include "ones_pipelines.h"
#include "ones_index.h"
#ifdef TIRAMISU_UWP_HOST
#include "host_log.h"
#endif

namespace trt_one_s {

inline void psocache_log(const char* text) { trt_core_log(text); }

// El stack D3D12 de esta consola (D3D12Core.dll + umd12ddi.dll de Xbox) remueve
// el device cuando se le pide serializar un PSO:
//   ID3D12PipelineState::GetCachedBlob -> 0x887a0005 (DXGI_ERROR_DEVICE_REMOVED)
//   GetDeviceRemovedReason()           -> 0x887a0020 (DXGI_ERROR_DRIVER_INTERNAL_ERROR)
// Reproducido en .387 (CS nativo SM6) y .389 (CS legacy SM5.1) en el primer
// store, con el cache vacío (entries=0, sin replay); misma clase que
// CreatePipelineLibrary nativo en .326/.327 (0x887a0005 + 0x887a0020).
// GetCachedBlob es la única fuente de blobs cacheados, así que el cache no se
// puede poblar en esta consola y queda apagado: psocache=1 se comporta como
// psocache=0 (sin abrir archivo, sin lookup, sin llamada al driver). Cambiar
// esta constante sólo si un driver/runtime posterior arregla la serialización.
inline constexpr bool kNativeBlobStoreUsable = false;

// Sólo se cachean PSOs legacy SM5.1/DXBC. GetCachedBlob sobre PSOs SM6.x
// nativos también dio DEVICE_REMOVED en .387; además son pocos con híbrido
// catalog-first y se compilan por boot.
inline bool psocache_legacy_shader(const D3D12_SHADER_BYTECODE& c) {
  return !c.pShaderBytecode || c.BytecodeLength < 8 ||
         shader_model(c.pShaderBytecode, c.BytecodeLength) <= 0x51;
}
inline bool psocache_legacy_desc(const D3D12_COMPUTE_PIPELINE_STATE_DESC& d) {
  return psocache_legacy_shader(d.CS);
}
inline bool psocache_legacy_desc(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) {
  return psocache_legacy_shader(d.VS) && psocache_legacy_shader(d.PS) &&
         psocache_legacy_shader(d.GS) && psocache_legacy_shader(d.HS) &&
         psocache_legacy_shader(d.DS);
}

inline void psocache_note_hit() {
  ++gpu.psocache_hits;
  static std::atomic<unsigned> once{0};
  if (once.fetch_add(1) < 1) psocache_log("one-local: psocache first blob hit");
}

// A cached create failed: the blob was dropped (tombstoned) and the caller
// retries without it unless the device is gone. Log the first few so a
// console run shows exactly which replay triggered the problem.
inline void psocache_note_fallback(HRESULT hr, HRESULT removed, const IndexKey& recipe) {
  ++gpu.psocache_fallback;
  if (gpu.psocache_fallback.load() > 4) return;
  char msg[176];
  std::snprintf(msg, sizeof(msg),
                "one-local: psocache fallback hr=%08lx removed=%08lx recipe=%02x%02x%02x%02x",
                static_cast<unsigned long>(hr), static_cast<unsigned long>(removed),
                recipe[0], recipe[1], recipe[2], recipe[3]);
  psocache_log(msg);
}

class PsoCache {
 public:
  static constexpr size_t kHeader = 64;
  static constexpr size_t kEntry = 56;
  static constexpr uint32_t kEntryMagic = 0x454F5350u;  // "PSOE"
  static constexpr uint32_t kMaxEntry = 8u << 20;
  static constexpr size_t kMaxEntries = 65536;
  static constexpr unsigned char kMagic[8] = {'T', 'R', 'T', 'P', 'S', 'C', '0', '1'};

  // One instance per process; nullptr when disabled (sm51.cfg) or unusable.
  static PsoCache* get(ID3D12Device* dev) {
    static std::once_flag once;
    static PsoCache cache;
    static bool ok = false;
    std::call_once(once, [&]() {
      if (!pso_cache || pso_cache_mb <= 0 || !dev) return;
      if (!kNativeBlobStoreUsable) {
        // GetCachedBlob es fatal en este D3D12Core/UMD: no se abre el archivo
        // ni se llama al driver; psocache=1 queda igual que psocache=0.
        psocache_log("one-local: psocache off (driver GetCachedBlob removes the device on this D3D12 stack; blob cache disabled)");
        return;
      }
      ok = cache.init(dev);
    });
    return ok ? &cache : nullptr;
  }

  bool lookup(const IndexKey& recipe, uint32_t sm, std::vector<unsigned char>& blob) {
    const IndexKey key = entry_key(recipe, sm);
    const std::string name(reinterpret_cast<const char*>(key.data()), key.size());
    std::lock_guard<std::mutex> lock(mu_);
    if (!ready_) return false;
    auto it = map_.find(name);
    if (it == map_.end()) return false;
    const Slot slot = it->second;
    blob.resize(slot.size);
    if (!read_at(slot.offset, blob.data(), slot.size) ||
        fnv(key.data(), key.size(), blob.data(), blob.size()) != slot.hash) {
      map_.erase(it);
      ++gpu.psocache_drops;
      return false;
    }
    return true;
  }

  void store(const IndexKey& recipe, uint32_t sm, const void* blob, size_t size) {
    if (!blob || !size || size > kMaxEntry) return;
    const IndexKey key = entry_key(recipe, sm);
    const std::string name(reinterpret_cast<const char*>(key.data()), key.size());
    const uint64_t hash = fnv(key.data(), key.size(), blob, size);
    std::vector<unsigned char> record(kEntry + size);
    uint32_t magic = kEntryMagic, bytes = static_cast<uint32_t>(size);
    std::memcpy(record.data(), &magic, sizeof(magic));
    std::memcpy(record.data() + 4, &bytes, sizeof(bytes));
    std::memcpy(record.data() + 8, key.data(), key.size());
    std::memcpy(record.data() + 40, &hash, sizeof(hash));
    std::lock_guard<std::mutex> lock(mu_);
    if (!ready_ || full_) return;
    if (map_.find(name) != map_.end()) return;
    if (map_.size() >= kMaxEntries || end_ + record.size() > limit_) {
      full_ = true;
      char msg[160];
      std::snprintf(msg, sizeof(msg),
                    "one-local: psocache full entries=%zu mib=%llu; no new entries",
                    map_.size(), (unsigned long long)(end_ >> 20));
      psocache_log(msg);
      return;
    }
    if (!append(record.data(), record.size())) return;
    map_.emplace(name, Slot{end_ - size, static_cast<uint32_t>(size), hash});
    ++gpu.psocache_stores;
    gpu.psocache_entries = static_cast<uint32_t>(map_.size());
    gpu.psocache_mib = static_cast<uint32_t>(end_ >> 20);
    if (gpu.psocache_stores.load() == 1) {
      char msg[128];
      std::snprintf(msg, sizeof(msg), "one-local: psocache first blob stored bytes=%zu", size);
      psocache_log(msg);
    }
  }

  void drop(const IndexKey& recipe, uint32_t sm) {
    const IndexKey key = entry_key(recipe, sm);
    const std::string name(reinterpret_cast<const char*>(key.data()), key.size());
    std::lock_guard<std::mutex> lock(mu_);
    if (!ready_ || !map_.erase(name)) return;
    ++gpu.psocache_drops;
    // Tombstone (zero-length entry) so a later boot does not replay the blob.
    if (full_ || end_ + kEntry > limit_) return;
    unsigned char record[kEntry] = {};
    uint32_t magic = kEntryMagic, bytes = 0;
    std::memcpy(record, &magic, sizeof(magic));
    std::memcpy(record + 4, &bytes, sizeof(bytes));
    std::memcpy(record + 8, key.data(), key.size());
    append(record, kEntry);
  }

 private:
  struct Slot {
    uint64_t offset;
    uint32_t size;
    uint64_t hash;
  };

  static IndexKey entry_key(const IndexKey& recipe, uint32_t sm) {
    IndexHash h;
    const char domain[8] = {'p', 's', 'o', 'k', 'e', 'y', '0', '1'};
    h.add(domain, sizeof(domain));
    h.scalar(recipe);
    h.scalar(sm);
    IndexKey out{};
    if (!h.finish(out)) std::memset(out.data(), 0, out.size());
    return out;
  }

  static uint64_t fnv(const void* a, size_t an, const void* b, size_t bn) {
    uint64_t h = 0xcbf29ce484222325ull;
    auto feed = [&](const unsigned char* p, size_t n) {
      for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 0x100000001b3ull;
      }
    };
    feed(static_cast<const unsigned char*>(a), an);
    if (bn) feed(static_cast<const unsigned char*>(b), bn);
    return h;
  }

  static bool module_stamp(const wchar_t* name, uint32_t out[3]) {
    HMODULE mod = GetModuleHandleW(name);
    if (!mod) return false;
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(mod);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
        reinterpret_cast<const unsigned char*>(mod) + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    out[0] = nt->FileHeader.TimeDateStamp;
    out[1] = nt->OptionalHeader.SizeOfImage;
    out[2] = nt->OptionalHeader.CheckSum;
    return true;
  }

  bool read_at(uint64_t offset, void* data, size_t size) {
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(file_, li, nullptr, FILE_BEGIN)) return false;
    DWORD got = 0;
    return ReadFile(file_, data, static_cast<DWORD>(size), &got, nullptr) && got == size;
  }

  bool append(const void* data, size_t size) {
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(end_);
    if (!SetFilePointerEx(file_, li, nullptr, FILE_BEGIN)) return false;
    DWORD wrote = 0;
    if (!WriteFile(file_, data, static_cast<DWORD>(size), &wrote, nullptr) || wrote != size) {
      ++gpu.psocache_fail;
      return false;
    }
    end_ += size;
    return true;
  }

  bool init(ID3D12Device* dev) {
#ifdef TIRAMISU_UWP_HOST
    const std::string& ls = longan::log_local_state();
    path_ = ls.empty() ? std::string("psocache.bin") : ls + "\\psocache.bin";
#else
    path_ = "psocache.bin";
#endif
    IndexKey tag{};
    uint32_t umd[3] = {}, core[3] = {};
    const bool stamped = module_stamp(L"umd12ddi.dll", umd) && module_stamp(L"D3D12Core.dll", core);
    const LUID luid = dev->GetAdapterLuid();
    IndexHash eh;
    const char epoch_magic[] = "TRT-PSOCACHE-EPOCH-02";
    eh.add(epoch_magic, sizeof(epoch_magic) - 1);
    eh.scalar(luid);
    if (stamped) {
      eh.scalar(umd);
      eh.scalar(core);
    }
    eh.scalar(static_cast<uint32_t>(dxil_native));
    eh.scalar(static_cast<uint32_t>(dxil_cap));
    eh.scalar(static_cast<uint32_t>(dxil_p1));
    eh.scalar(static_cast<uint32_t>(dxil_p2));
    eh.scalar(static_cast<uint32_t>(dxil_bed));
    eh.scalar(static_cast<uint32_t>(dxil_scdll));
    if (!stamped || !eh.finish(tag)) {
      psocache_log("one-local: psocache off (driver modules not identifiable)");
      return false;
    }
    if (tag == IndexKey{}) {
      psocache_log("one-local: psocache off (epoch hash)");
      return false;
    }
    int wn = MultiByteToWideChar(CP_UTF8, 0, path_.c_str(), -1, nullptr, 0);
    if (wn <= 1) return false;
    std::wstring wide(static_cast<size_t>(wn), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path_.c_str(), -1, wide.data(), wn);
    wide.resize(static_cast<size_t>(wn - 1));
    file_ = CreateFile2(wide.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                        OPEN_ALWAYS, nullptr);
    if (file_ == INVALID_HANDLE_VALUE) {
      psocache_log("one-local: psocache off (open failed)");
      file_ = INVALID_HANDLE_VALUE;
      return false;
    }
    limit_ = static_cast<uint64_t>(static_cast<uint32_t>(pso_cache_mb)) << 20;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(file_, &sz) || sz.QuadPart < 0) {
      CloseHandle(file_);
      file_ = INVALID_HANDLE_VALUE;
      return false;
    }
    const uint64_t old_size = static_cast<uint64_t>(sz.QuadPart);
    uint64_t size = old_size;
    unsigned char header[kHeader] = {};
    bool same = false;
    if (size >= kHeader && read_at(0, header, kHeader)) {
      uint32_t version = 0, hbytes = 0;
      std::memcpy(&version, header + 8, 4);
      std::memcpy(&hbytes, header + 12, 4);
      same = std::memcmp(header, kMagic, sizeof(kMagic)) == 0 && version == 1 &&
             hbytes == kHeader && std::memcmp(header + 16, tag.data(), tag.size()) == 0;
    }
    if (!same) {
      std::memset(header, 0, sizeof(header));
      std::memcpy(header, kMagic, sizeof(kMagic));
      const uint32_t version = 1, hbytes = static_cast<uint32_t>(kHeader);
      std::memcpy(header + 8, &version, 4);
      std::memcpy(header + 12, &hbytes, 4);
      std::memcpy(header + 16, tag.data(), tag.size());
      map_.clear();
      end_ = kHeader;
      SetFilePointerEx(file_, LARGE_INTEGER{}, nullptr, FILE_BEGIN);
      DWORD wrote = 0;
      if (!WriteFile(file_, header, kHeader, &wrote, nullptr) || wrote != kHeader ||
          !SetEndOfFile(file_)) {
        CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
        psocache_log("one-local: psocache off (fresh header write failed)");
        return false;
      }
      size = kHeader;
      // previous contents belonged to another driver/catalog epoch
      if (old_size > kHeader) ++gpu.psocache_drops;
    } else {
      uint64_t pos = kHeader;
      bool damaged = false, capped = false;
      while (pos < size) {
        if (map_.size() >= kMaxEntries) {
          capped = true;
          break;
        }
        if (pos + kEntry > size) {
          damaged = true;
          break;
        }
        unsigned char entry[kEntry];
        if (!read_at(pos, entry, kEntry)) {
          damaged = true;
          break;
        }
        uint32_t magic = 0, bytes = 0;
        std::memcpy(&magic, entry, 4);
        std::memcpy(&bytes, entry + 4, 4);
        if (magic != kEntryMagic || bytes > kMaxEntry || pos + kEntry + bytes > size) {
          damaged = true;
          break;
        }
        const std::string name(reinterpret_cast<const char*>(entry + 8), 32);
        if (bytes == 0) {
          map_.erase(name);
        } else {
          uint64_t hash = 0;
          std::memcpy(&hash, entry + 40, sizeof(hash));
          map_[name] = Slot{pos + kEntry, bytes, hash};
        }
        pos += kEntry + bytes;
      }
      end_ = pos;
      if (damaged) {
        // crash tail: cut it so new records start on a clean boundary
        LARGE_INTEGER li{};
        li.QuadPart = static_cast<LONGLONG>(pos);
        SetFilePointerEx(file_, li, nullptr, FILE_BEGIN);
        SetEndOfFile(file_);
      }
      if (capped) full_ = true;
    }
    ready_ = true;
    gpu.psocache_entries = static_cast<uint32_t>(map_.size());
    gpu.psocache_mib = static_cast<uint32_t>((end_ + 0xfffff) >> 20);
    char msg[192];
    std::snprintf(msg, sizeof(msg),
                  "one-local: psocache open entries=%zu bytes=%llu cap_mb=%d epoch=%02x%02x%02x%02x",
                  map_.size(), (unsigned long long)end_, pso_cache_mb, tag[0], tag[1], tag[2], tag[3]);
    psocache_log(msg);
    return true;
  }

  std::string path_;
  HANDLE file_ = INVALID_HANDLE_VALUE;
  std::mutex mu_;
  std::unordered_map<std::string, Slot> map_;
  uint64_t end_ = 0;
  uint64_t limit_ = 0;
  bool ready_ = false;
  bool full_ = false;
};

// Ask the driver for its cached blob of a freshly created PSO and store it.
inline std::atomic<bool> g_psocache_store_disabled{false};

inline void pso_store_blob(PsoCache& cache, const IndexKey& recipe, uint32_t sm,
                           void** out, REFIID riid, ID3D12Device* dev) {
  if (!kNativeBlobStoreUsable) return;  // GetCachedBlob saca el device en esta consola
  if (!out || !*out || g_psocache_store_disabled.load(std::memory_order_relaxed)) return;
  if (dev && FAILED(dev->GetDeviceRemovedReason())) { ++gpu.psocache_fail; return; }
  ID3D12PipelineState* pso = nullptr;
  bool owned = false;
  if (riid == __uuidof(ID3D12PipelineState)) {
    pso = static_cast<ID3D12PipelineState*>(*out);
  } else {
    if (FAILED(static_cast<IUnknown*>(*out)->QueryInterface(IID_PPV_ARGS(&pso))) || !pso) return;
    owned = true;
  }
  ID3DBlob* blob = nullptr;
  const HRESULT hr = pso->GetCachedBlob(&blob);
  if (SUCCEEDED(hr) && blob) {
    cache.store(recipe, sm, blob->GetBufferPointer(), blob->GetBufferSize());
    blob->Release();
  } else {
    ++gpu.psocache_fail;
    // One failure is enough to stop calling GetCachedBlob for this process;
    // the catalogue path keeps working and the next boot can retry.
    g_psocache_store_disabled.store(true, std::memory_order_relaxed);
    static std::atomic<unsigned> once{0};
    if (once.fetch_add(1) < 2) {
      const HRESULT removed = dev ? dev->GetDeviceRemovedReason() : S_OK;
      char msg[160];
      std::snprintf(msg, sizeof(msg), "one-local: psocache GetCachedBlob hr=%08lx removed=%08lx (stores off)",
                    static_cast<unsigned long>(hr), static_cast<unsigned long>(removed));
      psocache_log(msg);
    }
  }
  if (owned) pso->Release();
}

// Typed descriptor path. `run` performs the real Create*PipelineState call.
template <class Desc, class Run>
HRESULT pso_cached_create(uint32_t sm, const Desc* desc, ID3D12Device* dev, REFIID riid,
                          void** out, PsoCache* cache, Run&& run) {
  if (!cache || !desc || !psocache_legacy_desc(*desc)) return run(desc);
  IndexRecipe hasher;
  hasher.recipe(*desc);
  IndexKey recipe{};
  if (!hasher.finish(recipe) || recipe == IndexKey{}) return run(desc);
  std::vector<unsigned char> blob;
  if (cache->lookup(recipe, sm, blob)) {
    Desc wanted = *desc;
    wanted.CachedPSO = {blob.data(), blob.size()};
    const HRESULT hr = run(&wanted);
    if (SUCCEEDED(hr) && out && *out) {
      psocache_note_hit();
      return hr;
    }
    const HRESULT removed = dev ? dev->GetDeviceRemovedReason() : S_OK;
    psocache_note_fallback(hr, removed, recipe);
    cache->drop(recipe, sm);
    if (out) *out = nullptr;
    if (FAILED(removed)) return FAILED(hr) ? hr : E_FAIL;
  } else {
    ++gpu.psocache_misses;
  }
  const HRESULT hr = run(desc);
  if (SUCCEEDED(hr) && out && *out) pso_store_blob(*cache, recipe, sm, out, riid, dev);
  return hr;
}

// Stream descriptor path: inject/remove the CACHED_PSO subobject in OneSStream.
template <class Run>
HRESULT pso_cached_create_stream(uint32_t sm, OneSStream& stream, ID3D12Device* dev,
                                 REFIID riid, void** out, PsoCache* cache, Run&& run) {
  if (!cache) return run(&stream.desc);
  if (stream.native_tags(stream.desc, nullptr, 0) != 0) return run(&stream.desc);
  IndexRecipe hasher;
  hasher.recipe(stream.desc);
  IndexKey recipe{};
  if (!hasher.finish(recipe) || recipe == IndexKey{}) return run(&stream.desc);
  std::vector<unsigned char> blob;
  if (cache->lookup(recipe, sm, blob) && stream.set_cache(blob.data(), blob.size())) {
    const HRESULT hr = run(&stream.desc);
    if (SUCCEEDED(hr) && out && *out) {
      psocache_note_hit();
      return hr;
    }
    const HRESULT removed = dev ? dev->GetDeviceRemovedReason() : S_OK;
    psocache_note_fallback(hr, removed, recipe);
    cache->drop(recipe, sm);
    stream.clear_cache();
    if (out) *out = nullptr;
    if (FAILED(removed)) return FAILED(hr) ? hr : E_FAIL;
  } else {
    ++gpu.psocache_misses;
  }
  const HRESULT hr = run(&stream.desc);
  if (SUCCEEDED(hr) && out && *out) pso_store_blob(*cache, recipe, sm, out, riid, dev);
  return hr;
}

}  // namespace trt_one_s
