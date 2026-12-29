#pragma once
// Private, bounded D3D12 object adapters for the local SM 5.1 profile. The
// application gets COM objects, the real driver gets only native interfaces.
// An individual cached pipeline is a recipe receipt, not driver code.
#include "ones_index.h"
#include "ones_minimum.h"
#include <array>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <thread>
#include <string>

namespace trt_one_s {
// Diagnostic ring of the last pipeline binds / draws / dispatches / texture copies.
// Dumped once when the device is removed to identify what was executing at hang.
struct PsoRingEntry { uint32_t seq,kind,a,b,lid; uint64_t v; };
inline PsoRingEntry g_pso_ring[4096]{};
inline std::atomic<uint32_t> g_pso_ring_seq{0};
inline std::atomic<uint32_t> g_list_id_gen{1};
inline std::mutex g_pso_tag_mu;
inline std::unordered_map<const void*,std::pair<uint32_t,uint32_t>> g_pso_tags;
inline void pso_tag_register(const void* pso,uint32_t a,uint32_t b){
  if(!pso)return;
  std::lock_guard<std::mutex> lk(g_pso_tag_mu);
  g_pso_tags[pso]={a,b};
  if(g_pso_tags.size()>50000)g_pso_tags.clear();
}
inline std::pair<uint32_t,uint32_t> pso_tag_lookup(const void* pso){
  if(!pso)return {0,0};
  std::lock_guard<std::mutex> lk(g_pso_tag_mu);
  auto it=g_pso_tags.find(pso);
  if(it==g_pso_tags.end())return {0,0};
  return it->second;
}
inline void pso_ring_record(uint32_t kind,uint32_t a,uint32_t b,uint64_t v,uint32_t lid=0){
  uint32_t i=g_pso_ring_seq.fetch_add(1,std::memory_order_relaxed);
  auto& e=g_pso_ring[i&4095];
  e.seq=i;e.kind=kind;e.a=a;e.b=b;e.lid=lid;e.v=v;
}
struct SubmitTraceState { ID3D12CommandQueue* q=nullptr; ID3D12Fence* fence=nullptr; std::atomic<UINT64> submitted{0}; UINT64 done=0; int id=0; };
inline std::mutex g_submit_mu;
inline std::vector<SubmitTraceState*> g_submit_states;
inline std::atomic<bool> g_submit_watcher{false};
inline void submit_trace_watcher(){
  while(true){
    Sleep(50);
    std::lock_guard<std::mutex> l(g_submit_mu);
    for(auto* s:g_submit_states){
      if(!s->fence)continue;
      UINT64 d=s->fence->GetCompletedValue();
      if(d!=s->done){
        s->done=d;
        char m[160];snprintf(m,sizeof(m),"one-local: submit_done q=%d val=%llu ring=%u",s->id,(unsigned long long)d,(unsigned)g_pso_ring_seq.load(std::memory_order_relaxed));
        trt_core_log(m);
      }
    }
  }
}
inline void submit_trace_signal(ID3D12CommandQueue* q,const char* ids=""){
  if(!q)return;
  SubmitTraceState* s=nullptr;
  {
    std::lock_guard<std::mutex> l(g_submit_mu);
    for(auto* x:g_submit_states)if(x->q==q){s=x;break;}
    if(!s){
      ID3D12Device* dev=nullptr;
      if(FAILED(q->GetDevice(IID_PPV_ARGS(&dev)))||!dev)return;
      ID3D12Fence* f=nullptr;
      HRESULT hr=dev->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&f));
      dev->Release();
      if(FAILED(hr)||!f)return;
      s=new SubmitTraceState(); s->q=q; s->fence=f; s->id=(int)g_submit_states.size();
      g_submit_states.push_back(s);
      trt_core_log("one-local: submit_trace fence created");
    }
  }
  UINT64 v=s->submitted.fetch_add(1)+1;
  HRESULT hr=q->Signal(s->fence,v);
  char m[2048];snprintf(m,sizeof(m),"one-local: submit q=%d val=%llu ring=%u hr=%lx ids=%s",s->id,(unsigned long long)v,(unsigned)g_pso_ring_seq.load(std::memory_order_relaxed),(unsigned long)hr,ids?ids:"");
  trt_core_log(m);
  if(!g_submit_watcher.exchange(true))std::thread([]{submit_trace_watcher();}).detach();
}
inline void pso_ring_dump(const char* why){
  static std::atomic<int> once{0};
  if(once.fetch_add(1)!=0)return;
  if(trt_one_s::submit_trace){
    std::lock_guard<std::mutex> l(g_submit_mu);
    for(auto* s:g_submit_states){
      char m[160];snprintf(m,sizeof(m),"one-local: submit_state q=%d submitted=%llu done=%llu",s->id,(unsigned long long)s->submitted.load(),(unsigned long long)s->done);
      trt_core_log(m);
    }
  }
  uint32_t end=g_pso_ring_seq.load(std::memory_order_relaxed);
  uint32_t lim=trt_one_s::submit_trace?4096u:240u;
  uint32_t n=end<lim?end:lim;
  for(uint32_t k=0;k<n;k++){
    auto& e=g_pso_ring[(end-n+k)&4095];
    char m[160];
    snprintf(m,sizeof(m),"one-local: psoring %s #%u seq=%u kind=%u a=%08x b=%08x v=%llu lid=%u",why,k,e.seq,e.kind,e.a,e.b,(unsigned long long)e.v,e.lid);
    trt_core_log(m);
  }
}
}
namespace trt_one_s::objects {
struct Registry {
  std::mutex lock;
  std::unordered_map<void*,void*> entries;
  static Registry& instance(){static Registry r;return r;}
  static bool attach(void* exposed,void* real){
    auto& r=instance();
    std::lock_guard guard(r.lock);
    return r.entries.emplace(exposed,real).second;
  }
  static void detach(void* exposed){
    auto& r=instance();
    std::lock_guard guard(r.lock);
    r.entries.erase(exposed);
  }
};

// Only borrowed for the duration of a call. The caller holds the COM ref.
// In particular do not query the driver with a private interface or cast a
// native object to a host adapter. Both kinds can occur in the same array.
template<class T> T* unwrap(T* ptr){
  if(!ptr)return nullptr;
  auto& r=Registry::instance();
  std::lock_guard guard(r.lock);
  auto i=r.entries.find(ptr);
  return i==r.entries.end()?ptr:static_cast<T*>(i->second);
}
inline HRESULT pageables(UINT n,ID3D12Pageable* const*& src,std::vector<ID3D12Pageable*>& storage){
  if(!src||!n)return S_OK;
  for(UINT i=0;i<n;++i){
    auto* native=unwrap(src[i]);
    if(native==src[i])continue;
    if(storage.empty()){
      try{storage.assign(src,src+n);}catch(...){return E_OUTOFMEMORY;}
    }
    storage[i]=native;
  }
  if(!storage.empty())src=storage.data();
  return S_OK;
}

template<class Derived,class Exposed,class Native>
class Child : public Exposed {
  std::atomic<ULONG> refs_{1};
protected:
  ID3D12Device* const owner_;
  Native* const raw_;
  Child(ID3D12Device* owner,Native* native):owner_(owner),raw_(native){
    if(!Registry::attach(static_cast<Exposed*>(this),native))throw std::bad_alloc();
    owner_->AddRef();
  }
  ~Child(){
    Registry::detach(static_cast<Exposed*>(this));
    raw_->Release();
    owner_->Release();
  }
public:
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override {
    if(!out)return E_POINTER;
    *out=nullptr;
    if(id!=__uuidof(IUnknown) && id!=__uuidof(ID3D12Object) &&
       id!=__uuidof(ID3D12DeviceChild) && id!=__uuidof(Native) &&
       !static_cast<Derived*>(this)->supports(id))return E_NOINTERFACE;
    AddRef();
    *out=static_cast<Exposed*>(this);
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override {return ++refs_;}
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG n=--refs_;
    if(!n)delete static_cast<Derived*>(this);
    return n;
  }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid,void** out) override{return owner_->QueryInterface(iid,out);}
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID k,UINT* size,void* p) override{return raw_->GetPrivateData(k,size,p);}
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID k,UINT size,const void* p) override{return raw_->SetPrivateData(k,size,p);}
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID k,const IUnknown* p) override{return raw_->SetPrivateDataInterface(k,p);}
  HRESULT STDMETHODCALLTYPE SetName(LPCWSTR value) override{return raw_->SetName(value);}
  static HRESULT wrap(ID3D12Device* owner,REFIID iid,void** result){
    if(!result||!*result)return E_POINTER;
    auto* previous=static_cast<IUnknown*>(*result);
    *result=nullptr;
    Native* typed=nullptr;
    HRESULT hr=previous->QueryInterface(IID_PPV_ARGS(&typed));
    previous->Release();
    if(FAILED(hr)||!typed)return FAILED(hr)?hr:E_NOINTERFACE;
    Derived* adapter;
    try{adapter=new Derived(owner,typed);}
    catch(...){typed->Release();return E_OUTOFMEMORY;}
    hr=adapter->QueryInterface(iid,result);
    adapter->Release();
    return hr;
  }
};

