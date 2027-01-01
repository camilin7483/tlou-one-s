#pragma once
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <type_traits>
#include <vector>
#include <new>
#include "../trt/ones_gpu.h"

// GPU ledger (bridge_membudget.cpp): every native heap this proxy materializes
// is charged so `guest memory` shows the D3D12 part of AppMemoryUsage.
extern "C" int trt_mem_budget_charge_gpu(unsigned long long bytes);
extern "C" void trt_mem_budget_discharge_gpu(unsigned long long bytes);
extern "C" unsigned long long trt_mem_budget_gpu_live(void);

namespace trt_one_s {
// ===== .560 H3: histograma de recursos committed (virtual_committed) =====
// Mide los recursos que defer_place=1 respalda con CreateCommittedResource:
// clase de tamano (según el alloc alineado), bytes y desperdicio
// alloc - tamano_logico (redondeo a 64 KiB + pitch de fila).
inline int comm_class(unsigned long long bytes) {
  if (bytes < (64ull << 10)) return 0;
  if (bytes < (256ull << 10)) return 1;
  if (bytes < (1ull << 20)) return 2;
  if (bytes < (4ull << 20)) return 3;
  if (bytes < (16ull << 20)) return 4;
  if (bytes < (64ull << 20)) return 5;
  if (bytes < (256ull << 20)) return 6;
  return 7;
}
inline const char* comm_class_name(int c) {
  static const char* kNames[8] = {"lt64K",   "64-256K", "256K-1M", "1-4M",
                                  "4-16M",   "16-64M", "64-256M", "ge256M"};
  return (c >= 0 && c < 8) ? kNames[c] : "?";
}
inline bool comm_bc_block_bytes(DXGI_FORMAT f, unsigned& block_bytes) {
  switch (f) {
    case DXGI_FORMAT_BC1_TYPELESS: case DXGI_FORMAT_BC1_UNORM:
    case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC4_TYPELESS: case DXGI_FORMAT_BC4_UNORM:
    case DXGI_FORMAT_BC4_SNORM:
      block_bytes = 8; return true;
    case DXGI_FORMAT_BC2_TYPELESS: case DXGI_FORMAT_BC2_UNORM:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_TYPELESS: case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC5_TYPELESS: case DXGI_FORMAT_BC5_UNORM:
    case DXGI_FORMAT_BC5_SNORM:
    case DXGI_FORMAT_BC6H_TYPELESS: case DXGI_FORMAT_BC6H_UF16:
    case DXGI_FORMAT_BC6H_SF16:
    case DXGI_FORMAT_BC7_TYPELESS: case DXGI_FORMAT_BC7_UNORM:
    case DXGI_FORMAT_BC7_UNORM_SRGB:
      block_bytes = 16; return true;
    default: return false;
  }
}
inline unsigned comm_bpp_bytes(DXGI_FORMAT f) {
  switch (f) {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_UINT: case DXGI_FORMAT_R32G32B32A32_SINT: return 16;
    case DXGI_FORMAT_R32G32B32_TYPELESS: case DXGI_FORMAT_R32G32B32_FLOAT:
    case DXGI_FORMAT_R32G32B32_UINT: case DXGI_FORMAT_R32G32B32_SINT: return 12;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SNORM: case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R32G32_TYPELESS: case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R32G32_UINT: case DXGI_FORMAT_R32G32_SINT: return 8;
    case DXGI_FORMAT_R16G16_TYPELESS: case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16G16_UNORM: case DXGI_FORMAT_R16G16_UINT:
    case DXGI_FORMAT_R16G16_SNORM: case DXGI_FORMAT_R16G16_SINT: return 4;
    case DXGI_FORMAT_R16_TYPELESS: case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16_SNORM: case DXGI_FORMAT_R16_SINT: return 2;
    case DXGI_FORMAT_R8_TYPELESS: case DXGI_FORMAT_R8_UNORM: case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_R8_SNORM: case DXGI_FORMAT_R8_SINT: case DXGI_FORMAT_A8_UNORM: return 1;
    case DXGI_FORMAT_R1_UNORM: return 1;
    default: return 4;  // R8G8B8A8/B8G8R8A8/R10G10B10A2/R11G11B10/D32/D24S8/R32 etc.
  }
}
template <class D>
inline unsigned long long comm_logical_bytes(const D& d) {
  if (d.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) return d.Width;
  const unsigned mips = d.MipLevels ? d.MipLevels : 1;
  unsigned long long depth_or_array = 1;
  if (d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D)
    depth_or_array = d.DepthOrArraySize ? d.DepthOrArraySize : 1;
  else if (d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D)
    depth_or_array = d.DepthOrArraySize ? d.DepthOrArraySize : 1;
  unsigned block_bytes = 0;
  const bool bc = comm_bc_block_bytes(d.Format, block_bytes);
  const unsigned long long bpp = comm_bpp_bytes(d.Format);
  unsigned long long total = 0;
  for (unsigned m = 0; m < mips; ++m) {
    unsigned long long w = d.Width >> m;
    unsigned long long h = d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE1D ? 1 : (d.Height >> m);
    if (!w) w = 1;
    if (!h) h = 1;
    unsigned long long row = 0, rows = h;
    if (bc) {
      const unsigned long long bx = (w + 3) / 4, by = (h + 3) / 4;
      row = bx * block_bytes;
      rows = by;
    } else {
      row = w * bpp;
    }
    row = (row + 255) & ~255ull;  // D3D12_TEXTURE_DATA_PITCH_ALIGNMENT
    total += row * rows * depth_or_array;
  }
  return total;
}
inline std::atomic<unsigned long long> g_slab_phys_bytes{0};
inline std::atomic<unsigned> g_slab_granted{0}, g_slab_denied{0};
// .570: contadores de slabs (vivos / bytes liberados al destruir heaps vacios)
inline std::atomic<unsigned> g_slab_count{0};
inline std::atomic<unsigned long long> g_slab_freed_bytes{0};
struct CommHist {
  static constexpr int N = 8;
  inline static std::atomic<unsigned> count[N]{};
  inline static std::atomic<unsigned long long> bytes[N]{};
  inline static std::atomic<unsigned long long> waste[N]{};
  inline static std::atomic<unsigned long long> total_waste{0};
  inline static std::atomic<unsigned long long> total_alloc{0};
  inline static std::atomic<unsigned> live{0};
  static void add(int c, unsigned long long alloc, unsigned long long w) {
    if (c < 0 || c >= N) return;
    count[c].fetch_add(1, std::memory_order_relaxed);
    bytes[c].fetch_add(alloc, std::memory_order_relaxed);
    waste[c].fetch_add(w, std::memory_order_relaxed);
    total_waste.fetch_add(w, std::memory_order_relaxed);
    total_alloc.fetch_add(alloc, std::memory_order_relaxed);
    live.fetch_add(1, std::memory_order_relaxed);
  }
  static void sub(int c, unsigned long long alloc, unsigned long long w) {
    if (c < 0 || c >= N) return;
    count[c].fetch_sub(1, std::memory_order_relaxed);
    bytes[c].fetch_sub(alloc, std::memory_order_relaxed);
    waste[c].fetch_sub(w, std::memory_order_relaxed);
    total_waste.fetch_sub(w, std::memory_order_relaxed);
    total_alloc.fetch_sub(alloc, std::memory_order_relaxed);
    live.fetch_sub(1, std::memory_order_relaxed);
  }
  static std::string text() {
    char line[192];
    std::string out = "comm_hist: (recursos committed vivos de virtual_committed)\n";
    snprintf(line, sizeof(line), "  live=%u alloc_mb=%llu waste_mb=%llu\n",
             live.load(std::memory_order_relaxed),
             total_alloc.load(std::memory_order_relaxed) >> 20,
             total_waste.load(std::memory_order_relaxed) >> 20);
    out += line;
    for (int c = 0; c < N; ++c) {
      snprintf(line, sizeof(line), "  %-8s n=%-7u alloc_kb=%-9llu waste_kb=%-9llu waste_pct=%llu\n",
               comm_class_name(c), count[c].load(std::memory_order_relaxed),
               bytes[c].load(std::memory_order_relaxed) >> 10,
               waste[c].load(std::memory_order_relaxed) >> 10,
               bytes[c].load(std::memory_order_relaxed)
                   ? (waste[c].load(std::memory_order_relaxed) * 100) /
                         bytes[c].load(std::memory_order_relaxed)
                   : 0);
      out += line;
    }
    snprintf(line, sizeof(line), "  small_align granted=%u denied=%u slab_mb=%llu slabs=%u freed_mb=%llu\n",
             g_slab_granted.load(std::memory_order_relaxed),
             g_slab_denied.load(std::memory_order_relaxed),
             g_slab_phys_bytes.load(std::memory_order_relaxed) >> 20,
             g_slab_count.load(std::memory_order_relaxed),
             g_slab_freed_bytes.load(std::memory_order_relaxed) >> 20);
    out += line;
    return out;
  }
};
// ===== .564 H3: slabs compactos con small-resource alignment (defer_place=3) =====
// En vez de un CreateCommittedResource por placed resource (redondeo a 64 KiB),
// se crea un heap nativo chico y se colocan adentro con Alignment=4096 cuando el
// driver lo concede (GetResourceAllocationInfo devuelve Alignment==4096). Los
// bloques liberados se reusan (first-fit con coalescing); el heap muere cuando
// quedan 0 recursos vivos en él. Solo texturas 2D no RT/DS.
struct CommSlab {
  ID3D12Device9* dev = nullptr;
  ID3D12Heap* heap = nullptr;
  unsigned long long bytes = 0;
  struct Blk { unsigned long long off, len; };
  std::vector<Blk> free;  // ordenado por off, sin adyacentes
  unsigned live = 0;
};
inline std::mutex g_slab_mu;
inline std::vector<CommSlab*> g_slabs;
inline constexpr unsigned long long g_slab_chunk = 4ull << 20;
inline HRESULT comm_slab_alloc(ID3D12Device9* dev, const D3D12_HEAP_PROPERTIES& props,
                               unsigned long long size, ID3D12Heap** heap_out,
                               unsigned long long* off_out, void** slab_out) {
  *heap_out = nullptr; *off_out = 0; *slab_out = nullptr;
  if (!dev) return E_FAIL;
  size = (size + 4095) & ~4095ull;
  if (!size) return E_FAIL;
  std::lock_guard guard(g_slab_mu);
  for (auto* s : g_slabs) {
    if (s->dev != dev) continue;
    for (size_t i = 0; i < s->free.size(); ++i) {
      auto& b = s->free[i];
      if (b.len < size) continue;
      const unsigned long long off = b.off;
      if (b.len == size) s->free.erase(s->free.begin() + i);
      else { b.off += size; b.len -= size; }
      ++s->live;
      *heap_out = s->heap; *off_out = off; *slab_out = s;
      return S_OK;
    }
  }
  unsigned long long bytes = g_slab_chunk;
  if (bytes < size) bytes = (size + 65535) & ~65535ull;
  D3D12_HEAP_DESC hd{};
  hd.SizeInBytes = bytes;
  hd.Properties = props;
  hd.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
  hd.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
  ID3D12Heap* heap = nullptr;
  const HRESULT hr = dev->CreateHeap(&hd, IID_PPV_ARGS(&heap));
  if (FAILED(hr) || !heap) return FAILED(hr) ? hr : E_FAIL;
  auto* s = new (std::nothrow) CommSlab();
  if (!s) { heap->Release(); return E_OUTOFMEMORY; }
  s->dev = dev; s->heap = heap; s->bytes = bytes; s->live = 1;
  if (bytes > size) s->free.push_back({size, bytes - size});
  g_slabs.push_back(s);
  g_slab_phys_bytes.fetch_add(bytes, std::memory_order_relaxed);
  g_slab_count.fetch_add(1, std::memory_order_relaxed);
  *heap_out = heap; *off_out = 0; *slab_out = s;
  return S_OK;
}
inline void comm_slab_free(void* slab, unsigned long long off, unsigned long long len) {
  if (!slab) return;
  auto* s = static_cast<CommSlab*>(slab);
  len = (len + 4095) & ~4095ull;
  ID3D12Heap* drop_heap = nullptr;
  {
    std::lock_guard guard(g_slab_mu);
    bool found = false;
    for (auto* p : g_slabs) if (p == s) { found = true; break; }
    if (!found) return;
    auto it = s->free.begin();
    while (it != s->free.end() && it->off < off) ++it;
    it = s->free.insert(it, CommSlab::Blk{off, len});
    if (it + 1 != s->free.end() && it->off + it->len == (it + 1)->off) {
      it->len += (it + 1)->len; s->free.erase(it + 1);
    }
    if (it != s->free.begin() && (it - 1)->off + (it - 1)->len == it->off) {
      (it - 1)->len += it->len; s->free.erase(it);
    }
    if (s->live > 0) --s->live;
    if (s->live == 0) {
      for (size_t i = 0; i < g_slabs.size(); ++i)
        if (g_slabs[i] == s) { g_slabs.erase(g_slabs.begin() + i); break; }
      g_slab_phys_bytes.fetch_sub(s->bytes, std::memory_order_relaxed);
      g_slab_count.fetch_sub(1, std::memory_order_relaxed);
      g_slab_freed_bytes.fetch_add(s->bytes, std::memory_order_relaxed);
      drop_heap = s->heap; s->heap = nullptr; delete s;
    }
  }
  if (drop_heap) drop_heap->Release();
}
// H2: hook instalado en d3d12_trace.h (OneSDiagnosticDevice ctor). Envuelve
// el recurso committed recien creado y devuelve el wrapper (QI a iid); el
// caller libera su ref al raw. Contract: raw viene con 1 ref del caller.
// .564: slab!=null si el raw es un placed resource de un slab compacto H3;
// el wrapper debe llamar comm_slab_free(slab,slab_off,slab_len) al soltar raw.
using CommWrapFn = HRESULT (*)(void* owner_dev, void* nat_dev, ID3D12Resource* raw,
                               const D3D12_RESOURCE_DESC& desc, unsigned long long alloc,
                               unsigned long long logical, bool default_heap,
                               void* slab, unsigned long long slab_off,
                               unsigned long long slab_len, const GUID& iid, void** out);
inline CommWrapFn g_comm_wrap_hook = nullptr;
}  // namespace trt_one_s

