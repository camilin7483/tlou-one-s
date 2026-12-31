#pragma once
#include <atomic>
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
  HRESULT virtual_committed(ID3D12Device9* dev,UINT64 offset,const Desc* source,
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
    std::lock_guard guard(mutex_);
    if(upload_ || lazy_upload_ || heap_)return E_FAIL;
    const bool first=!virtual_heap_;
    // A placement that fills the pool is the heap's original purpose: keep the
    // materialized heap (and its GPU-ledger charge) instead of per-resource
    // committed memory.
    if(first && !virtual_pool_fits(alloc,desc_.SizeInBytes))return E_FAIL;
    D3D12_HEAP_PROPERTIES hp=desc_.Properties;
    hp.CreationNodeMask=hp.VisibleNodeMask=1;
    HRESULT hr;
    if constexpr(std::is_same_v<Desc,D3D12_RESOURCE_DESC1>)
      hr=dev->CreateCommittedResource2(&hp,D3D12_HEAP_FLAG_NONE,&d,state,clear,nullptr,iid,out);
    else
      hr=dev->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&d,state,clear,iid,out);
    if(FAILED(hr)) {
      if(out)*out=nullptr;
      char msg[200];
      snprintf(msg,sizeof(msg),"gpu-test: placed-commit fail heap=#%u at=%llu bytes=%llu hr=%08lx",
               serial_,(unsigned long long)offset,alloc,(unsigned long)hr);
      trt_core_log(msg);
      return hr==E_OUTOFMEMORY?hr:E_FAIL;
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
      const unsigned long long add=alloc<room?alloc:room;
      if(add){virtual_live_+=add;virtual_live_bytes_.fetch_add(add,std::memory_order_relaxed);}
    }
    publish_deferred();
    const unsigned n=virtual_places_.fetch_add(1,std::memory_order_relaxed)+1;
    const unsigned long long total=virtual_bytes_.fetch_add(alloc,std::memory_order_relaxed)+alloc;
    if(n<=16 || !(n&31)) {
      char msg[264];
      snprintf(msg,sizeof(msg),
          "gpu-test: placed-commit #%u heap=#%u at=%llu bytes=%llu dim=%u width=%llu height=%u alloc=%llu heap_bytes=%llu total=%llu MiB",
          n,serial_,(unsigned long long)offset,alloc,(unsigned)d.Dimension,
          (unsigned long long)d.Width,(unsigned)d.Height,alloc,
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