struct Receipt {
  std::array<unsigned char,8> version={'T','R','T','C','P','S','O',1};
  LUID adapter{};
  IndexKey recipe{},check{};
  bool finish(){
    IndexHash h;
    h.scalar(version);h.scalar(adapter);h.scalar(recipe);
    return h.finish(check);
  }
  bool matches(LUID id,const IndexKey& key)const{
    Receipt expected;
    expected.adapter=id;
    expected.recipe=key;
    return version==expected.version &&
      adapter.LowPart==id.LowPart && adapter.HighPart==id.HighPart &&
      recipe==key && expected.finish() && check==expected.check;
  }
};
static_assert(sizeof(Receipt)==80 && std::is_trivially_copyable_v<Receipt>);
class ReceiptBlob final : public ID3DBlob {
  std::atomic<ULONG> refs_{1};
  Receipt data_;
public:
  explicit ReceiptBlob(const Receipt& value):data_(value){}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid,void** out) override{
    if(!out)return E_POINTER;
    *out=nullptr;
    if(iid!=__uuidof(IUnknown)&&iid!=__uuidof(ID3DBlob))return E_NOINTERFACE;
    AddRef();*out=static_cast<ID3DBlob*>(this);return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override{return ++refs_;}
  ULONG STDMETHODCALLTYPE Release() override{auto n=--refs_;if(!n)delete this;return n;}
  void* STDMETHODCALLTYPE GetBufferPointer() override{return &data_;}
  SIZE_T STDMETHODCALLTYPE GetBufferSize() override{return sizeof(data_);}
};

struct Pipeline final:Child<Pipeline,ID3D12PipelineState,ID3D12PipelineState> {
  IndexKey key_{};
  bool valid_{};
  Pipeline(ID3D12Device* d,ID3D12PipelineState* p):Child(d,p){
    valid_=IndexRecipe::read(p,recipeId,key_);
    ++gpu.wrapped_pso;
  }
  bool supports(REFIID id){return id==__uuidof(ID3D12Pageable);}
  HRESULT STDMETHODCALLTYPE GetCachedBlob(ID3DBlob** out) override {
    if(!out)return E_POINTER;
    *out=nullptr;
    Receipt value;
    value.adapter=owner_->GetAdapterLuid();
    value.recipe=key_;
    if(!valid_ || !value.finish()){
      ++gpu.blob_fail;
      return E_FAIL;
    }
    *out=new(std::nothrow) ReceiptBlob(value);
    if(!*out){++gpu.blob_fail;return E_OUTOFMEMORY;}
    if(++gpu.blob_export==1)trt_core_log("one-local: first individual PSO receipt, no driver serialization");
    return S_OK;
  }
};

// A live entry keeps only the native state, never its host child (no COM
// reference cycle). Destruction and eviction release outside the lock.
class PipelineStore {
  struct Entry {IndexKey key{};ID3D12PipelineState* state{};};
  std::mutex lock_;
  std::array<Entry,4> recent_{};
  unsigned next_=0;
  ID3D12PipelineState* find(const IndexKey& key){
    std::lock_guard guard(lock_);
    for(auto& e:recent_)if(e.state && e.key==key){e.state->AddRef();return e.state;}
    return nullptr;
  }
  void retain(const IndexKey& key,ID3D12PipelineState* raw){
    ID3D12PipelineState* old;
    {
      std::lock_guard guard(lock_);
      for(auto& e:recent_)if(e.state && e.key==key)return;
      auto& slot=recent_[next_++%recent_.size()];
      raw->AddRef();old=slot.state;slot={key,raw};
    }
    if(old)old->Release();
  }
public:
  ~PipelineStore(){clear();}
  void clear(){
    std::array<Entry,4> released{};
    {std::lock_guard guard(lock_);released.swap(recent_);}
    for(auto& e:released)if(e.state)e.state->Release();
  }
  template<class Desc,class Create>
  HRESULT create(ID3D12Device* owner,const Desc* description,
                 const D3D12_CACHED_PIPELINE_STATE& input,REFIID iid,void** out,Create native){
    if(out)*out=nullptr;
    const bool supplied=input.pCachedBlob||input.CachedBlobSizeInBytes;
    IndexKey key{};
    if(supplied){
      auto reject=[](){++gpu.blob_reject;return E_INVALIDARG;};
      if(!description || !input.pCachedBlob || input.CachedBlobSizeInBytes!=sizeof(Receipt))return reject();
      Receipt cached;
      std::memcpy(&cached,input.pCachedBlob,sizeof(cached));
      IndexRecipe h;
      h.recipe(*description);
      if(!h.finish(key) || !cached.matches(owner->GetAdapterLuid(),key))return reject();
      if(out)if(auto* found=find(key)){
        *out=found;
        const auto result=Pipeline::wrap(owner,iid,out);
        if(SUCCEEDED(result))++gpu.blob_hits;
        return result;
      }
    }
    // Descriptions supplied to this call have had all cached bytes removed.
    const HRESULT status=native();
    if(status!=S_OK||!out||!*out)return status;
    ID3D12PipelineState* state=nullptr;
    auto* object=static_cast<IUnknown*>(*out);
    auto hr=object->QueryInterface(IID_PPV_ARGS(&state));
    object->Release();
    *out=state;
    if(FAILED(hr)||!state)return FAILED(hr)?hr:E_NOINTERFACE;
    IndexRecipe::tag(description,__uuidof(ID3D12PipelineState),out);
    if(IndexRecipe::read(state,recipeId,key))retain(key,state);
    hr=Pipeline::wrap(owner,iid,out);
    if(SUCCEEDED(hr)&&supplied)++gpu.blob_rebuild;
    return hr;
  }
};