// Only on explicitly selected diagnostic devices. The PC title reserves
// multiple identical pools in advance. Delay a pool until D3D needs it.
// Keep one native heap per pool, preserving all placement offsets and aliases.
// These are private heaps for placed resources only. No tiled resources,
// external handles or protected/shared heaps. Only the single-buffer
// specialization below is used with CPU-visible upload memory.
// A later 992 MiB upload pool that overlaps a live one is created as a
// non-resident heap (CREATE_NOT_RESIDENT), gets one placed buffer on bind and
// is made resident through EnqueueMakeResident(RESIDENCY_FLAG_NONE) plus a
// waited fence. Any failure falls back to the committed eager allocation.
namespace {
class OneSHeap final : public ID3D12Heap1 {
  ID3D12Device9 *const owner_, *const device_;
  const D3D12_HEAP_DESC desc_;
  const bool v1_;
  std::atomic<ULONG> refs_{1};
  std::mutex mutex_;
  ID3D12Heap* heap_{};
  ID3D12Resource* upload_;
  const bool lazy_upload_;
  bool resident_{};
  bool gpu_charged_{};
  bool lazy_pending_{};
  std::wstring name_;
  bool has_priority_{};
  D3D12_RESIDENCY_PRIORITY priority_{D3D12_RESIDENCY_PRIORITY_NORMAL};
  inline static std::mutex list_mutex_;
  inline static OneSHeap* list_=nullptr;
  inline static ID3D12Resource* primary_upload_=nullptr;
  inline static ID3D12Heap* primary_upload_heap_=nullptr;  // keeps a lazy primary's heap alive
  inline static std::atomic<UINT> counter_{0};
  inline static std::atomic<UINT> pending_lazy_{0};        // lazy 992 MiB heaps created but not bound yet
  // 0 auto (eager first, non-resident when another upload heap is live),
  // 1 eager, 2 non-resident, 3 simulated residency failure, 4 simulated
  // non-resident heap creation failure. 3 and 4 exist only for tests.
  inline static std::atomic<unsigned> upload_policy_{0};
  inline static std::atomic<unsigned> low_priority_{0};
  inline static std::atomic<unsigned> defer_transfer_{0};
  inline static std::atomic<unsigned> deferred_low_{0};
  // Opt-in (defer_place): 1 = placed textures, 2 = placed textures and buffers.
  // A deferred pool whose first placement is much smaller than the pool is
  // backed by per-resource committed allocations instead of materializing the
  // whole heap; memory then tracks live resources and is freed on their release.
  inline static std::atomic<unsigned> defer_place_{0};
  inline static std::atomic<unsigned> virtual_places_{0};
  inline static std::atomic<unsigned long long> virtual_bytes_{0};
  inline static std::atomic<unsigned long long> virtual_heap_bytes_{0};
  // .392: honest memory accounting for deferred pools. A deferred proxy that
  // is still unmaterialized counts in deferred_pool_bytes_ (logical pool
  // bytes, not committed). Once virtualized per resource, its committed
  // allocations count in virtual_live_bytes_, capped per pool at the pool
  // size so reuse of a placement never double counts; materialized pools are
  // in the GPU ledger (gpu_charge) instead. The three sets are disjoint.
  inline static std::atomic<unsigned long long> virtual_live_bytes_{0};
  inline static std::atomic<unsigned long long> deferred_pool_bytes_{0};
  bool virtual_heap_{};  // decided under mutex_: per-resource backing in use
  unsigned long long virtual_live_{};  // committed bytes on this virtual pool, capped
  bool counted_deferred_{};            // pool bytes currently in deferred_pool_bytes_
  inline static std::atomic<UINT> upload_live_{0};
  inline static std::atomic<UINT> lazy_count_{0};
  inline static std::atomic<UINT> resident_count_{0};
  inline static std::atomic<UINT> fallback_count_{0};
  inline static std::atomic<UINT> wait_count_{0};
  inline static std::atomic<UINT> timeout_count_{0};
  static constexpr unsigned long long residency_timeout_ms=20000;
  OneSHeap* next_{};
  const UINT serial_=++counter_;