struct List final:Child<List,ID3D12GraphicsCommandList10,ID3D12GraphicsCommandList> {
  // Never claim revisions the device does not support. Query only requested
  // extensions: the title allocates over 2,500 lists during startup.
  std::atomic<void*> versions[10]{};
  std::atomic<unsigned> resets{0}, closes{0};
  std::atomic<bool> closed{false};
  std::atomic<void*> last_alloc{nullptr};
  std::atomic<void*> last_state{nullptr};
  std::atomic<unsigned> last_reset_tid{0}, close_tid{0};
  std::atomic<unsigned> pso_ops{0}, draw_ops{0}, dispatch_ops{0};
  uint32_t cur_a=0, cur_b=0;
  const uint32_t id;
  struct OpRec { const char* name; unsigned tid; };
  OpRec hist[32]{};
  std::atomic<unsigned> op_total{0};
  void note(const char* n){
    unsigned i=op_total.fetch_add(1);
    hist[i&31]={n,(unsigned)::GetCurrentThreadId()};
    if(!strncmp(n,"Draw",4)) draw_ops.fetch_add(1);
    else if(!strcmp(n,"Dispatch")) dispatch_ops.fetch_add(1);
    else if(!strcmp(n,"SetPipelineState")||!strcmp(n,"ClearState")) pso_ops.fetch_add(1);
  }
  MinimumBinding minimum;
  static HRESULT wrapBound(ID3D12Device* owner,REFIID iid,void** result,MinimumPairs& pairs,ID3D12PipelineState* initial){
    auto hr=wrap(owner,iid,result);
    if(SUCCEEDED(hr)){
      auto* list=static_cast<List*>(static_cast<ID3D12GraphicsCommandList10*>(*result));
      list->minimum.pairs=&pairs;list->minimum.bind(initial);
    }
    return hr;
  }
  List(ID3D12Device* d,ID3D12GraphicsCommandList* p):Child(d,p),id(::trt_one_s::g_list_id_gen.fetch_add(1)){++gpu.wrapped_list;}
  ~List(){for(auto& v:versions)if(auto* p=v.load())static_cast<IUnknown*>(p)->Release();}
  template<class T,unsigned i> T* extension(){
    static_assert(i<10);
    void* expected=versions[i].load();
    if(!expected){
      T* result=nullptr;
      if(FAILED(raw_->QueryInterface(IID_PPV_ARGS(&result)))||!result)return nullptr;
      if(versions[i].compare_exchange_strong(expected,result))return result;
      result->Release();
    }
    return static_cast<T*>(expected);
  }
  bool supports(REFIID id){
    if(id==__uuidof(ID3D12CommandList))return true;
    if(id==__uuidof(ID3D12GraphicsCommandList1))return extension<ID3D12GraphicsCommandList1,0>()!=nullptr;
    if(id==__uuidof(ID3D12GraphicsCommandList2))return extension<ID3D12GraphicsCommandList2,1>()!=nullptr;
    if(id==__uuidof(ID3D12GraphicsCommandList3))return extension<ID3D12GraphicsCommandList3,2>()!=nullptr;
    if(id==__uuidof(ID3D12GraphicsCommandList4))return extension<ID3D12GraphicsCommandList4,3>()!=nullptr;
    if(id==__uuidof(ID3D12GraphicsCommandList5))return extension<ID3D12GraphicsCommandList5,4>()!=nullptr;
    if(id==__uuidof(ID3D12GraphicsCommandList6))return extension<ID3D12GraphicsCommandList6,5>()!=nullptr;
    if(id==__uuidof(ID3D12GraphicsCommandList7))return extension<ID3D12GraphicsCommandList7,6>()!=nullptr;
    if(id==__uuidof(ID3D12GraphicsCommandList8))return extension<ID3D12GraphicsCommandList8,7>()!=nullptr;
    if(id==__uuidof(ID3D12GraphicsCommandList9))return extension<ID3D12GraphicsCommandList9,8>()!=nullptr;
    if(id==__uuidof(ID3D12GraphicsCommandList10))return extension<ID3D12GraphicsCommandList10,9>()!=nullptr;
    return false;
  }
  D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE GetType() override{note("GetType");return raw_->GetType();}
  HRESULT STDMETHODCALLTYPE Close() override {note("Close");
    close_tid.store((unsigned)::GetCurrentThreadId());
    bool was_closed=closed.exchange(true);
    unsigned n=closes.fetch_add(1)+1;
    auto hr=raw_->Close();
    if(FAILED(hr)){
      const unsigned removed=(unsigned)owner_->GetDeviceRemovedReason();
      char b[1400];
      int off=snprintf(b,sizeof(b),
               "one-local: LIST-CLOSE FAIL hr=%08x ptr=%p type=%d was_closed=%u closes=%u resets=%u rejected=%d removed=%08x last_alloc=%p last_state=%p reset_tid=%u close_tid=%u ops=%u pso=%u draws=%u disp=%u hist=",
               (unsigned)hr,(void*)raw_,(int)raw_->GetType(),was_closed?1u:0u,n,
               resets.load(),minimum.rejected?1:0,removed,
               last_alloc.load(),last_state.load(),last_reset_tid.load(),close_tid.load(),
               op_total.load(),pso_ops.load(),draw_ops.load(),dispatch_ops.load());
      unsigned total=op_total.load(); unsigned first=total>24?total-24:0;
      for(unsigned i=first;i<total && off<(int)sizeof(b)-40;++i){
        auto& e=hist[i&31];
        off+=snprintf(b+off,sizeof(b)-off," %s@%u",e.name?e.name:"?",e.tid);
      }
      trt_core_log(b);
    }
    return minimum.rejected && SUCCEEDED(hr)?E_NOTIMPL:hr;
  }
  HRESULT STDMETHODCALLTYPE Reset(ID3D12CommandAllocator *pAllocator, ID3D12PipelineState *pInitialState) override {note("Reset");
    auto* state=unwrap(pInitialState);
    auto hr=raw_->Reset(pAllocator,state);
    if(SUCCEEDED(hr)){minimum.rejected=false;minimum.bind(state);closed=false;last_alloc.store(pAllocator);last_state.store(state);last_reset_tid.store((unsigned)::GetCurrentThreadId());resets.fetch_add(1);auto tg=pso_tag_lookup(state); if(!tg.first&&!tg.second)tg=pso_tag_lookup(pInitialState); cur_a=tg.first;cur_b=tg.second;pso_ring_record(1,tg.first,tg.second,(uint64_t)(uintptr_t)state,id);}
    return hr;
  }
  void STDMETHODCALLTYPE ClearState(ID3D12PipelineState *pPipelineState) override {note("ClearState");
    auto* state=unwrap(pPipelineState);
    minimum.bind(state);
    auto tg=pso_tag_lookup(state); if(!tg.first&&!tg.second)tg=pso_tag_lookup(pPipelineState); cur_a=tg.first;cur_b=tg.second;pso_ring_record(5,tg.first,tg.second,(uint64_t)(uintptr_t)state,id);
    return raw_->ClearState(state);
  }
  void STDMETHODCALLTYPE DrawInstanced(UINT VertexCountPerInstance, UINT InstanceCount, UINT StartVertexLocation, UINT StartInstanceLocation) override {note("DrawInstanced");
    ++gpu.gpu_draw;
    pso_ring_record(2,cur_a,cur_b,((uint64_t)VertexCountPerInstance<<32)|InstanceCount,id);
    return raw_->DrawInstanced(VertexCountPerInstance, InstanceCount, StartVertexLocation, StartInstanceLocation);
  }
  void STDMETHODCALLTYPE DrawIndexedInstanced(UINT IndexCountPerInstance, UINT InstanceCount, UINT StartIndexLocation, INT BaseVertexLocation, UINT StartInstanceLocation) override {note("DrawIndexedInstanced");
    ++gpu.gpu_draw;
    pso_ring_record(3,cur_a,cur_b,((uint64_t)IndexCountPerInstance<<32)|InstanceCount,id);
    return raw_->DrawIndexedInstanced(IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation, StartInstanceLocation);
  }
  void STDMETHODCALLTYPE Dispatch(UINT ThreadGroupCountX, UINT ThreadGroupCountY, UINT ThreadGroupCountZ) override {note("Dispatch");
    ++gpu.gpu_dispatch;
    pso_ring_record(4,cur_a,cur_b,((uint64_t)ThreadGroupCountX<<32)|(ThreadGroupCountY&0xffff),id);
    minimum.record(raw_,true,[&]{raw_->Dispatch(ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ);});
  }
  void STDMETHODCALLTYPE CopyBufferRegion(ID3D12Resource *pDstBuffer, UINT64 DstOffset, ID3D12Resource *pSrcBuffer, UINT64 SrcOffset, UINT64 NumBytes) override {note("CopyBufferRegion");
    return raw_->CopyBufferRegion(pDstBuffer, DstOffset, pSrcBuffer, SrcOffset, NumBytes);
  }
  void STDMETHODCALLTYPE CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION *pDst, UINT DstX, UINT DstY, UINT DstZ, const D3D12_TEXTURE_COPY_LOCATION *pSrc, const D3D12_BOX *pSrcBox) override {note("CopyTextureRegion");
    static std::atomic<unsigned> ctr_diag{0};
    D3D12_RESOURCE_DESC dd{}, sd{};
    const bool has_dst = pDst && pDst->pResource;
    const bool has_src = pSrc && pSrc->pResource;
    if (has_dst) dd = pDst->pResource->GetDesc();
    if (has_src) sd = pSrc->pResource->GetDesc();
    // What the driver checks is the location format for a placed footprint
    // and the resource format for a subresource copy.
    auto copy_format = [](const D3D12_TEXTURE_COPY_LOCATION* loc, DXGI_FORMAT res) -> DXGI_FORMAT {
      if (loc && loc->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT)
        return loc->PlacedFootprint.Footprint.Format;
      return res;
    };
    const DXGI_FORMAT dfmt = has_dst ? copy_format(pDst, dd.Format) : DXGI_FORMAT_UNKNOWN;
    const DXGI_FORMAT sfmt = has_src ? copy_format(pSrc, sd.Format) : DXGI_FORMAT_UNKNOWN;
    auto ds_family = [](DXGI_FORMAT f) -> unsigned {
      switch (f) {
        case DXGI_FORMAT_D16_UNORM: case DXGI_FORMAT_R16_TYPELESS: return 1;
        case DXGI_FORMAT_D24_UNORM_S8_UINT: case DXGI_FORMAT_R24G8_TYPELESS: return 2;
        case DXGI_FORMAT_D32_FLOAT: case DXGI_FORMAT_R32_TYPELESS: return 3;
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: case DXGI_FORMAT_R32G8X24_TYPELESS: return 4;
        default: return 0;
      }
    };
    auto named_ds = [](DXGI_FORMAT f) -> bool {
      return f == DXGI_FORMAT_D16_UNORM || f == DXGI_FORMAT_D24_UNORM_S8_UINT ||
             f == DXGI_FORMAT_D32_FLOAT || f == DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    };
    const bool bad = !has_dst || !has_src;
    const unsigned dfam = ds_family(dfmt), sfam = ds_family(sfmt);
    // Drop only copies mixing incompatible depth/typeless families. A
    // same-family depth copy, or a typeless format used as color, is legal
    // and must still reach the driver.
    const bool ds = !bad && (named_ds(dfmt) || named_ds(sfmt)) && (dfam || sfam);
    const bool ds_mismatch = ds && dfam != sfam;
    const unsigned n = ctr_diag.fetch_add(1);
    if (n < 512) {
      char b[320];
      const unsigned long long dw = has_dst ? static_cast<unsigned long long>(dd.Width) : 0ull;
      const unsigned long long dh = has_dst ? static_cast<unsigned long long>(dd.Height) : 0ull;
      const unsigned long long sw = has_src ? static_cast<unsigned long long>(sd.Width) : 0ull;
      const unsigned long long sh = has_src ? static_cast<unsigned long long>(sd.Height) : 0ull;
      const unsigned dt = pDst ? static_cast<unsigned>(pDst->Type) : 99u;
      const unsigned st = pSrc ? static_cast<unsigned>(pSrc->Type) : 99u;
      const unsigned dsub = (pDst && pDst->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX) ? pDst->SubresourceIndex : 0u;
      const unsigned ssub = (pSrc && pSrc->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX) ? pSrc->SubresourceIndex : 0u;
      const unsigned long long doff = (pDst && pDst->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT) ? static_cast<unsigned long long>(pDst->PlacedFootprint.Offset) : 0ull;
      const unsigned long long soff = (pSrc && pSrc->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT) ? static_cast<unsigned long long>(pSrc->PlacedFootprint.Offset) : 0ull;
      snprintf(b, sizeof(b), "one-local: ctr #%u dst=%s fmt=%u dim=%u %llux%llu type=%u sub=%u off=%llu src=%s fmt=%u dim=%u %llux%llu type=%u sub=%u off=%llu box=%d", n, has_dst?"res":"null", has_dst?(unsigned)dd.Format:999u, has_dst?(unsigned)dd.Dimension:0u, dw,dh, dt,dsub,doff, has_src?"res":"null", has_src?(unsigned)sd.Format:999u, has_src?(unsigned)sd.Dimension:0u, sw,sh, st,ssub,soff, pSrcBox?1:0);
      trt_core_log(b);
    }
    if (bad || ds_mismatch) {
      if (n < 64) {
        char b[192];
        snprintf(b, sizeof(b), "one-local: ctr skip #%u bad=%d ds=%d dfmt=%u sfmt=%u", n, bad?1:0, ds?1:0,
                 (unsigned)dfmt, (unsigned)sfmt);
        trt_core_log(b);
      }
      return;
    }
    pso_ring_record(6, has_dst ? static_cast<uint32_t>(dd.Format) : 0u,
                    (pDst && pDst->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX) ? pDst->SubresourceIndex : 0u,
                    has_src && pSrc->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT ? static_cast<uint64_t>(pSrc->PlacedFootprint.Offset) : 0ull,id);
    if(::trt_one_s::skip_ctr){static std::atomic<int> once_ctr{}; if(once_ctr.fetch_add(1)==0)trt_core_log("one-local: skip_ctr active"); return;}
    return raw_->CopyTextureRegion(pDst, DstX, DstY, DstZ, pSrc, pSrcBox);
  }
  void STDMETHODCALLTYPE CopyResource(ID3D12Resource *pDstResource, ID3D12Resource *pSrcResource) override {note("CopyResource");
    return raw_->CopyResource(pDstResource, pSrcResource);
  }
  void STDMETHODCALLTYPE CopyTiles(ID3D12Resource *pTiledResource, const D3D12_TILED_RESOURCE_COORDINATE *pTileRegionStartCoordinate, const D3D12_TILE_REGION_SIZE *pTileRegionSize, ID3D12Resource *pBuffer, UINT64 BufferStartOffsetInBytes, D3D12_TILE_COPY_FLAGS Flags) override {note("CopyTiles");
    return raw_->CopyTiles(pTiledResource, pTileRegionStartCoordinate, pTileRegionSize, pBuffer, BufferStartOffsetInBytes, Flags);
  }
  void STDMETHODCALLTYPE ResolveSubresource(ID3D12Resource *pDstResource, UINT DstSubresource, ID3D12Resource *pSrcResource, UINT SrcSubresource, DXGI_FORMAT Format) override {note("ResolveSubresource");
    return raw_->ResolveSubresource(pDstResource, DstSubresource, pSrcResource, SrcSubresource, Format);
  }
  void STDMETHODCALLTYPE IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY PrimitiveTopology) override {note("IASetPrimitiveTopology");
    return raw_->IASetPrimitiveTopology(PrimitiveTopology);
  }
  void STDMETHODCALLTYPE RSSetViewports(UINT NumViewports, const D3D12_VIEWPORT *pViewports) override {note("RSSetViewports");
    return raw_->RSSetViewports(NumViewports, pViewports);
  }
  void STDMETHODCALLTYPE RSSetScissorRects(UINT NumRects, const D3D12_RECT *pRects) override {note("RSSetScissorRects");
    return raw_->RSSetScissorRects(NumRects, pRects);
  }
  void STDMETHODCALLTYPE OMSetBlendFactor(const FLOAT BlendFactor[ 4 ]) override {note("OMSetBlendFactor");
    return raw_->OMSetBlendFactor(BlendFactor);
  }
  void STDMETHODCALLTYPE OMSetStencilRef(UINT StencilRef) override {note("OMSetStencilRef");
    return raw_->OMSetStencilRef(StencilRef);
  }
  void STDMETHODCALLTYPE SetPipelineState(ID3D12PipelineState *pPipelineState) override {note("SetPipelineState");
    ++gpu.blob_bind;
    // Guest titles can ignore a failed Create*PipelineState and bind the null
    // pointer on the next frame; D3D12Core dereferences it ([pso+0xCC]).
    // Keep the previous PSO bound instead of crashing inside the driver.
    if(!pPipelineState){
      static std::atomic<unsigned> null_bind{0};
      if(null_bind.fetch_add(1)<8)trt_core_log("one-local: SetPipelineState(NULL) ignored");
      return;
    }
    auto* state=unwrap(pPipelineState);
    minimum.bind(state);
    auto tg=pso_tag_lookup(state); if(!tg.first&&!tg.second)tg=pso_tag_lookup(pPipelineState); cur_a=tg.first;cur_b=tg.second;pso_ring_record(1,tg.first,tg.second,(uint64_t)(uintptr_t)state,id);
    return raw_->SetPipelineState(state);
  }
  void STDMETHODCALLTYPE ResourceBarrier(UINT NumBarriers, const D3D12_RESOURCE_BARRIER *pBarriers) override {note("ResourceBarrier");
    return raw_->ResourceBarrier(NumBarriers, pBarriers);
  }
  void STDMETHODCALLTYPE ExecuteBundle(ID3D12GraphicsCommandList *pCommandList) override {note("ExecuteBundle");
    raw_->ExecuteBundle(unwrap(pCommandList));
    if(pCommandList && unwrap(pCommandList)!=pCommandList){auto* b=static_cast<List*>(pCommandList);if(b->minimum.low)minimum.bind(b->minimum.low);}
  }
  void STDMETHODCALLTYPE SetDescriptorHeaps(UINT NumDescriptorHeaps, ID3D12DescriptorHeap *const *ppDescriptorHeaps) override {note("SetDescriptorHeaps");
    return raw_->SetDescriptorHeaps(NumDescriptorHeaps, ppDescriptorHeaps);
  }
  void STDMETHODCALLTYPE SetComputeRootSignature(ID3D12RootSignature *pRootSignature) override {note("SetComputeRootSignature");
    return raw_->SetComputeRootSignature(pRootSignature);
  }
  void STDMETHODCALLTYPE SetGraphicsRootSignature(ID3D12RootSignature *pRootSignature) override {note("SetGraphicsRootSignature");
    return raw_->SetGraphicsRootSignature(pRootSignature);
  }
  void STDMETHODCALLTYPE SetComputeRootDescriptorTable(UINT RootParameterIndex, D3D12_GPU_DESCRIPTOR_HANDLE BaseDescriptor) override {note("SetComputeRootDescriptorTable");
    return raw_->SetComputeRootDescriptorTable(RootParameterIndex, BaseDescriptor);
  }
  void STDMETHODCALLTYPE SetGraphicsRootDescriptorTable(UINT RootParameterIndex, D3D12_GPU_DESCRIPTOR_HANDLE BaseDescriptor) override {note("SetGraphicsRootDescriptorTable");
    return raw_->SetGraphicsRootDescriptorTable(RootParameterIndex, BaseDescriptor);
  }
  void STDMETHODCALLTYPE SetComputeRoot32BitConstant(UINT RootParameterIndex, UINT SrcData, UINT DestOffsetIn32BitValues) override {note("SetComputeRoot32BitConstant");
    return raw_->SetComputeRoot32BitConstant(RootParameterIndex, SrcData, DestOffsetIn32BitValues);
  }
  void STDMETHODCALLTYPE SetGraphicsRoot32BitConstant(UINT RootParameterIndex, UINT SrcData, UINT DestOffsetIn32BitValues) override {note("SetGraphicsRoot32BitConstant");
    return raw_->SetGraphicsRoot32BitConstant(RootParameterIndex, SrcData, DestOffsetIn32BitValues);
  }
  void STDMETHODCALLTYPE SetComputeRoot32BitConstants(UINT RootParameterIndex, UINT Num32BitValuesToSet, const void *pSrcData, UINT DestOffsetIn32BitValues) override {note("SetComputeRoot32BitConstants");
    return raw_->SetComputeRoot32BitConstants(RootParameterIndex, Num32BitValuesToSet, pSrcData, DestOffsetIn32BitValues);
  }
  void STDMETHODCALLTYPE SetGraphicsRoot32BitConstants(UINT RootParameterIndex, UINT Num32BitValuesToSet, const void *pSrcData, UINT DestOffsetIn32BitValues) override {note("SetGraphicsRoot32BitConstants");
    return raw_->SetGraphicsRoot32BitConstants(RootParameterIndex, Num32BitValuesToSet, pSrcData, DestOffsetIn32BitValues);
  }
  void STDMETHODCALLTYPE SetComputeRootConstantBufferView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override {note("SetComputeRootConstantBufferView");
    return raw_->SetComputeRootConstantBufferView(RootParameterIndex, BufferLocation);
  }
  void STDMETHODCALLTYPE SetGraphicsRootConstantBufferView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override {note("SetGraphicsRootConstantBufferView");
    return raw_->SetGraphicsRootConstantBufferView(RootParameterIndex, BufferLocation);
  }
  void STDMETHODCALLTYPE SetComputeRootShaderResourceView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override {note("SetComputeRootShaderResourceView");
    return raw_->SetComputeRootShaderResourceView(RootParameterIndex, BufferLocation);
  }
  void STDMETHODCALLTYPE SetGraphicsRootShaderResourceView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override {note("SetGraphicsRootShaderResourceView");
    return raw_->SetGraphicsRootShaderResourceView(RootParameterIndex, BufferLocation);
  }
  void STDMETHODCALLTYPE SetComputeRootUnorderedAccessView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override {note("SetComputeRootUnorderedAccessView");
    return raw_->SetComputeRootUnorderedAccessView(RootParameterIndex, BufferLocation);
  }
  void STDMETHODCALLTYPE SetGraphicsRootUnorderedAccessView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override {note("SetGraphicsRootUnorderedAccessView");
    return raw_->SetGraphicsRootUnorderedAccessView(RootParameterIndex, BufferLocation);
  }
  void STDMETHODCALLTYPE IASetIndexBuffer(const D3D12_INDEX_BUFFER_VIEW *pView) override {note("IASetIndexBuffer");
    return raw_->IASetIndexBuffer(pView);
  }
  void STDMETHODCALLTYPE IASetVertexBuffers(UINT StartSlot, UINT NumViews, const D3D12_VERTEX_BUFFER_VIEW *pViews) override {note("IASetVertexBuffers");
    return raw_->IASetVertexBuffers(StartSlot, NumViews, pViews);
  }
  void STDMETHODCALLTYPE SOSetTargets(UINT StartSlot, UINT NumViews, const D3D12_STREAM_OUTPUT_BUFFER_VIEW *pViews) override {note("SOSetTargets");
    return raw_->SOSetTargets(StartSlot, NumViews, pViews);
  }
  void STDMETHODCALLTYPE OMSetRenderTargets(UINT NumRenderTargetDescriptors, const D3D12_CPU_DESCRIPTOR_HANDLE *pRenderTargetDescriptors, BOOL RTsSingleHandleToDescriptorRange, const D3D12_CPU_DESCRIPTOR_HANDLE *pDepthStencilDescriptor) override {note("OMSetRenderTargets");
    return raw_->OMSetRenderTargets(NumRenderTargetDescriptors, pRenderTargetDescriptors, RTsSingleHandleToDescriptorRange, pDepthStencilDescriptor);
  }
  void STDMETHODCALLTYPE ClearDepthStencilView(D3D12_CPU_DESCRIPTOR_HANDLE DepthStencilView, D3D12_CLEAR_FLAGS ClearFlags, FLOAT Depth, UINT8 Stencil, UINT NumRects, const D3D12_RECT *pRects) override {note("ClearDepthStencilView");
    return raw_->ClearDepthStencilView(DepthStencilView, ClearFlags, Depth, Stencil, NumRects, pRects);
  }
  void STDMETHODCALLTYPE ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE RenderTargetView, const FLOAT ColorRGBA[ 4 ], UINT NumRects, const D3D12_RECT *pRects) override {note("ClearRenderTargetView");
    return raw_->ClearRenderTargetView(RenderTargetView, ColorRGBA, NumRects, pRects);
  }
  void STDMETHODCALLTYPE ClearUnorderedAccessViewUint(D3D12_GPU_DESCRIPTOR_HANDLE ViewGPUHandleInCurrentHeap, D3D12_CPU_DESCRIPTOR_HANDLE ViewCPUHandle, ID3D12Resource *pResource, const UINT Values[ 4 ], UINT NumRects, const D3D12_RECT *pRects) override {note("ClearUnorderedAccessViewUint");
    return raw_->ClearUnorderedAccessViewUint(ViewGPUHandleInCurrentHeap, ViewCPUHandle, pResource, Values, NumRects, pRects);
  }
  void STDMETHODCALLTYPE ClearUnorderedAccessViewFloat(D3D12_GPU_DESCRIPTOR_HANDLE ViewGPUHandleInCurrentHeap, D3D12_CPU_DESCRIPTOR_HANDLE ViewCPUHandle, ID3D12Resource *pResource, const FLOAT Values[ 4 ], UINT NumRects, const D3D12_RECT *pRects) override {note("ClearUnorderedAccessViewFloat");
    return raw_->ClearUnorderedAccessViewFloat(ViewGPUHandleInCurrentHeap, ViewCPUHandle, pResource, Values, NumRects, pRects);
  }
  void STDMETHODCALLTYPE DiscardResource(ID3D12Resource *pResource, const D3D12_DISCARD_REGION *pRegion) override {note("DiscardResource");
    return raw_->DiscardResource(pResource, pRegion);
  }
  void STDMETHODCALLTYPE BeginQuery(ID3D12QueryHeap *pQueryHeap, D3D12_QUERY_TYPE Type, UINT Index) override {note("BeginQuery");
    return raw_->BeginQuery(pQueryHeap, Type, Index);
  }
  void STDMETHODCALLTYPE EndQuery(ID3D12QueryHeap *pQueryHeap, D3D12_QUERY_TYPE Type, UINT Index) override {note("EndQuery");
    return raw_->EndQuery(pQueryHeap, Type, Index);
  }
  void STDMETHODCALLTYPE ResolveQueryData(ID3D12QueryHeap *pQueryHeap, D3D12_QUERY_TYPE Type, UINT StartIndex, UINT NumQueries, ID3D12Resource *pDestinationBuffer, UINT64 AlignedDestinationBufferOffset) override {note("ResolveQueryData");
    return raw_->ResolveQueryData(pQueryHeap, Type, StartIndex, NumQueries, pDestinationBuffer, AlignedDestinationBufferOffset);
  }
  void STDMETHODCALLTYPE SetPredication(ID3D12Resource *pBuffer, UINT64 AlignedBufferOffset, D3D12_PREDICATION_OP Operation) override {note("SetPredication");
    return raw_->SetPredication(pBuffer, AlignedBufferOffset, Operation);
  }
  void STDMETHODCALLTYPE SetMarker(UINT Metadata, const void *pData, UINT Size) override {note("SetMarker");
    return raw_->SetMarker(Metadata, pData, Size);
  }
  void STDMETHODCALLTYPE BeginEvent(UINT Metadata, const void *pData, UINT Size) override {note("BeginEvent");
    return raw_->BeginEvent(Metadata, pData, Size);
  }
  void STDMETHODCALLTYPE EndEvent() override {note("EndEvent");
    return raw_->EndEvent();
  }
  void STDMETHODCALLTYPE ExecuteIndirect(ID3D12CommandSignature *pCommandSignature, UINT MaxCommandCount, ID3D12Resource *pArgumentBuffer, UINT64 ArgumentBufferOffset, ID3D12Resource *pCountBuffer, UINT64 CountBufferOffset) override {note("ExecuteIndirect");
    pso_ring_record(8,cur_a,cur_b,MaxCommandCount,id);
    if(::trt_one_s::skip_indirect){static std::atomic<int> once_ind{}; if(once_ind.fetch_add(1)==0)trt_core_log("one-local: skip_indirect active"); return;}
    if(minimum.high && !MaxCommandCount)return;
    minimum.record(raw_,!minimum.high||pureDispatch(pCommandSignature),[&]{raw_->ExecuteIndirect(pCommandSignature, MaxCommandCount, pArgumentBuffer, ArgumentBufferOffset, pCountBuffer, CountBufferOffset);});
  }
  void STDMETHODCALLTYPE AtomicCopyBufferUINT(ID3D12Resource *pDstBuffer, UINT64 DstOffset, ID3D12Resource *pSrcBuffer, UINT64 SrcOffset, UINT Dependencies, ID3D12Resource *const *ppDependentResources, const D3D12_SUBRESOURCE_RANGE_UINT64 *pDependentSubresourceRanges) override {note("AtomicCopyBufferUINT");
    auto* p=extension<ID3D12GraphicsCommandList1,0>();
    if(!p) return;
    return p->AtomicCopyBufferUINT(pDstBuffer, DstOffset, pSrcBuffer, SrcOffset, Dependencies, ppDependentResources, pDependentSubresourceRanges);
  }
  void STDMETHODCALLTYPE AtomicCopyBufferUINT64(ID3D12Resource *pDstBuffer, UINT64 DstOffset, ID3D12Resource *pSrcBuffer, UINT64 SrcOffset, UINT Dependencies, ID3D12Resource *const *ppDependentResources, const D3D12_SUBRESOURCE_RANGE_UINT64 *pDependentSubresourceRanges) override {note("AtomicCopyBufferUINT64");
    auto* p=extension<ID3D12GraphicsCommandList1,0>();
    if(!p) return;
    return p->AtomicCopyBufferUINT64(pDstBuffer, DstOffset, pSrcBuffer, SrcOffset, Dependencies, ppDependentResources, pDependentSubresourceRanges);
  }
  void STDMETHODCALLTYPE OMSetDepthBounds(FLOAT Min, FLOAT Max) override {note("OMSetDepthBounds");
    auto* p=extension<ID3D12GraphicsCommandList1,0>();
    if(!p) return;
    return p->OMSetDepthBounds(Min, Max);
  }
  void STDMETHODCALLTYPE SetSamplePositions(UINT NumSamplesPerPixel, UINT NumPixels, D3D12_SAMPLE_POSITION *pSamplePositions) override {note("SetSamplePositions");
    auto* p=extension<ID3D12GraphicsCommandList1,0>();
    if(!p) return;
    return p->SetSamplePositions(NumSamplesPerPixel, NumPixels, pSamplePositions);
  }
  void STDMETHODCALLTYPE ResolveSubresourceRegion(ID3D12Resource *pDstResource, UINT DstSubresource, UINT DstX, UINT DstY, ID3D12Resource *pSrcResource, UINT SrcSubresource, D3D12_RECT *pSrcRect, DXGI_FORMAT Format, D3D12_RESOLVE_MODE ResolveMode) override {note("ResolveSubresourceRegion");
    auto* p=extension<ID3D12GraphicsCommandList1,0>();
    if(!p) return;
    return p->ResolveSubresourceRegion(pDstResource, DstSubresource, DstX, DstY, pSrcResource, SrcSubresource, pSrcRect, Format, ResolveMode);
  }
  void STDMETHODCALLTYPE SetViewInstanceMask(UINT Mask) override {note("SetViewInstanceMask");
    auto* p=extension<ID3D12GraphicsCommandList1,0>();
    if(!p) return;
    return p->SetViewInstanceMask(Mask);
  }
  void STDMETHODCALLTYPE WriteBufferImmediate(UINT Count, const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER *pParams, const D3D12_WRITEBUFFERIMMEDIATE_MODE *pModes) override {note("WriteBufferImmediate");
    auto* p=extension<ID3D12GraphicsCommandList2,1>();
    if(!p) return;
    return p->WriteBufferImmediate(Count, pParams, pModes);
  }
  void STDMETHODCALLTYPE SetProtectedResourceSession(ID3D12ProtectedResourceSession *pProtectedResourceSession) override {note("SetProtectedResourceSession");
    auto* p=extension<ID3D12GraphicsCommandList3,2>();
    if(!p) return;
    return p->SetProtectedResourceSession(pProtectedResourceSession);
  }
  void STDMETHODCALLTYPE BeginRenderPass(UINT NumRenderTargets, const D3D12_RENDER_PASS_RENDER_TARGET_DESC *pRenderTargets, const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC *pDepthStencil, D3D12_RENDER_PASS_FLAGS Flags) override {note("BeginRenderPass");
    auto* p=extension<ID3D12GraphicsCommandList4,3>();
    if(!p) return;
    return p->BeginRenderPass(NumRenderTargets, pRenderTargets, pDepthStencil, Flags);
  }
  void STDMETHODCALLTYPE EndRenderPass() override {note("EndRenderPass");
    auto* p=extension<ID3D12GraphicsCommandList4,3>();
    if(!p) return;
    return p->EndRenderPass();
  }
  void STDMETHODCALLTYPE InitializeMetaCommand(ID3D12MetaCommand *pMetaCommand, const void *pInitializationParametersData, SIZE_T InitializationParametersDataSizeInBytes) override {note("InitializeMetaCommand");
    auto* p=extension<ID3D12GraphicsCommandList4,3>();
    if(!p) return;
    return p->InitializeMetaCommand(pMetaCommand, pInitializationParametersData, InitializationParametersDataSizeInBytes);
  }
  void STDMETHODCALLTYPE ExecuteMetaCommand(ID3D12MetaCommand *pMetaCommand, const void *pExecutionParametersData, SIZE_T ExecutionParametersDataSizeInBytes) override {note("ExecuteMetaCommand");
    auto* p=extension<ID3D12GraphicsCommandList4,3>();
    if(!p) return;
    return p->ExecuteMetaCommand(pMetaCommand, pExecutionParametersData, ExecutionParametersDataSizeInBytes);
  }
  void STDMETHODCALLTYPE BuildRaytracingAccelerationStructure(const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC *pDesc, UINT NumPostbuildInfoDescs, const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC *pPostbuildInfoDescs) override {note("BuildRaytracingAccelerationStructure");
    auto* p=extension<ID3D12GraphicsCommandList4,3>();
    if(!p) return;
    return p->BuildRaytracingAccelerationStructure(pDesc, NumPostbuildInfoDescs, pPostbuildInfoDescs);
  }
  void STDMETHODCALLTYPE EmitRaytracingAccelerationStructurePostbuildInfo(const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC *pDesc, UINT NumSourceAccelerationStructures, const D3D12_GPU_VIRTUAL_ADDRESS *pSourceAccelerationStructureData) override {note("EmitRaytracingAccelerationStructurePostbuildInfo");
    auto* p=extension<ID3D12GraphicsCommandList4,3>();
    if(!p) return;
    return p->EmitRaytracingAccelerationStructurePostbuildInfo(pDesc, NumSourceAccelerationStructures, pSourceAccelerationStructureData);
  }
  void STDMETHODCALLTYPE CopyRaytracingAccelerationStructure(D3D12_GPU_VIRTUAL_ADDRESS DestAccelerationStructureData, D3D12_GPU_VIRTUAL_ADDRESS SourceAccelerationStructureData, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE Mode) override {note("CopyRaytracingAccelerationStructure");
    auto* p=extension<ID3D12GraphicsCommandList4,3>();
    if(!p) return;
    return p->CopyRaytracingAccelerationStructure(DestAccelerationStructureData, SourceAccelerationStructureData, Mode);
  }
  void STDMETHODCALLTYPE SetPipelineState1(ID3D12StateObject *pStateObject) override {note("SetPipelineState1");
    auto* p=extension<ID3D12GraphicsCommandList4,3>();
    if(!p) return;
    minimum.bind(nullptr);
    return p->SetPipelineState1(pStateObject);
  }
  void STDMETHODCALLTYPE DispatchRays(const D3D12_DISPATCH_RAYS_DESC *pDesc) override {note("DispatchRays");
    auto* p=extension<ID3D12GraphicsCommandList4,3>();
    if(!p) return;
    return p->DispatchRays(pDesc);
  }
  void STDMETHODCALLTYPE RSSetShadingRate(D3D12_SHADING_RATE baseShadingRate, const D3D12_SHADING_RATE_COMBINER *combiners) override {note("RSSetShadingRate");
    auto* p=extension<ID3D12GraphicsCommandList5,4>();
    if(!p) return;
    return p->RSSetShadingRate(baseShadingRate, combiners);
  }
  void STDMETHODCALLTYPE RSSetShadingRateImage(ID3D12Resource *shadingRateImage) override {note("RSSetShadingRateImage");
    auto* p=extension<ID3D12GraphicsCommandList5,4>();
    if(!p) return;
    return p->RSSetShadingRateImage(shadingRateImage);
  }
  void STDMETHODCALLTYPE DispatchMesh(UINT ThreadGroupCountX, UINT ThreadGroupCountY, UINT ThreadGroupCountZ) override {note("DispatchMesh");
    pso_ring_record(10,cur_a,cur_b,((uint64_t)ThreadGroupCountX<<32)|(ThreadGroupCountY&0xffff),id);
    auto* p=extension<ID3D12GraphicsCommandList6,5>();
    if(!p) return;
    return p->DispatchMesh(ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ);
  }
  void STDMETHODCALLTYPE Barrier(UINT32 NumBarrierGroups, const D3D12_BARRIER_GROUP *pBarrierGroups) override {note("Barrier");
    auto* p=extension<ID3D12GraphicsCommandList7,6>();
    if(!p) return;
    return p->Barrier(NumBarrierGroups, pBarrierGroups);
  }
  void STDMETHODCALLTYPE OMSetFrontAndBackStencilRef(UINT FrontStencilRef, UINT BackStencilRef) override {note("OMSetFrontAndBackStencilRef");
    auto* p=extension<ID3D12GraphicsCommandList8,7>();
    if(!p) return;
    return p->OMSetFrontAndBackStencilRef(FrontStencilRef, BackStencilRef);
  }
  void STDMETHODCALLTYPE RSSetDepthBias(FLOAT DepthBias, FLOAT DepthBiasClamp, FLOAT SlopeScaledDepthBias) override {note("RSSetDepthBias");
    auto* p=extension<ID3D12GraphicsCommandList9,8>();
    if(!p) return;
    return p->RSSetDepthBias(DepthBias, DepthBiasClamp, SlopeScaledDepthBias);
  }
  void STDMETHODCALLTYPE IASetIndexBufferStripCutValue(D3D12_INDEX_BUFFER_STRIP_CUT_VALUE IBStripCutValue) override {note("IASetIndexBufferStripCutValue");
    auto* p=extension<ID3D12GraphicsCommandList9,8>();
    if(!p) return;
    return p->IASetIndexBufferStripCutValue(IBStripCutValue);
  }
  void STDMETHODCALLTYPE SetProgram(const D3D12_SET_PROGRAM_DESC *pDesc) override {note("SetProgram");
    auto* p=extension<ID3D12GraphicsCommandList10,9>();
    if(!p) return;
    return p->SetProgram(pDesc);
  }
  void STDMETHODCALLTYPE DispatchGraph(const D3D12_DISPATCH_GRAPH_DESC *pDesc) override {note("DispatchGraph");
    auto* p=extension<ID3D12GraphicsCommandList10,9>();
    if(!p) return;
    return p->DispatchGraph(pDesc);
  }
};