  OneSHeap(ID3D12Device9* owner,ID3D12Device9* device,
           const D3D12_HEAP_DESC& d,bool v1,ID3D12Resource* upload=nullptr,
           bool lazy=false,ID3D12Heap* heap=nullptr,bool charged=false)
      :owner_(owner),device_(device),desc_(d),v1_(v1),heap_(heap),
       upload_(upload),lazy_upload_(lazy),gpu_charged_(charged) {
    if(upload_||lazy_upload_)++upload_live_;
    if(lazy_upload_){++lazy_count_;++pending_lazy_;lazy_pending_=true;}
    if(!heap_ && !upload_ && !lazy_upload_) {
      counted_deferred_=true;
      deferred_pool_bytes_.fetch_add(desc_.SizeInBytes,std::memory_order_relaxed);
      publish_deferred();
    }
    owner_->AddRef();
    std::lock_guard guard(list_mutex_);
    next_=list_;
    list_=this;
  }
  ~OneSHeap() {
    bool primary=false;
    {
      std::lock_guard guard(list_mutex_);
      auto** p=&list_;
      while(*p && *p!=this)p=&(*p)->next_;
      if(*p)*p=next_;
      // A published primary stays alive in primary_upload_ after this proxy
      // dies, so its ledger charge must stay too.
      primary=upload_ && primary_upload_==upload_;
    }
    if(lazy_pending_)pending_lazy_.fetch_sub(1,std::memory_order_relaxed);
    if(counted_deferred_){deferred_pool_bytes_.fetch_sub(desc_.SizeInBytes,std::memory_order_relaxed);counted_deferred_=false;}
    if(virtual_live_){virtual_live_bytes_.fetch_sub(virtual_live_,std::memory_order_relaxed);virtual_live_=0;}
    publish_deferred();
    if(!primary)gpu_release();
    if(upload_)upload_->Release();
    if(heap_)heap_->Release();
    bool last=false;
    if(upload_||lazy_upload_)last=(upload_live_.fetch_sub(1,std::memory_order_relaxed)==1);
    if(last) {
      ID3D12Resource* drop_res=nullptr;
      ID3D12Heap* drop_heap=nullptr;
      {
        std::lock_guard guard(list_mutex_);
        drop_res=primary_upload_;primary_upload_=nullptr;
        drop_heap=primary_upload_heap_;primary_upload_heap_=nullptr;
      }
      if(drop_res) {
        // The published primary's charge was skipped by every proxy destructor;
        // discharge it once here when the last upload proxy goes away.
        trt_mem_budget_discharge_gpu(dedicated_bytes);
        drop_res->Release();
      }
      if(drop_heap)drop_heap->Release();
    }
    owner_->Release();
  }
  // GPU heap ledger: charged once per materialized native heap/resource.
  bool gpu_charge() {
    if(gpu_charged_)return true;
    if(trt_mem_budget_charge_gpu(desc_.SizeInBytes)!=0)return false;
    gpu_charged_=true;
    return true;
  }
  void gpu_release() {
    if(!gpu_charged_)return;
    trt_mem_budget_discharge_gpu(desc_.SizeInBytes);
    gpu_charged_=false;
  }
  HRESULT backing_locked(ID3D12Heap*& result,const char* reason,UINT64 offset=0,UINT64 width=0) {
    if(upload_ && !(lazy_upload_ && heap_))return E_INVALIDARG;
    if(!heap_) {
      D3D12_HEAP_DESC d=desc_;
      if(lazy_upload_)d.Flags=static_cast<D3D12_HEAP_FLAGS>(d.Flags|D3D12_HEAP_FLAG_CREATE_NOT_RESIDENT);
      HRESULT hr=v1_?device_->CreateHeap1(&d,nullptr,IID_PPV_ARGS(&heap_))
                      :device_->CreateHeap(&d,IID_PPV_ARGS(&heap_));
#if defined(_WIN32)
      if(FAILED(hr)) {
        using trim_t=BOOL(WINAPI*)(HANDLE);
        trim_t trim=nullptr;
        HMODULE kb=GetModuleHandleW(L"kernel32.dll");
        if(kb)trim=reinterpret_cast<trim_t>(GetProcAddress(kb,"K32EmptyWorkingSet"));
        if(!trim){
          HMODULE pa=GetModuleHandleW(L"psapi.dll");
          if(!pa)pa=LoadLibraryW(L"psapi.dll");
          if(pa)trim=reinterpret_cast<trim_t>(GetProcAddress(pa,"EmptyWorkingSet"));
        }
        bool ok=false;
        if(trim)ok=trim(GetCurrentProcess())!=0;
        char tm[160];
        snprintf(tm,sizeof(tm),"gpu-test: backing trim #%u bytes=%llu ok=%d hr=%08lx",
            serial_,(unsigned long long)desc_.SizeInBytes,ok?1:0,(unsigned long)hr);
        trt_core_log(tm);
        if(ok){
          heap_=nullptr;
          hr=v1_?device_->CreateHeap1(&d,nullptr,IID_PPV_ARGS(&heap_))
                  :device_->CreateHeap(&d,IID_PPV_ARGS(&heap_));
        }
      }
#endif
      if(FAILED(hr)) {
        char msg[216];
        snprintf(msg,sizeof(msg),"gpu-test: backing #%u bytes=%llu reason=%s at=%llu width=%llu hr=%08lx",
            serial_,desc_.SizeInBytes,reason,offset,width,(unsigned long)hr);
        trt_core_log(msg);
        return hr;
      }
      if(!heap_)return E_UNEXPECTED;
      if(!gpu_charge()) {
        char msg[200];
        snprintf(msg,sizeof(msg),"gpu-test: backing #%u bytes=%llu reason=%s refused by gpu ledger live=%llu MiB",
            serial_,desc_.SizeInBytes,reason,
            (unsigned long long)(trt_mem_budget_gpu_live()>>20));
        trt_core_log(msg);
        heap_->Release();
        heap_=nullptr;
        return E_OUTOFMEMORY;
      }
      if(counted_deferred_) {
        deferred_pool_bytes_.fetch_sub(desc_.SizeInBytes,std::memory_order_relaxed);
        counted_deferred_=false;
        publish_deferred();
      }
      {
        char msg[240];
        snprintf(msg,sizeof(msg),"gpu-test: backing #%u bytes=%llu reason=%s at=%llu width=%llu hr=%08lx gpu_live=%llu MiB",
            serial_,desc_.SizeInBytes,reason,offset,width,(unsigned long)hr,
            (unsigned long long)(trt_mem_budget_gpu_live()>>20));
        trt_core_log(msg);
      }
      if(has_priority_) {
        ID3D12Pageable* object=heap_;
        const auto result=device_->SetResidencyPriority(1,&object,&priority_);
        if(FAILED(result)) {
          trt_core_log("gpu-test: driver rejected deferred residency priority");
          gpu_release();
          heap_->Release();
          heap_=nullptr;
          return result;
        }
      } else if(deferred_low_.load(std::memory_order_relaxed)) {
        // Opt-in (defer_low=1): a deferred pool the guest touched once is the
        // first eviction candidate instead of staying NORMAL until the ceiling.
        ID3D12Pageable* object=heap_;
        const D3D12_RESIDENCY_PRIORITY low=D3D12_RESIDENCY_PRIORITY_LOW;
        if(FAILED(device_->SetResidencyPriority(1,&object,&low)))
          trt_core_log("gpu-test: driver rejected deferred low priority");
      }
      if(!name_.empty())heap_->SetName(name_.c_str());
    }
    result=heap_;
    return S_OK;
  }
  HRESULT backing(ID3D12Heap*& result,const char* reason,UINT64 offset=0,UINT64 width=0) {
    std::lock_guard guard(mutex_);
    return backing_locked(result,reason,offset,width);
  }
  HRESULT pageable(ID3D12Pageable*& out,const char* why) {
    std::lock_guard guard(mutex_);
    if(upload_ && !(lazy_upload_ && heap_)){out=upload_;return S_OK;}
    if(heap_){out=heap_;return S_OK;}
    if(upload_){out=upload_;return S_OK;}
    ID3D12Heap* h=nullptr;
    const HRESULT hr=backing_locked(h,why);
    if(FAILED(hr))return hr;
    out=h;
    return S_OK;
  }
  static HRESULT create_committed(ID3D12Device9* dev,const D3D12_HEAP_DESC& d,ID3D12Resource*& res) {
    res=nullptr;
    D3D12_RESOURCE_DESC buf{};
    buf.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;
    buf.Width=d.SizeInBytes;buf.Height=1;buf.MipLevels=1;buf.DepthOrArraySize=1;
    buf.SampleDesc.Count=1;buf.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    D3D12_HEAP_PROPERTIES hp=d.Properties;
    hp.CreationNodeMask=hp.VisibleNodeMask=1;
    const HRESULT hr=dev->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&buf,
            D3D12_RESOURCE_STATE_GENERIC_READ,nullptr,IID_PPV_ARGS(&res));
    if(FAILED(hr))return hr;
    if(!res)return E_UNEXPECTED;
    if(res->GetDesc().Width!=d.SizeInBytes || !res->GetGPUVirtualAddress()){
      res->Release();res=nullptr;return E_FAIL;
    }
    return S_OK;
  }
  static bool want_lazy() {
    const unsigned p=upload_policy_.load(std::memory_order_relaxed);
    if(p==1)return false;
    if(p>=2)return true;
    return upload_live_.load(std::memory_order_relaxed)!=0;
  }
  HRESULT commit_fallback_locked(REFIID iid,void** out,const char* reason,HRESULT cause) {
    if(heap_){gpu_release();heap_->Release();heap_=nullptr;}
    ID3D12Resource* res=nullptr;
    const HRESULT made=create_committed(device_,desc_,res);
    ++fallback_count_;
    char msg[200];
    snprintf(msg,sizeof(msg),"one-local: upload fallback #%u reason=%s cause=%08lx hr=%08lx",
        serial_,reason,(unsigned long)cause,(unsigned long)made);
    trt_core_log(msg);
    if(FAILED(made)||!res)return FAILED(made)?made:E_UNEXPECTED;
    if(!name_.empty())res->SetName(name_.c_str());
    if(!gpu_charge()) {
      char gm[168];
      snprintf(gm,sizeof(gm),"one-local: upload fallback refused by gpu ledger bytes=%llu live=%llu MiB",
          (unsigned long long)desc_.SizeInBytes,
          (unsigned long long)(trt_mem_budget_gpu_live()>>20));
      trt_core_log(gm);
      res->Release();
      return E_OUTOFMEMORY;
    }
    upload_=res;
    if(has_priority_) {
      ID3D12Pageable* object=res;
      const HRESULT pr=device_->SetResidencyPriority(1,&object,&priority_);
      if(FAILED(pr))trt_core_log("one-local: fallback priority rejected");
    }
    const HRESULT hr=res->QueryInterface(iid,out);
    if(FAILED(hr)){upload_=nullptr;res->Release();}
    return hr;
  }
  HRESULT lazy_bind(const D3D12_RESOURCE_DESC1& d,REFIID iid,void** out) {
    std::lock_guard guard(mutex_);
    if(upload_)return upload_->QueryInterface(iid,out);
    if(!heap_)return E_UNEXPECTED;
    HRESULT hr=S_OK;
    if(!resident_) {
      if(upload_policy_.load()==3)return commit_fallback_locked(iid,out,"policy",E_OUTOFMEMORY);
      ID3D12Fence* fence=nullptr;
      hr=device_->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence));
      if(FAILED(hr)||!fence) {
        if(fence)fence->Release();
        return commit_fallback_locked(iid,out,"fence",hr);
      }
      ID3D12Pageable* object=heap_;
      constexpr UINT64 target=1;
      hr=device_->EnqueueMakeResident(D3D12_RESIDENCY_FLAG_NONE,1,&object,fence,target);
      if(SUCCEEDED(hr)) {
        const unsigned long long until=GetTickCount64()+residency_timeout_ms;
        unsigned long long check=GetTickCount64();
        while(fence->GetCompletedValue()<target && GetTickCount64()<until) {
          Sleep(1);
          const unsigned long long now=GetTickCount64();
          if(now>=check) {
            check=now+250;
            const HRESULT gone=device_->GetDeviceRemovedReason();
            if(FAILED(gone)){hr=gone;break;}
          }
        }
        if(SUCCEEDED(hr) && fence->GetCompletedValue()<target) {
          const HRESULT gone=device_->GetDeviceRemovedReason();
          hr=FAILED(gone)?gone:HRESULT_FROM_WIN32(WAIT_TIMEOUT);
        }
        if(SUCCEEDED(hr))++wait_count_;
        else ++timeout_count_;
      }
      fence->Release();
      if(FAILED(hr))return commit_fallback_locked(iid,out,"resident",hr);
      resident_=true;
      if(lazy_pending_){pending_lazy_.fetch_sub(1,std::memory_order_relaxed);lazy_pending_=false;}
      ++resident_count_;
      char msg[160];
      snprintf(msg,sizeof(msg),"one-local: nonresident upload #%u resident bytes=%llu",
          serial_,(unsigned long long)desc_.SizeInBytes);
      trt_core_log(msg);
      if(has_priority_) {
        ID3D12Pageable* hint=heap_;
        const HRESULT pr=device_->SetResidencyPriority(1,&hint,&priority_);
        if(FAILED(pr))trt_core_log("one-local: resident priority rejected");
      }
    }
    ID3D12Resource* res=nullptr;
    hr=device_->CreatePlacedResource1(heap_,0,&d,D3D12_RESOURCE_STATE_GENERIC_READ,
        nullptr,__uuidof(ID3D12Resource),reinterpret_cast<void**>(&res));
    if(FAILED(hr)||!res) {
      if(res)res->Release();
      return commit_fallback_locked(iid,out,"placed",hr);
    }
    if(res->GetDesc().Width!=desc_.SizeInBytes || !res->GetGPUVirtualAddress()) {
      res->Release();
      return commit_fallback_locked(iid,out,"placed-desc",E_FAIL);
    }
    if(!name_.empty())res->SetName(name_.c_str());
    hr=res->QueryInterface(iid,out);
    if(FAILED(hr)){
      res->Release();
      if(out)*out=nullptr;
      return hr;
    }
    upload_=res;
    if(lazy_upload_) {
      // Publish the first placement so a later 992 MiB request aliases this
      // heap instead of creating a second one (dedicated() checks it first).
      std::lock_guard guard(list_mutex_);
      if(!primary_upload_) {
        primary_upload_=res;primary_upload_->AddRef();
        if(heap_ && !primary_upload_heap_){primary_upload_heap_=heap_;primary_upload_heap_->AddRef();}
      }
    }
    return S_OK;
  }
 public:
  // Only borrow from a caller with a valid, live COM reference.
  static OneSHeap* find(ID3D12DeviceChild* ptr) {
    if(!ptr)return nullptr;
    std::lock_guard guard(list_mutex_);
    for(auto* p=list_;p;p=p->next_)if(static_cast<ID3D12DeviceChild*>(p)==ptr)return p;
    return nullptr;
  }
  // The local title uses a dedicated 992 MiB upload heap for one raw
  // buffer. Back this particular heap with one real committed buffer. The
  // resource and the heap hold independent COM references. A second full
  // placement sees the same bytes; partial or different aliases fail closed.
  static constexpr UINT64 dedicated_bytes=992ull<<20;
  static void set_upload_policy(unsigned p){upload_policy_=p;}
  static unsigned upload_policy(){return upload_policy_.load();}
  static void set_low_priority(unsigned on){low_priority_=on;}
  static void set_defer_transfer(unsigned on){defer_transfer_=on;}
  static void set_deferred_low(unsigned on){deferred_low_=on;}
  static void set_defer_place(unsigned mode){defer_place_=mode;}
  static unsigned defer_place_mode(){return defer_place_.load();}
  static unsigned virtual_places(){return virtual_places_.load();}
  static unsigned long long virtual_bytes(){return virtual_bytes_.load();}
  static unsigned long long virtual_heap_bytes(){return virtual_heap_bytes_.load();}
  static unsigned long long deferred_committed_bytes(){return virtual_live_bytes_.load(std::memory_order_relaxed);}
  static unsigned long long deferred_pool_bytes(){return deferred_pool_bytes_.load(std::memory_order_relaxed);}
  static void publish_deferred(){
    auto& g=trt_one_s::gpu;
    g.deferred_committed_mib=static_cast<uint32_t>(virtual_live_bytes_.load(std::memory_order_relaxed)>>20);
    g.deferred_pool_mib=static_cast<uint32_t>(deferred_pool_bytes_.load(std::memory_order_relaxed)>>20);
  }
  // .554: foto de los proxies vivos para el endpoint de drop (diagnostico).
  // No toma mutex_ para no invertir el orden con lazy_bind (mutex_->list_mutex_).
  struct Stats {
    unsigned proxies=0,materialized=0,unmaterialized=0,virtual_pools=0;
    unsigned long long materialized_bytes=0,deferred_bytes=0,virtual_pool_bytes=0,virtual_live=0;
  };
  static Stats stats(){
    Stats s;
    std::lock_guard guard(list_mutex_);
    for(const OneSHeap* p=list_;p;p=p->next_){
      ++s.proxies;
      if(p->heap_){++s.materialized;s.materialized_bytes+=p->desc_.SizeInBytes;}
      else if(p->virtual_heap_){++s.virtual_pools;s.virtual_pool_bytes+=p->desc_.SizeInBytes;}
      else {++s.unmaterialized;s.deferred_bytes+=p->desc_.SizeInBytes;}
    }
    s.virtual_live=virtual_live_bytes_.load(std::memory_order_relaxed);
    return s;
  }
  D3D12_HEAP_PROPERTIES heap_properties() const { return desc_.Properties; }
  // A placement much smaller than its pool is worth backing per resource;
  // one that fills the pool keeps the materialized heap path.
  static constexpr bool virtual_pool_fits(unsigned long long alloc,unsigned long long heap_bytes) {
    return alloc && alloc+(1ull<<16) < heap_bytes;
  }
  // True when a placement on this unmaterialized deferred proxy should be
  // considered for per-resource committed backing.
  bool wants_virtual_place(unsigned mode, bool is_buffer) {
    if (!mode) return false;
    std::lock_guard guard(mutex_);
    if (upload_ || lazy_upload_ || heap_) return false;
    if (virtual_heap_) return true;
    if (mode < 2 && is_buffer) return false;
    return true;
  }
  // Back one placed resource with its own committed allocation. Returns S_OK
  // (*out set) when virtualized; E_OUTOFMEMORY to surface a real allocation
  // failure; any other failure means "not virtualized, use the heap path".
  template<class Desc>
  HRESULT virtual_committed(ID3D12Device9* dev,void* owner_dev,UINT64 offset,const Desc* source,
                            D3D12_RESOURCE_STATES state,const D3D12_CLEAR_VALUE* clear,
                            REFIID iid,void** out) {
    if(!dev || !source || !out)return E_FAIL;
    *out=nullptr;
    Desc d=*source;
    d.Alignment=0;  // committed resources use the default placement alignment
    D3D12_RESOURCE_ALLOCATION_INFO ai{};
    if constexpr(std::is_same_v<Desc,D3D12_RESOURCE_DESC1>) {
      D3D12_RESOURCE_ALLOCATION_INFO1 ai1{};
      ai=dev->GetResourceAllocationInfo2(0,1,&d,&ai1);
    } else {
      ai=dev->GetResourceAllocationInfo(0,1,&d);
    }
    const unsigned long long alloc=ai.SizeInBytes;
    // .564 H3 (defer_place=3): small-resource alignment 4 KiB. Si el driver lo
    // concede (ai.Alignment==4096) el recurso va en un slab compacto; si no,
    // sigue el camino committed de siempre (mode 1/2 intacto).
    Desc small_d=*source;
    small_d.Alignment=D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT;
    bool small_ok=false;
    unsigned long long small_alloc=0;
    if(defer_place_.load(std::memory_order_relaxed)==3 &&
       source->Dimension==D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
       source->SampleDesc.Count==1 &&
       !(source->Flags&(D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET|D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL))) {
      D3D12_RESOURCE_ALLOCATION_INFO sai{};
      if constexpr(std::is_same_v<Desc,D3D12_RESOURCE_DESC1>) {
        D3D12_RESOURCE_ALLOCATION_INFO1 sai1{};
        sai=dev->GetResourceAllocationInfo2(0,1,&small_d,&sai1);
      } else {
        sai=dev->GetResourceAllocationInfo(0,1,&small_d);
      }
      if(sai.Alignment==D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT && sai.SizeInBytes>0 &&
         sai.SizeInBytes<alloc) {
        small_ok=true; small_alloc=sai.SizeInBytes;
        const unsigned n=trt_one_s::g_slab_granted.fetch_add(1,std::memory_order_relaxed)+1;
        if(n==1 || !(n&1023)) {
          char m[176];
          snprintf(m,sizeof(m),"gpu-test: small-align granted #%u alloc=%llu stack64=%llu w=%llu h=%u fmt=%u",
                   n,small_alloc,alloc,(unsigned long long)(source->Width),(unsigned)source->Height,
                   (unsigned)source->Format);
          trt_core_log(m);
        }
      } else {
        const unsigned n=trt_one_s::g_slab_denied.fetch_add(1,std::memory_order_relaxed)+1;
        if(n<=4 || !(n&1023)) {
          char m[192];
          snprintf(m,sizeof(m),"gpu-test: small-align denied #%u align=%llu small=%llu default=%llu w=%llu h=%u fmt=%u mips=%u",
                   n,(unsigned long long)sai.Alignment,(unsigned long long)sai.SizeInBytes,alloc,
                   (unsigned long long)(source->Width),(unsigned)source->Height,
                   (unsigned)source->Format,(unsigned)source->MipLevels);
          trt_core_log(m);
        }
      }
    }
    std::lock_guard guard(mutex_);
    if(upload_ || lazy_upload_ || heap_)return E_FAIL;
    const bool first=!virtual_heap_;
    // A placement that fills the pool is the heap's original purpose: keep the
    // materialized heap (and its GPU-ledger charge) instead of per-resource
    // committed memory.
    if(first && !virtual_pool_fits(alloc,desc_.SizeInBytes))return E_FAIL;
    D3D12_HEAP_PROPERTIES hp=desc_.Properties;
    hp.CreationNodeMask=hp.VisibleNodeMask=1;
    // .560: crear siempre como ID3D12Resource crudo; el wrapper H2/H3 (si el
    // hook esta instalado) se lo queda y responde el QI a iid.
    ID3D12Resource* rawres=nullptr;
    HRESULT hr=E_FAIL;
    void* slab=nullptr;
    unsigned long long slab_off=0, used_alloc=alloc;
    if(small_ok) {
      ID3D12Heap* sh=nullptr;
      const HRESULT sh_hr=trt_one_s::comm_slab_alloc(dev,hp,small_alloc,&sh,&slab_off,&slab);
      if(SUCCEEDED(sh_hr) && sh) {
        if constexpr(std::is_same_v<Desc,D3D12_RESOURCE_DESC1>)
          hr=dev->CreatePlacedResource1(sh,slab_off,&small_d,state,clear,
                                        __uuidof(ID3D12Resource),reinterpret_cast<void**>(&rawres));
        else
          hr=dev->CreatePlacedResource(sh,slab_off,&small_d,state,clear,
                                       __uuidof(ID3D12Resource),reinterpret_cast<void**>(&rawres));
        if(FAILED(hr) || !rawres) {
          static std::atomic<unsigned> small_fail{0};
          if(small_fail.fetch_add(1)<8) {
            char msg[192];
            snprintf(msg,sizeof(msg),"gpu-test: small placed fail heap=#%u bytes=%llu width=%llu height=%u fmt=%u hr=%08lx",
                     serial_,small_alloc,(unsigned long long)(source->Width),(unsigned)source->Height,
                     (unsigned)source->Format,(unsigned long)hr);
            trt_core_log(msg);
          }
          if(rawres){rawres->Release();rawres=nullptr;}
          trt_one_s::comm_slab_free(slab,slab_off,small_alloc);
          slab=nullptr; slab_off=0;
        } else used_alloc=small_alloc;
      } else slab=nullptr;
    }
    if(!rawres) {
      if constexpr(std::is_same_v<Desc,D3D12_RESOURCE_DESC1>)
        hr=dev->CreateCommittedResource2(&hp,D3D12_HEAP_FLAG_NONE,&d,state,clear,nullptr,
                                         __uuidof(ID3D12Resource),reinterpret_cast<void**>(&rawres));
      else
        hr=dev->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&d,state,clear,
                                        __uuidof(ID3D12Resource),reinterpret_cast<void**>(&rawres));
    }
    if(FAILED(hr) || !rawres) {
      if(out)*out=nullptr;
      char msg[200];
      snprintf(msg,sizeof(msg),"gpu-test: placed-commit fail heap=#%u at=%llu bytes=%llu hr=%08lx",
               serial_,(unsigned long long)offset,alloc,(unsigned long)hr);
      trt_core_log(msg);
      return hr==E_OUTOFMEMORY?hr:E_FAIL;
    }
    D3D12_RESOURCE_DESC ds{};
    ds.Dimension=d.Dimension;ds.Width=d.Width;ds.Height=d.Height;
    ds.DepthOrArraySize=d.DepthOrArraySize;ds.MipLevels=d.MipLevels;ds.Format=d.Format;
    ds.SampleDesc=d.SampleDesc;ds.Layout=d.Layout;ds.Flags=d.Flags;
    const unsigned long long logical=trt_one_s::comm_logical_bytes(d);
    const bool default_heap=desc_.Properties.Type==D3D12_HEAP_TYPE_DEFAULT;
    HRESULT wh=E_FAIL;
    if(trt_one_s::g_comm_wrap_hook)
      wh=trt_one_s::g_comm_wrap_hook(owner_dev,dev,rawres,ds,used_alloc,logical,default_heap,
                                     slab,slab_off,small_alloc,iid,out);
    if(SUCCEEDED(wh) && *out) {
      // el wrapper toma la ownership de la ref de creacion de rawres (core_->real)
    } else {
      // anomalo (sin wrapper): el slab no se libera porque raw sigue vivo.
      hr=rawres->QueryInterface(iid,out);
      rawres->Release();
      if(FAILED(hr)) {if(out)*out=nullptr;return hr;}
    }
    if(first) {
      virtual_heap_=true;
      virtual_heap_bytes_.fetch_add(desc_.SizeInBytes,std::memory_order_relaxed);
      if(counted_deferred_) {
        deferred_pool_bytes_.fetch_sub(desc_.SizeInBytes,std::memory_order_relaxed);
        counted_deferred_=false;
      }
    }
    {
      const unsigned long long room=desc_.SizeInBytes>virtual_live_?desc_.SizeInBytes-virtual_live_:0;
      const unsigned long long add=used_alloc<room?used_alloc:room;
      if(add){virtual_live_+=add;virtual_live_bytes_.fetch_add(add,std::memory_order_relaxed);}
    }
    publish_deferred();
    const unsigned n=virtual_places_.fetch_add(1,std::memory_order_relaxed)+1;
    const unsigned long long total=virtual_bytes_.fetch_add(used_alloc,std::memory_order_relaxed)+used_alloc;
    if(n<=16 || !(n&31)) {
      char msg[280];
      snprintf(msg,sizeof(msg),
          "gpu-test: placed-commit #%u heap=#%u at=%llu bytes=%llu dim=%u width=%llu height=%u alloc=%llu small=%d heap_bytes=%llu total=%llu MiB",
          n,serial_,(unsigned long long)offset,used_alloc,(unsigned)d.Dimension,
          (unsigned long long)d.Width,(unsigned)d.Height,used_alloc,slab?1:0,
          (unsigned long long)desc_.SizeInBytes,total>>20);
      trt_core_log(msg);
    }
    return S_OK;
  }
  static UINT upload_live(){return upload_live_.load();}
  static UINT upload_lazy_total(){return lazy_count_.load();}
  static UINT upload_resident_total(){return resident_count_.load();}
  static UINT upload_fallbacks(){return fallback_count_.load();}
  static UINT upload_residency_waits(){return wait_count_.load();}
  static UINT upload_residency_timeouts(){return timeout_count_.load();}
  static bool accepts_upload(const D3D12_HEAP_DESC* d,REFIID iid,void** out) {
    if(!d || !out || (iid!=__uuidof(ID3D12Heap) && iid!=__uuidof(ID3D12Heap1)))return false;
    const auto& p=d->Properties;
    return d->SizeInBytes==dedicated_bytes && d->Alignment==D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT &&
           d->Flags==D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS && p.Type==D3D12_HEAP_TYPE_UPLOAD &&
           p.CPUPageProperty==D3D12_CPU_PAGE_PROPERTY_UNKNOWN && p.MemoryPoolPreference==D3D12_MEMORY_POOL_UNKNOWN &&
           p.VisibleNodeMask<=1 && p.CreationNodeMask<=1;
  }
  static HRESULT dedicated(ID3D12Device9* owner,ID3D12Device9* dev,const D3D12_HEAP_DESC* d,REFIID iid,void** out) {
    if(!accepts_upload(d,iid,out))return E_INVALIDARG;
    *out=nullptr;
    ID3D12Resource* shared=nullptr;
    {
      std::lock_guard guard(list_mutex_);
      if(primary_upload_){shared=primary_upload_;shared->AddRef();}
    }
    if(!shared && want_lazy() && pending_lazy_.load(std::memory_order_relaxed)) {
      // A second full request can arrive before the first lazy heap is bound.
      // Wait briefly for its placed resource so it aliases the same 992 MiB
      // heap instead of creating a second one.
      for(int i=0;i<2000 && !shared && pending_lazy_.load(std::memory_order_relaxed);++i) {
        Sleep(1);
        std::lock_guard guard(list_mutex_);
        if(primary_upload_){shared=primary_upload_;shared->AddRef();}
      }
    }
    if(shared) {
      auto* proxy=new(std::nothrow) OneSHeap(owner,dev,*d,true,shared);
      if(!proxy){shared->Release();return E_OUTOFMEMORY;}
      char msg[168];
      snprintf(msg,sizeof(msg),"one-local: upload alias #%u bytes=%llu live=%u shared-primary",
          proxy->serial_,(unsigned long long)d->SizeInBytes,(unsigned)upload_live_.load());
      trt_core_log(msg);
      *out=static_cast<ID3D12Heap1*>(proxy);
      return S_OK;
    }
    if(want_lazy()) {
      ID3D12Heap* heap=nullptr;
      HRESULT hr=E_FAIL;
      if(upload_policy_.load()==4)hr=E_OUTOFMEMORY;
      else {
        D3D12_HEAP_DESC real=*d;
        real.Flags=static_cast<D3D12_HEAP_FLAGS>(d->Flags|D3D12_HEAP_FLAG_CREATE_NOT_RESIDENT);
        hr=dev->CreateHeap1(&real,nullptr,IID_PPV_ARGS(&heap));
      }
      if(SUCCEEDED(hr) && heap) {
        if(trt_mem_budget_charge_gpu(d->SizeInBytes)!=0) {
          char gm[168];
          snprintf(gm,sizeof(gm),"one-local: lazy upload heap refused by gpu ledger bytes=%llu live=%llu MiB",
              (unsigned long long)d->SizeInBytes,
              (unsigned long long)(trt_mem_budget_gpu_live()>>20));
          trt_core_log(gm);
          heap->Release();
          return E_OUTOFMEMORY;
        }
        auto* proxy=new(std::nothrow) OneSHeap(owner,dev,*d,true,nullptr,true,heap,true);
        if(!proxy){trt_mem_budget_discharge_gpu(d->SizeInBytes);heap->Release();return E_OUTOFMEMORY;}
        if(low_priority_.load(std::memory_order_relaxed))proxy->priority(D3D12_RESIDENCY_PRIORITY_LOW);
        char msg[168];
        snprintf(msg,sizeof(msg),"one-local: nonresident upload heap #%u bytes=%llu flags=%x live=%u",
            proxy->serial_,(unsigned long long)d->SizeInBytes,
            (unsigned)(d->Flags|D3D12_HEAP_FLAG_CREATE_NOT_RESIDENT),(unsigned)upload_live_.load());
        trt_core_log(msg);
        *out=static_cast<ID3D12Heap1*>(proxy);
        return S_OK;
      }
      if(heap)heap->Release();
      ++fallback_count_;
      char msg[168];
      snprintf(msg,sizeof(msg),"one-local: nonresident heap create bytes=%llu hr=%08lx committed fallback",
          (unsigned long long)d->SizeInBytes,(unsigned long)hr);
      trt_core_log(msg);
    }
    ID3D12Resource* res=nullptr;
    const HRESULT hr=create_committed(dev,*d,res);
    if(FAILED(hr))return hr;
    if(!res)return E_UNEXPECTED;
    if(low_priority_.load(std::memory_order_relaxed)) {
      ID3D12Pageable* object=res;
      const D3D12_RESIDENCY_PRIORITY pr=D3D12_RESIDENCY_PRIORITY_LOW;
      dev->SetResidencyPriority(1,&object,&pr);
    }
    if(trt_mem_budget_charge_gpu(d->SizeInBytes)!=0) {
      char gm[168];
      snprintf(gm,sizeof(gm),"one-local: upload primary refused by gpu ledger bytes=%llu live=%llu MiB",
          (unsigned long long)d->SizeInBytes,
          (unsigned long long)(trt_mem_budget_gpu_live()>>20));
      trt_core_log(gm);
      res->Release();
      return E_OUTOFMEMORY;
    }
    auto* proxy=new(std::nothrow) OneSHeap(owner,dev,*d,true,res,false,nullptr,true);
    if(!proxy){trt_mem_budget_discharge_gpu(d->SizeInBytes);res->Release();return E_OUTOFMEMORY;}
    {
      std::lock_guard guard(list_mutex_);
      if(!primary_upload_){primary_upload_=res;primary_upload_->AddRef();}
    }
    *out=static_cast<ID3D12Heap1*>(proxy);
    return S_OK;
  }
  bool dedicated_upload()const{return upload_!=nullptr || lazy_upload_;}
  bool lazy_upload()const{return lazy_upload_;}
  bool is_resident(){std::lock_guard guard(mutex_);return resident_;}
  template<class Desc>
  HRESULT bind_upload(UINT64 offset,const Desc* d,D3D12_RESOURCE_STATES state,
                      const D3D12_CLEAR_VALUE* clear,REFIID iid,void** out){
    if(out)*out=nullptr;
    if(!dedicated_upload() || offset || !d || clear || d->Dimension!=D3D12_RESOURCE_DIMENSION_BUFFER ||
       d->Width!=desc_.SizeInBytes || d->Height!=1 || d->DepthOrArraySize!=1 ||
       d->MipLevels!=1 || d->Format!=DXGI_FORMAT_UNKNOWN || d->SampleDesc.Count!=1 ||
       d->SampleDesc.Quality || d->Layout!=D3D12_TEXTURE_LAYOUT_ROW_MAJOR || d->Flags ||
       (d->Alignment && d->Alignment!=D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT) ||
       state!=D3D12_RESOURCE_STATE_GENERIC_READ)return E_INVALIDARG;
    if constexpr (requires{d->SamplerFeedbackMipRegion;}){
      const auto& mip=d->SamplerFeedbackMipRegion;
      if(mip.Width || mip.Height || mip.Depth)return E_INVALIDARG;
    }
    if(lazy_upload_){
      if(!out){
        if(iid==__uuidof(IUnknown) || iid==__uuidof(ID3D12Object) ||
           iid==__uuidof(ID3D12DeviceChild) || iid==__uuidof(ID3D12Pageable) ||
           iid==__uuidof(ID3D12Resource) || iid==__uuidof(ID3D12Resource1) ||
           iid==__uuidof(ID3D12Resource2))return S_FALSE;
        return E_NOINTERFACE;
      }
      D3D12_RESOURCE_DESC1 bd{};
      bd.Dimension=d->Dimension;bd.Alignment=d->Alignment;bd.Width=d->Width;
      bd.Height=d->Height;bd.DepthOrArraySize=d->DepthOrArraySize;bd.MipLevels=d->MipLevels;
      bd.Format=d->Format;bd.SampleDesc=d->SampleDesc;bd.Layout=d->Layout;bd.Flags=d->Flags;
      return lazy_bind(bd,iid,out);
    }
    void* alias=nullptr;
    const HRESULT hr=upload_->QueryInterface(iid,out?out:&alias);
    if(!out && SUCCEEDED(hr)){
      if(alias)static_cast<IUnknown*>(alias)->Release();
      return S_FALSE;
    }
    return hr;
  }
  static bool eligible(const D3D12_HEAP_DESC* d,REFIID iid,void** out) {
    if (!d||!out||(iid!=__uuidof(ID3D12Heap)&&iid!=__uuidof(ID3D12Heap1)))return false;
    const auto& p=d->Properties;
    // Opt-in (defer_transfer=1): single-buffer UPLOAD/READBACK pools (#15 258 MiB,
    // #25 66 MiB in the observed title) defer like DEFAULT ones instead of being
    // created eager. The 992 MiB dedicated heap stays on its own path.
    const bool valid_align = d->Alignment==D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT ||
                             d->Alignment==D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT;
    const bool transfer = defer_transfer_.load(std::memory_order_relaxed) &&
        (p.Type==D3D12_HEAP_TYPE_UPLOAD || p.Type==D3D12_HEAP_TYPE_READBACK) &&
        p.CPUPageProperty==D3D12_CPU_PAGE_PROPERTY_UNKNOWN &&
        p.MemoryPoolPreference==D3D12_MEMORY_POOL_UNKNOWN && p.CreationNodeMask<=1 && p.VisibleNodeMask<=1 &&
        d->SizeInBytes!=(992ull<<20) && d->SizeInBytes<=(384ull<<20) &&
        d->Alignment && d->SizeInBytes%D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT==0 &&
        d->Flags==D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS && valid_align;
    return transfer || (p.Type==D3D12_HEAP_TYPE_DEFAULT && p.CPUPageProperty==D3D12_CPU_PAGE_PROPERTY_UNKNOWN &&
        p.MemoryPoolPreference==D3D12_MEMORY_POOL_UNKNOWN && p.CreationNodeMask<=1 && p.VisibleNodeMask<=1 &&
        d->SizeInBytes<=(384ull<<20) && d->SizeInBytes%D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT==0 &&
        ((d->Flags==D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES && d->SizeInBytes>=(4ull<<20) &&
           (d->Alignment==D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT ||
            d->Alignment==D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT)) ||
         (d->Flags==D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES && d->SizeInBytes>=(4ull<<20) &&
           (d->Alignment==D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT ||
            d->Alignment==D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT)) ||
         (d->Flags==D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS && d->SizeInBytes>=(4ull<<20) && valid_align)));
  }
  static HRESULT create(ID3D12Device9* owner,ID3D12Device9* dev,
                        const D3D12_HEAP_DESC* d,REFIID iid,void** out,bool v1) {
    *out=nullptr;
    const HRESULT hr=v1?dev->CreateHeap1(d,nullptr,iid,nullptr):dev->CreateHeap(d,iid,nullptr);
    if(hr!=S_FALSE) {
      // A driver without the validation-only path gets the native call.
      return v1?dev->CreateHeap1(d,nullptr,iid,out):dev->CreateHeap(d,iid,out);
    }
    auto* proxy=new(std::nothrow) OneSHeap(owner,dev,*d,v1);
    if(!proxy)return E_OUTOFMEMORY;
    *out=static_cast<ID3D12Heap1*>(proxy);
    char msg[124];
    snprintf(msg,sizeof(msg),"gpu-test: deferred #%u bytes=%llu flags=%x",proxy->serial_,d->SizeInBytes,d->Flags);
    trt_core_log(msg);
    return S_OK;
  }
  static HRESULT unwrap(ID3D12Heap*& h,UINT64 offset,UINT64 width) {
    auto* p=find(h);
    return p?p->backing(h,"placement",offset,width):S_OK;
  }
  // This hint selects which allocations to evict first. Cache it while
  // the logical heap has no physical pages. Serialize with first placement.
  HRESULT priority(D3D12_RESIDENCY_PRIORITY value) {
    std::lock_guard guard(mutex_);
    ID3D12Pageable* object=nullptr;
    if(lazy_upload_ && heap_) {
      if(!resident_){priority_=value;has_priority_=true;return S_OK;}
      object=heap_;
    } else if(upload_) {
      object=upload_;
    } else if(heap_) {
      object=heap_;
    } else {
      priority_=value;
      has_priority_=true;
      return S_OK;
    }
    return device_->SetResidencyPriority(1,&object,&value);
  }
  static HRESULT priorities(ID3D12Device9* dev,UINT n,ID3D12Pageable* const* src,
                             const D3D12_RESIDENCY_PRIORITY* values) {
    if(!n||!src||!values)return dev->SetResidencyPriority(n,src,values);
    UINT start=0;
    for(UINT i=0;i<n;++i) {
      auto* p=find(src[i]);
      if(!p)continue;
      if(start<i) {
        const auto hr=dev->SetResidencyPriority(i-start,src+start,values+start);
        if(FAILED(hr))return hr;
      }
      const auto hr=p->priority(values[i]);
      if(FAILED(hr))return hr;
      start=i+1;
    }
    return start==n?S_OK:dev->SetResidencyPriority(n-start,src+start,values+start);
  }
  static HRESULT pageables(UINT n,ID3D12Pageable* const*& src,
                            std::vector<ID3D12Pageable*>& storage,const char* why) {
    if(!src||!n)return S_OK;
    for(UINT i=0;i<n;++i) {
      auto* p=find(src[i]);
      if(!p)continue;
      if(storage.empty()) {
        try {storage.assign(src,src+n);} catch(...){return E_OUTOFMEMORY;}
      }
      ID3D12Pageable* object=nullptr;
      const HRESULT hr=p->pageable(object,why);
      if(FAILED(hr))return hr;
      storage[i]=object;
    }
    if(!storage.empty())src=storage.data();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid,void** out) override {
    if(!out)return E_POINTER;
    *out=nullptr;
    if(iid!=__uuidof(IUnknown)&&iid!=__uuidof(ID3D12Object)&&iid!=__uuidof(ID3D12DeviceChild)&&
       iid!=__uuidof(ID3D12Pageable)&&iid!=__uuidof(ID3D12Heap)&&iid!=__uuidof(ID3D12Heap1))return E_NOINTERFACE;
    AddRef();
    *out=static_cast<ID3D12Heap1*>(this);
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override{return ++refs_;}
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG r=--refs_;
    if(!r)delete this;
    return r;
  }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid,void** out) override{return owner_->QueryInterface(iid,out);}
  D3D12_HEAP_DESC STDMETHODCALLTYPE GetDesc() override{return desc_;}
  HRESULT STDMETHODCALLTYPE SetName(LPCWSTR name) override {
    std::lock_guard guard(mutex_);
    try{name_=name?name:L"";}catch(...){return E_OUTOFMEMORY;}
    if(upload_)return upload_->SetName(name);
    if(heap_)return heap_->SetName(name);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID key,UINT* size,void* data) override {
    std::lock_guard guard(mutex_);
    if(upload_)return upload_->GetPrivateData(key,size,data);
    ID3D12Heap* h=nullptr;
    const auto hr=backing_locked(h,"get-private");
    return FAILED(hr)?hr:h->GetPrivateData(key,size,data);
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID key,UINT size,const void* data) override {
    std::lock_guard guard(mutex_);
    if(upload_)return upload_->SetPrivateData(key,size,data);
    ID3D12Heap* h=nullptr;
    const auto hr=backing_locked(h,"set-private");
    return FAILED(hr)?hr:h->SetPrivateData(key,size,data);
  }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID key,const IUnknown* data) override {
    std::lock_guard guard(mutex_);
    if(upload_)return upload_->SetPrivateDataInterface(key,data);
    ID3D12Heap* h=nullptr;
    const auto hr=backing_locked(h,"interface");
    return FAILED(hr)?hr:h->SetPrivateDataInterface(key,data);
  }
  HRESULT STDMETHODCALLTYPE GetProtectedResourceSession(REFIID iid,void** out) override {
    std::lock_guard guard(mutex_);
    ID3D12Heap* h=nullptr;
    if(upload_){if(out)*out=nullptr;return E_NOINTERFACE;}
    HRESULT hr=backing_locked(h,"protection");
    if(FAILED(hr))return hr;
    ID3D12Heap1* h1=nullptr;
    hr=h->QueryInterface(IID_PPV_ARGS(&h1));
    if(FAILED(hr))return hr;
    hr=h1->GetProtectedResourceSession(iid,out);
    h1->Release();
    return hr;
  }
};
}