struct Queue final:Child<Queue,ID3D12CommandQueue,ID3D12CommandQueue> {
  Queue(ID3D12Device* d,ID3D12CommandQueue* p):Child(d,p){++gpu.wrapped_queue;}
  bool supports(REFIID id){return id==__uuidof(ID3D12Pageable);}
  void STDMETHODCALLTYPE ExecuteCommandLists(UINT count,ID3D12CommandList* const* lists) override{
    if(!count || !lists){raw_->ExecuteCommandLists(count,lists);return;}
    std::array<ID3D12CommandList*,32> inlineLists;
    std::unique_ptr<ID3D12CommandList*[]> storage;
    if(count>inlineLists.size())storage.reset(new(std::nothrow) ID3D12CommandList*[count]);
    auto* native=count>inlineLists.size()?storage.get():inlineLists.data();
    if(!native){
      ++gpu.submit_failed;
      trt_core_log("one-local: out of memory preparing command list array");
      return;
    }
    UINT submit=0;
    for(UINT i=0;i<count;++i){
      if(!lists[i])continue;
      auto* list=unwrap(lists[i]);
      if(list)native[submit++]=list;
    }
    if(submit!=count){
      static std::atomic<unsigned> logged{0};
      if(logged.fetch_add(1)<8)trt_core_log("one-local: ExecuteCommandLists dropped null list entry");
    }
    if(!submit)return;
    ++gpu.submit_batches;
    gpu.submit_lists+=submit;
    pso_ring_record(9,submit,0,0);
    std::string ids;
    if(::trt_one_s::submit_trace){
      ids.reserve(16+submit*10);
      for(UINT i=0;i<count && i<128;++i){
        uint32_t lid=0;
        if(lists[i] && unwrap(lists[i])!=lists[i])lid=static_cast<List*>(lists[i])->id;
        char b[16];snprintf(b,sizeof(b),"%s%u",i?",":"",lid);
        ids+=b;
      }
    }
    raw_->ExecuteCommandLists(submit,native);
    if(::trt_one_s::submit_trace)::trt_one_s::submit_trace_signal(raw_,ids.c_str());
  }
  void STDMETHODCALLTYPE UpdateTileMappings(ID3D12Resource *pResource, UINT NumResourceRegions, const D3D12_TILED_RESOURCE_COORDINATE *pResourceRegionStartCoordinates, const D3D12_TILE_REGION_SIZE *pResourceRegionSizes, ID3D12Heap *pHeap, UINT NumRanges, const D3D12_TILE_RANGE_FLAGS *pRangeFlags, const UINT *pHeapRangeStartOffsets, const UINT *pRangeTileCounts, D3D12_TILE_MAPPING_FLAGS Flags) override {
    return raw_->UpdateTileMappings(pResource, NumResourceRegions, pResourceRegionStartCoordinates, pResourceRegionSizes, pHeap, NumRanges, pRangeFlags, pHeapRangeStartOffsets, pRangeTileCounts, Flags);
  }
  void STDMETHODCALLTYPE CopyTileMappings(ID3D12Resource *pDstResource, const D3D12_TILED_RESOURCE_COORDINATE *pDstRegionStartCoordinate, ID3D12Resource *pSrcResource, const D3D12_TILED_RESOURCE_COORDINATE *pSrcRegionStartCoordinate, const D3D12_TILE_REGION_SIZE *pRegionSize, D3D12_TILE_MAPPING_FLAGS Flags) override {
    return raw_->CopyTileMappings(pDstResource, pDstRegionStartCoordinate, pSrcResource, pSrcRegionStartCoordinate, pRegionSize, Flags);
  }
  void STDMETHODCALLTYPE SetMarker(UINT Metadata, const void *pData, UINT Size) override {
    return raw_->SetMarker(Metadata, pData, Size);
  }
  void STDMETHODCALLTYPE BeginEvent(UINT Metadata, const void *pData, UINT Size) override {
    return raw_->BeginEvent(Metadata, pData, Size);
  }
  void STDMETHODCALLTYPE EndEvent() override {
    return raw_->EndEvent();
  }
  HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence *pFence, UINT64 Value) override {
    return raw_->Signal(pFence, Value);
  }
  HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence *pFence, UINT64 Value) override {
    return raw_->Wait(pFence, Value);
  }
  HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64 *pFrequency) override {
    return raw_->GetTimestampFrequency(pFrequency);
  }
  HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64 *pGpuTimestamp, UINT64 *pCpuTimestamp) override {
    return raw_->GetClockCalibration(pGpuTimestamp, pCpuTimestamp);
  }
  D3D12_COMMAND_QUEUE_DESC STDMETHODCALLTYPE GetDesc() override {
    return raw_->GetDesc();
  }
};
} // namespace trt_one_s::objects
