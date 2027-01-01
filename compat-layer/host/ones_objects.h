#pragma once
// Private, bounded D3D12 object adapters for the local SM 5.1 profile. The
// application gets COM objects, the real driver gets only native interfaces.
// An individual cached pipeline is a recipe receipt, not driver code.
#include "ones_index.h"
#include "ones_heap.h"
#include "ones_minimum.h"
#include <array>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>
#include <new>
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
// .554: el mapa de tags solo es diagnostico (psoring); se puede vaciar al soltar
// el menu sin tocar objetos del guest.
inline size_t pso_tag_count(){std::lock_guard<std::mutex> lk(g_pso_tag_mu);return g_pso_tags.size();}
inline size_t pso_tag_clear(){std::lock_guard<std::mutex> lk(g_pso_tag_mu);const size_t n=g_pso_tags.size();g_pso_tags.clear();return n;}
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

// ===== .560 H2/H3: wrapper de recursos committed (defer_place=1) =====
// El guest recibe este wrapper en vez del ID3D12Resource nativo. El host
// conserva el puntero real en un Core compartido (para el endpoint de otro
// hilo) y el guest siempre ve la desc original. H2 (prueba de humo): el
// endpoint sustituye el backing nativo por un dummy 1x1 del mismo formato;
// H3: el histograma de CommHist cuenta vivos por clase y desperdicio.
inline constexpr unsigned long long kCommDummyBytes = 65536ull;
inline constexpr unsigned gCommMinMb = 8;
inline constexpr unsigned gCommMinDim = 256;

struct CommCore {
  std::mutex mu;
  ID3D12Resource* real = nullptr;
  void* wrapper = nullptr;
  ID3D12Device9* dev = nullptr;
  IUnknown* owner_dev = nullptr;
  D3D12_RESOURCE_DESC desc{};
  unsigned long long alloc = 0, waste = 0;
  int cls = 0;
  unsigned long long born_ms = 0;
  std::atomic<unsigned long long> touch{0};
  bool candidate = false, dropped = false;
  void* slab = nullptr;
  unsigned long long slab_off = 0, slab_len = 0;
};
inline std::mutex g_comm_mu;
inline std::vector<std::weak_ptr<CommCore>> g_comm_cands;
inline std::unordered_map<const void*, std::weak_ptr<CommCore>> g_comm_touch_map;
inline std::atomic<unsigned> g_comm_destroyed{0};
inline std::atomic<unsigned long long> g_comm_mark_ms{0};
inline std::atomic<unsigned> g_comm_dropped{0};
inline std::atomic<unsigned long long> g_comm_freed_bytes{0};

class CommResource final : public ID3D12Resource2 {
  std::atomic<ULONG> refs_{1};
  std::shared_ptr<CommCore> core_;
  ID3D12Resource* acquire_real() {
    std::lock_guard<std::mutex> lk(core_->mu);
    if (core_->real) core_->real->AddRef();
    return core_->real;
  }
 public:
  CommResource(void* owner_dev, ID3D12Device9* dev, ID3D12Resource* raw,
               const D3D12_RESOURCE_DESC& desc, unsigned long long alloc,
               unsigned long long logical, bool default_heap,
               void* slab = nullptr, unsigned long long slab_off = 0,
               unsigned long long slab_len = 0)
      : core_(std::make_shared<CommCore>()) {
    core_->real = raw;
    core_->slab = slab;
    core_->slab_off = slab_off;
    core_->slab_len = slab_len;
    core_->wrapper = this;
    core_->dev = dev;
    core_->owner_dev = static_cast<IUnknown*>(owner_dev);
    if (core_->owner_dev) core_->owner_dev->AddRef();
    core_->desc = desc;
    core_->alloc = alloc;
    core_->waste = alloc > logical ? alloc - logical : 0;
    core_->cls = trt_one_s::comm_class(alloc);
    core_->born_ms = GetTickCount64();
    core_->touch.store(core_->born_ms, std::memory_order_relaxed);
    // .560: todos los committed DEFAULT 2D (>=64 KiB) son candidatos; el
    // endpoint elige los N mayores con min_mb (no existe ningun committed
    // resource >=8 MiB en el dataset real: max ~4 MiB).
    // .570: los recursos de slab H3 tambien son candidatos (sin importar
    // tamano): dropearlos libera el bloque y permite destruir el heap de 4 MiB
    // cuando el slab queda vacio (reclamo de slab_mb).
    const bool tex2d_default = default_heap && desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                               desc.SampleDesc.Count <= 1;
    core_->candidate = tex2d_default &&
                       ((slab != nullptr) ||
                        (alloc >= 65536ull && desc.Width >= 16 && desc.Height >= 16));
    trt_one_s::CommHist::add(core_->cls, core_->alloc, core_->waste);
    Registry::attach(this, raw);
    std::lock_guard<std::mutex> lk(g_comm_mu);
    g_comm_touch_map[this] = core_;
    if (core_->candidate) g_comm_cands.push_back(core_);
  }
  ~CommResource() {
    {
      std::lock_guard<std::mutex> lk(g_comm_mu);
      g_comm_touch_map.erase(this);
    }
    Registry::detach(this);
    ID3D12Resource* r = nullptr;
    void* slab = nullptr;
    unsigned long long slab_off = 0, slab_len = 0;
    int cls = 0;
    unsigned long long alloc = 0, waste = 0;
    {
      std::lock_guard<std::mutex> lk(core_->mu);
      r = core_->real;
      core_->real = nullptr;
      core_->wrapper = nullptr;
      slab = core_->slab;
      slab_off = core_->slab_off;
      slab_len = core_->slab_len;
      core_->slab = nullptr;
      cls = core_->cls;
      alloc = core_->alloc;
      waste = core_->waste;
    }
    if (r) r->Release();
    if (slab) trt_one_s::comm_slab_free(slab, slab_off, slab_len);
    trt_one_s::CommHist::sub(cls, alloc, waste);
    g_comm_destroyed.fetch_add(1, std::memory_order_relaxed);
    if (core_->owner_dev) core_->owner_dev->Release();
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
    if (!out) return E_POINTER;
    if (id == __uuidof(IUnknown) || id == __uuidof(ID3D12Object) ||
        id == __uuidof(ID3D12DeviceChild) || id == __uuidof(ID3D12Pageable) ||
        id == __uuidof(ID3D12Resource) || id == __uuidof(ID3D12Resource1) ||
        id == __uuidof(ID3D12Resource2)) {
      AddRef();
      *out = static_cast<ID3D12Resource2*>(this);
      return S_OK;
    }
    *out = nullptr;
    ID3D12Resource* r = acquire_real();
    if (!r) return E_NOINTERFACE;
    HRESULT hr = r->QueryInterface(id, out);
    r->Release();
    return hr;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG n = --refs_;
    if (!n) delete this;
    return n;
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID k, UINT* size, void* p) override {
    ID3D12Resource* r = acquire_real();
    if (!r) return E_FAIL;
    HRESULT hr = r->GetPrivateData(k, size, p);
    r->Release();
    return hr;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID k, UINT size, const void* p) override {
    ID3D12Resource* r = acquire_real();
    if (!r) return E_FAIL;
    HRESULT hr = r->SetPrivateData(k, size, p);
    r->Release();
    return hr;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID k, const IUnknown* p) override {
    ID3D12Resource* r = acquire_real();
    if (!r) return E_FAIL;
    HRESULT hr = r->SetPrivateDataInterface(k, p);
    r->Release();
    return hr;
  }
  HRESULT STDMETHODCALLTYPE SetName(LPCWSTR name) override {
    ID3D12Resource* r = acquire_real();
    if (!r) return E_FAIL;
    HRESULT hr = r->SetName(name);
    r->Release();
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID id, void** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (core_->owner_dev) return core_->owner_dev->QueryInterface(id, out);
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE Map(UINT sub, const D3D12_RANGE* rd, void** data) override {
    ID3D12Resource* r = acquire_real();
    if (!r) return E_FAIL;
    HRESULT hr = r->Map(sub, rd, data);
    r->Release();
    return hr;
  }
  void STDMETHODCALLTYPE Unmap(UINT sub, const D3D12_RANGE* wr) override {
    ID3D12Resource* r = acquire_real();
    if (!r) return;
    r->Unmap(sub, wr);
    r->Release();
  }
  D3D12_RESOURCE_DESC STDMETHODCALLTYPE GetDesc() override { return core_->desc; }
  D3D12_RESOURCE_DESC1 STDMETHODCALLTYPE GetDesc1() override {
    D3D12_RESOURCE_DESC1 d1{};
    d1.Dimension = core_->desc.Dimension;
    d1.Width = core_->desc.Width;
    d1.Height = core_->desc.Height;
    d1.DepthOrArraySize = core_->desc.DepthOrArraySize;
    d1.MipLevels = core_->desc.MipLevels;
    d1.Format = core_->desc.Format;
    d1.SampleDesc = core_->desc.SampleDesc;
    d1.Layout = core_->desc.Layout;
    d1.Flags = core_->desc.Flags;
    return d1;
  }
  D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE GetGPUVirtualAddress() override {
    ID3D12Resource* r = acquire_real();
    if (!r) return 0;
    auto a = r->GetGPUVirtualAddress();
    r->Release();
    return a;
  }
  HRESULT STDMETHODCALLTYPE WriteToSubresource(UINT dst, const D3D12_BOX* box, const void* src,
                                               UINT row_pitch, UINT depth_pitch) override {
    ID3D12Resource* r = acquire_real();
    if (!r) return E_FAIL;
    HRESULT hr = r->WriteToSubresource(dst, box, src, row_pitch, depth_pitch);
    r->Release();
    return hr;
  }
  HRESULT STDMETHODCALLTYPE ReadFromSubresource(void* dst, UINT row_pitch, UINT depth_pitch,
                                                UINT src, const D3D12_BOX* box) override {
    ID3D12Resource* r = acquire_real();
    if (!r) return E_FAIL;
    HRESULT hr = r->ReadFromSubresource(dst, row_pitch, depth_pitch, src, box);
    r->Release();
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetHeapProperties(D3D12_HEAP_PROPERTIES* props,
                                              D3D12_HEAP_FLAGS* flags) override {
    ID3D12Resource* r = acquire_real();
    if (!r) return E_FAIL;
    HRESULT hr = r->GetHeapProperties(props, flags);
    r->Release();
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetProtectedResourceSession(REFIID id, void** out) override {
    if (out) *out = nullptr;
    ID3D12Resource* r = acquire_real();
    if (!r) return E_FAIL;
    ID3D12Resource1* r1 = nullptr;
    HRESULT hr = r->QueryInterface(IID_PPV_ARGS(&r1));
    if (SUCCEEDED(hr) && r1) hr = r1->GetProtectedResourceSession(id, out);
    if (r1) r1->Release();
    r->Release();
    return hr;
  }
};

// .570: dummy compartido por formato. Un solo CreateCommittedResource 1x1/4x4
// por formato (cache con ref base); cada recurso dropeado toma una ref via
// AddRef. Antes cada drop creaba su propio dummy de 64 KiB (+ overhead UMD):
// ~90 MiB para 1476 drops y hasta 256 creates por pasada del auto-drop.
inline std::mutex g_dummy_mu;
inline std::unordered_map<unsigned, ID3D12Resource*> g_dummy_cache;
inline ID3D12Resource* comm_shared_dummy(ID3D12Device9* dev, DXGI_FORMAT fmt) {
  const unsigned key = static_cast<unsigned>(fmt);
  std::lock_guard<std::mutex> lk(g_dummy_mu);
  auto it = g_dummy_cache.find(key);
  if (it != g_dummy_cache.end()) {
    it->second->AddRef();
    return it->second;
  }
  D3D12_RESOURCE_DESC d2{};
  d2.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  d2.Width = 1;
  d2.Height = 1;
  d2.DepthOrArraySize = 1;
  d2.MipLevels = 1;
  d2.Format = fmt;
  d2.SampleDesc.Count = 1;
  d2.SampleDesc.Quality = 0;
  d2.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  d2.Flags = D3D12_RESOURCE_FLAG_NONE;
  D3D12_HEAP_PROPERTIES hp{};
  hp.Type = D3D12_HEAP_TYPE_DEFAULT;
  hp.CreationNodeMask = 1;
  hp.VisibleNodeMask = 1;
  ID3D12Resource* dummy = nullptr;
  HRESULT hr = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d2,
                                            D3D12_RESOURCE_STATE_COMMON, nullptr,
                                            IID_PPV_ARGS(&dummy));
  if (FAILED(hr) || !dummy) {
    // .563: algunos formatos (BC6H/BC7) parecen rechazar 1x1; probar 4x4.
    d2.Width = 4;
    d2.Height = 4;
    hr = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d2,
                                      D3D12_RESOURCE_STATE_COMMON, nullptr,
                                      IID_PPV_ARGS(&dummy));
    if (FAILED(hr) || !dummy) {
      static std::atomic<unsigned> fl{0};
      if (fl.fetch_add(1) < 16) {
        char m[208];
        snprintf(m, sizeof(m), "one-local: DROP-GPU dummy fail fmt=%u w=%llu h=%llu hr=%08lx",
                 (unsigned)fmt, (unsigned long long)(d2.Width), (unsigned long long)(d2.Height),
                 (unsigned long)hr);
        trt_core_log(m);
      }
      return nullptr;
    }
  }
  g_dummy_cache[key] = dummy;  // ref base de la cache (vive lo que viva el device)
  dummy->AddRef();             // ref del wrapper que dropea
  return dummy;
}

// Sustituye el backing real por un dummy 1x1 compartido del mismo formato.
// Devuelve false si el recurso ya fue dropped o no hay device.
inline bool comm_swap_dummy(const std::shared_ptr<CommCore>& c,
                            unsigned long long* freed_out = nullptr) {
  if (!c) return false;
  ID3D12Resource* old = nullptr;
  void* slab = nullptr;
  unsigned long long slab_off = 0, slab_len = 0;
  {
    std::lock_guard<std::mutex> lk(c->mu);
    if (c->dropped || !c->real || !c->dev) return false;
    ID3D12Resource* dummy = comm_shared_dummy(c->dev, c->desc.Format);
    if (!dummy) return false;
    old = c->real;
    slab = c->slab;
    slab_off = c->slab_off; slab_len = c->slab_len;
    c->real = dummy;
    c->slab = nullptr;
    c->dropped = true;
    if (freed_out) *freed_out = c->alloc;  // dummy compartido: coste por recurso = 0
    trt_one_s::CommHist::sub(c->cls, c->alloc, c->waste);
    c->cls = trt_one_s::comm_class(0);
    c->alloc = 0;
    c->waste = 0;
    trt_one_s::CommHist::add(c->cls, 0, 0);
    void* w = c->wrapper;
    if (w) {
      auto& reg = Registry::instance();
      std::lock_guard<std::mutex> g(reg.lock);
      auto it = reg.entries.find(w);
      if (it != reg.entries.end()) it->second = dummy;
    }
  }
  if (old) old->Release();
  if (slab) trt_one_s::comm_slab_free(slab, slab_off, slab_len);
  return true;
}

// Marca de uso reciente: las llamadas del host que reciben un wrapper (por
// p.ej. ResourceBarrier/Create*View) tocan el Core; el endpoint H2 no toca
// recursos tocados en los ultimos segundos.
inline void comm_touch(const void* p) {
  if (!p) return;
  std::lock_guard<std::mutex> lk(g_comm_mu);
  auto it = g_comm_touch_map.find(p);
  if (it == g_comm_touch_map.end()) return;
  if (auto c = it->second.lock()) c->touch.store(GetTickCount64(), std::memory_order_relaxed);
}

inline ID3D12Resource* res_unwrap(ID3D12Resource* p) {
  if (!p) return nullptr;
  comm_touch(p);
  return unwrap(p);
}
// Lazy native PSO. La biblioteca "Building Shaders" del juego pide decenas de
// miles de Create*PipelineState con DXIL nativo; newbe está serializado en el
// driver (~2.6 s medio) y la carga tardaría horas. Se devuelve enseguida un PSO
// placeholder con los stubs SM5.1 y se guarda el descriptor original; el primer
// bind (SetPipelineState/Reset/ClearState) compila el PSO real por el camino
// nativo de siempre y bindea ése. Los PSOs de la biblioteca que nunca se
// dibujan no se compilan nunca.
// .543: registro compacto (~64 B) en vez de copiar las descs completas
// (gd+cd ≈ 640 B + shared_ptr + IL por PSO → ~110 MB con 118k): el estado de
// render se interna por blob único, el InputLayout en un pool compartido y
// VS/PS (o CS) quedan en el propio registro.
struct LazyState {
  ID3D12RootSignature* rs;
  D3D12_SHADER_BYTECODE ds, hs, gs;
  D3D12_BLEND_DESC blend;
  D3D12_RASTERIZER_DESC raster;
  D3D12_DEPTH_STENCIL_DESC depth;
  DXGI_SAMPLE_DESC sd;
  UINT sample_mask, node, so_rast;
  D3D12_INDEX_BUFFER_STRIP_CUT_VALUE bstrip;
  D3D12_PRIMITIVE_TOPOLOGY_TYPE topo;
  UINT nrt;
  DXGI_FORMAT dsv, rtv[8];
  D3D12_PIPELINE_STATE_FLAGS pflags;
};
static_assert(std::is_trivially_copyable_v<LazyState>);
struct LazyPso {
  std::atomic<uint8_t> state{0};   // 0 pendiente, 1 compilando, 2 listo, 3 fallo
  uint8_t kind=0;                  // 0 graphics, 1 compute
  uint16_t pad=0;
  uint32_t state_idx=0;            // indice en g_lazy_states
  uint32_t il_off=0xffffffffu;     // offset (elementos) en g_lazy_il; 0xffffffff = sin InputLayout
  uint32_t il_count=0;
  uint32_t tag_a=0,tag_b=0;        // vs/ps o cs del DXIL original
  const uint8_t* ptr_a=nullptr; const uint8_t* ptr_b=nullptr;
  uint32_t sz_a=0,sz_b=0;
  uint32_t pad2=0;
  uint8_t host_only=0;             // 1 = DeferredPipeline propio (sin objeto nativo)
  std::atomic<void*> real{nullptr};  // wrapper del PSO real (ref retenido)
  // .560 H1-2: censo/eviction. Ultimo bind (SetPipelineState/Reset/ClearState)
  // y contador de binds; el endpoint PSO-FREE solo suelta reales frios.
  std::atomic<uint64_t> last_bind_ms{0};
  std::atomic<uint32_t> binds{0};
};
static_assert(sizeof(LazyPso)<=96,"LazyPso debe seguir compacto");
inline std::mutex g_lazy_mu;
inline std::unordered_map<const void*,LazyPso*> g_lazy_map;
inline std::vector<LazyPso*> g_lazy_orphans;   // .554: placeholders ya muertos, recogibles en el drop
inline std::vector<LazyState> g_lazy_states;
inline std::unordered_map<uint32_t,std::vector<uint32_t>> g_lazy_state_ix;
inline std::vector<D3D12_INPUT_ELEMENT_DESC> g_lazy_il;
inline std::unordered_map<uint32_t,std::vector<std::pair<uint32_t,uint32_t>>> g_lazy_il_ix;
inline std::atomic<uint64_t> g_lazy_bytes{0};
inline std::atomic<uint32_t> g_lazy_count{0};
inline std::atomic<unsigned> g_pso_live{0};  // .560: wrappers Pipeline vivos
inline std::atomic<const void*> g_lazy_fast_raw[4096]{};
inline std::atomic<const void*> g_lazy_fast_real[4096]{};
inline std::atomic<void*> g_lazy_fast_rec[4096]{};  // .560: rec para last_bind
using LazyCompileHook=void*(*)(void*,LazyPso&);
inline LazyCompileHook g_lazy_hook=nullptr;
inline void* g_lazy_ctx=nullptr;
inline size_t lazy_budget_bytes(){ return trt_one_s::lazy_pso_mb?(size_t)trt_one_s::lazy_pso_mb<<20:(256ull<<20); }
inline uint32_t lazy_hash(const void* data,size_t n){
  const auto* p=static_cast<const uint8_t*>(data);uint32_t h=2166136261u;
  for(size_t i=0;i<n;i++){h^=p[i];h*=16777619u;}
  return h;
}
inline bool lazy_pso_full(size_t add){
  if(g_lazy_count.load(std::memory_order_relaxed)>=160000)return true;
  return g_lazy_bytes.load(std::memory_order_relaxed)+add>lazy_budget_bytes();
}
// Llamadas con g_lazy_mu tomado. Devuelve el indice del blob y suma a 'added'
// solo si el estado es nuevo (AddRef de la root signature una vez por blob).
inline uint32_t lazy_intern_state(const LazyState& s,size_t& added){
  const uint32_t h=lazy_hash(&s,sizeof(s));
  auto& bucket=g_lazy_state_ix[h];
  for(uint32_t i:bucket)
    if(!std::memcmp(&g_lazy_states[i],&s,sizeof(s)))return i;
  const uint32_t idx=(uint32_t)g_lazy_states.size();
  g_lazy_states.push_back(s);
  if(s.rs)s.rs->AddRef();
  bucket.push_back(idx);
  added+=sizeof(LazyState);
  return idx;
}
inline uint32_t lazy_intern_il(const D3D12_INPUT_ELEMENT_DESC* el,UINT n,size_t& added){
  if(!n||!el)return 0xffffffffu;
  const uint32_t h=lazy_hash(el,(size_t)n*sizeof(D3D12_INPUT_ELEMENT_DESC));
  auto& bucket=g_lazy_il_ix[h];
  for(auto& q:bucket)
    if(q.second==n && !std::memcmp(&g_lazy_il[q.first],el,(size_t)n*sizeof(D3D12_INPUT_ELEMENT_DESC)))return q.first;
  const uint32_t off=(uint32_t)g_lazy_il.size();
  g_lazy_il.insert(g_lazy_il.end(),el,el+n);
  bucket.push_back({off,n});
  added+=(size_t)n*sizeof(D3D12_INPUT_ELEMENT_DESC);
  return off;
}
inline void lazy_account(size_t added){
  g_lazy_bytes.fetch_add(added);
  g_lazy_count.fetch_add(1,std::memory_order_release);
  trt_one_s::gpu.lazy_pso_count=g_lazy_count.load(std::memory_order_relaxed);
  trt_one_s::gpu.lazy_pso_mb=(uint32_t)(g_lazy_bytes.load(std::memory_order_relaxed)>>20);
}
inline void lazy_pso_register_gfx(ID3D12PipelineState* raw,const D3D12_GRAPHICS_PIPELINE_STATE_DESC* orig,uint32_t vs,uint32_t ps,bool host_only=false){
  if(!raw||!orig)return;
  if(orig->InputLayout.NumElements>32)return;
  try{
    // Copia campo a campo (no asignacion de struct): deja el padding del blob
    // en cero para que el interning por memcmp sea canonico.
    LazyState st{};
    st.rs=orig->pRootSignature;
    st.ds.pShaderBytecode=orig->DS.pShaderBytecode;st.ds.BytecodeLength=orig->DS.BytecodeLength;
    st.hs.pShaderBytecode=orig->HS.pShaderBytecode;st.hs.BytecodeLength=orig->HS.BytecodeLength;
    st.gs.pShaderBytecode=orig->GS.pShaderBytecode;st.gs.BytecodeLength=orig->GS.BytecodeLength;
    const auto& bs=orig->BlendState;
    st.blend.AlphaToCoverageEnable=bs.AlphaToCoverageEnable;
    st.blend.IndependentBlendEnable=bs.IndependentBlendEnable;
    const UINT nrt=orig->NumRenderTargets>8?8:orig->NumRenderTargets;
    for(UINT i=0;i<nrt;i++){
      const auto& s=bs.RenderTarget[i];auto& d=st.blend.RenderTarget[i];
      d.BlendEnable=s.BlendEnable;d.LogicOpEnable=s.LogicOpEnable;
      d.SrcBlend=s.SrcBlend;d.DestBlend=s.DestBlend;d.BlendOp=s.BlendOp;
      d.SrcBlendAlpha=s.SrcBlendAlpha;d.DestBlendAlpha=s.DestBlendAlpha;d.BlendOpAlpha=s.BlendOpAlpha;
      d.LogicOp=s.LogicOp;d.RenderTargetWriteMask=s.RenderTargetWriteMask;
    }
    const auto& rz=orig->RasterizerState;
    st.raster.FillMode=rz.FillMode;st.raster.CullMode=rz.CullMode;
    st.raster.FrontCounterClockwise=rz.FrontCounterClockwise;st.raster.DepthBias=rz.DepthBias;
    st.raster.DepthBiasClamp=rz.DepthBiasClamp;st.raster.SlopeScaledDepthBias=rz.SlopeScaledDepthBias;
    st.raster.DepthClipEnable=rz.DepthClipEnable;st.raster.MultisampleEnable=rz.MultisampleEnable;
    st.raster.AntialiasedLineEnable=rz.AntialiasedLineEnable;st.raster.ForcedSampleCount=rz.ForcedSampleCount;
    st.raster.ConservativeRaster=rz.ConservativeRaster;
    const auto& dp=orig->DepthStencilState;
    st.depth.DepthEnable=dp.DepthEnable;st.depth.DepthWriteMask=dp.DepthWriteMask;st.depth.DepthFunc=dp.DepthFunc;
    st.depth.StencilEnable=dp.StencilEnable;st.depth.StencilReadMask=dp.StencilReadMask;st.depth.StencilWriteMask=dp.StencilWriteMask;
    st.depth.FrontFace.StencilFailOp=dp.FrontFace.StencilFailOp;st.depth.FrontFace.StencilDepthFailOp=dp.FrontFace.StencilDepthFailOp;
    st.depth.FrontFace.StencilPassOp=dp.FrontFace.StencilPassOp;st.depth.FrontFace.StencilFunc=dp.FrontFace.StencilFunc;
    st.depth.BackFace.StencilFailOp=dp.BackFace.StencilFailOp;st.depth.BackFace.StencilDepthFailOp=dp.BackFace.StencilDepthFailOp;
    st.depth.BackFace.StencilPassOp=dp.BackFace.StencilPassOp;st.depth.BackFace.StencilFunc=dp.BackFace.StencilFunc;
    st.sd.Count=orig->SampleDesc.Count;st.sd.Quality=orig->SampleDesc.Quality;
    st.sample_mask=orig->SampleMask;
    st.node=orig->NodeMask;
    st.so_rast=orig->StreamOutput.RasterizedStream;
    st.bstrip=orig->IBStripCutValue;
    st.topo=orig->PrimitiveTopologyType;
    st.nrt=orig->NumRenderTargets;
    st.dsv=orig->DSVFormat;
    for(UINT i=0;i<nrt;i++)st.rtv[i]=orig->RTVFormats[i];
    st.pflags=orig->Flags;
    auto rec=new(std::nothrow) LazyPso();
    if(!rec)return;
    rec->kind=0;rec->host_only=host_only?1:0;rec->tag_a=vs;rec->tag_b=ps;
    rec->ptr_a=static_cast<const uint8_t*>(orig->VS.pShaderBytecode);rec->sz_a=(uint32_t)orig->VS.BytecodeLength;
    rec->ptr_b=static_cast<const uint8_t*>(orig->PS.pShaderBytecode);rec->sz_b=(uint32_t)orig->PS.BytecodeLength;
    std::lock_guard<std::mutex> lk(g_lazy_mu);
    if(g_lazy_map.find(raw)!=g_lazy_map.end()){delete rec;return;}
    if(lazy_pso_full(sizeof(LazyPso)+sizeof(LazyState)+64)){delete rec;return;}
    size_t added=sizeof(LazyPso);
    rec->state_idx=lazy_intern_state(st,added);
    if(orig->InputLayout.NumElements&&orig->InputLayout.pInputElementDescs){
      rec->il_off=lazy_intern_il(orig->InputLayout.pInputElementDescs,orig->InputLayout.NumElements,added);
      rec->il_count=orig->InputLayout.NumElements;
    }
    g_lazy_map.emplace(raw,rec);
    lazy_account(added);
  }catch(...){}
}
inline void lazy_pso_register_cs(ID3D12PipelineState* raw,const D3D12_COMPUTE_PIPELINE_STATE_DESC* orig,uint32_t cs,bool host_only=false){
  if(!raw||!orig)return;
  try{
    LazyState st{};
    st.rs=orig->pRootSignature;
    st.node=orig->NodeMask;
    st.pflags=orig->Flags;
    auto rec=new(std::nothrow) LazyPso();
    if(!rec)return;
    rec->kind=1;rec->host_only=host_only?1:0;rec->tag_a=cs;
    rec->ptr_a=static_cast<const uint8_t*>(orig->CS.pShaderBytecode);rec->sz_a=(uint32_t)orig->CS.BytecodeLength;
    std::lock_guard<std::mutex> lk(g_lazy_mu);
    if(g_lazy_map.find(raw)!=g_lazy_map.end()){delete rec;return;}
    if(lazy_pso_full(sizeof(LazyPso)+sizeof(LazyState))){delete rec;return;}
    size_t added=sizeof(LazyPso);
    rec->state_idx=lazy_intern_state(st,added);
    g_lazy_map.emplace(raw,rec);
    lazy_account(added);
  }catch(...){}
}
inline bool lazy_get_state(uint32_t idx,LazyState& out){
  std::lock_guard<std::mutex> lk(g_lazy_mu);
  if(idx>=g_lazy_states.size())return false;
  out=g_lazy_states[idx];
  return true;
}
inline bool lazy_get_il(uint32_t off,uint32_t count,std::vector<D3D12_INPUT_ELEMENT_DESC>& out){
  if(off==0xffffffffu||!count)return false;
  std::lock_guard<std::mutex> lk(g_lazy_mu);
  if((size_t)off+count>g_lazy_il.size())return false;
  out.assign(g_lazy_il.begin()+off,g_lazy_il.begin()+off+count);
  return true;
}
// Devuelve el wrapper del PSO real si 'raw' es un placeholder diferido;
// nullptr si no es lazy o la compilación falló (el caller deja el stub).
inline ID3D12PipelineState* lazy_pso_bind(ID3D12PipelineState* raw){
  if(!raw)return nullptr;
  if(g_lazy_count.load(std::memory_order_acquire)==0)return nullptr;
  const size_t h=(reinterpret_cast<uintptr_t>(raw)>>4)%4096;
  if(g_lazy_fast_raw[h].load(std::memory_order_acquire)==raw){
    if(auto* frec=static_cast<LazyPso*>(g_lazy_fast_rec[h].load(std::memory_order_acquire))){
      frec->last_bind_ms.store(GetTickCount64(),std::memory_order_relaxed);
      frec->binds.fetch_add(1,std::memory_order_relaxed);
    }
    auto* r=static_cast<ID3D12PipelineState*>(const_cast<void*>(g_lazy_fast_real[h].load(std::memory_order_acquire)));
    if(r)return r;
  }
  LazyPso* rec=nullptr;
  {
    std::lock_guard<std::mutex> lk(g_lazy_mu);
    auto it=g_lazy_map.find(raw);
    if(it!=g_lazy_map.end())rec=it->second;
  }
  if(!rec)return nullptr;
  rec->last_bind_ms.store(GetTickCount64(),std::memory_order_relaxed);
  rec->binds.fetch_add(1,std::memory_order_relaxed);
  void* r=rec->real.load(std::memory_order_acquire);
  if(r){
    g_lazy_fast_raw[h].store(raw,std::memory_order_release);
    g_lazy_fast_rec[h].store(rec,std::memory_order_release);
    g_lazy_fast_real[h].store(r,std::memory_order_release);
    return static_cast<ID3D12PipelineState*>(r);
  }
  uint8_t expect=0;
  if(!rec->state.compare_exchange_strong(expect,1)){
    if(rec->state.load()==3)return nullptr;
    for(int i=0;i<3600 && rec->state.load()==1;++i)Sleep(50);
    r=rec->real.load(std::memory_order_acquire);
    if(!r)return nullptr;
    g_lazy_fast_raw[h].store(raw,std::memory_order_release);
    g_lazy_fast_rec[h].store(rec,std::memory_order_release);
    g_lazy_fast_real[h].store(r,std::memory_order_release);
    return static_cast<ID3D12PipelineState*>(r);
  }
  void* rr=nullptr;
  if(g_lazy_hook)rr=g_lazy_hook(g_lazy_ctx,*rec);
  if(rr){
    rec->real.store(rr,std::memory_order_release);
    rec->state.store(2,std::memory_order_release);
    g_lazy_fast_raw[h].store(raw,std::memory_order_release);
    g_lazy_fast_rec[h].store(rec,std::memory_order_release);
    g_lazy_fast_real[h].store(rr,std::memory_order_release);
    return static_cast<ID3D12PipelineState*>(rr);
  }
  rec->state.store(3,std::memory_order_release);
  return nullptr;
}
inline bool lazy_pso_has(const void* raw){
  if(!raw)return false;
  std::lock_guard<std::mutex> lk(g_lazy_mu);
  return g_lazy_map.find(raw)!=g_lazy_map.end();
}
inline bool lazy_is_deferred(const void* raw){
  if(!raw || g_lazy_count.load(std::memory_order_acquire)==0) return false;
  std::lock_guard<std::mutex> lk(g_lazy_mu);
  auto it=g_lazy_map.find(raw);
  return it!=g_lazy_map.end() && it->second && it->second->host_only;
}
// .545: quita un placeholder diferido del mapa al morir el wrapper. El
// LazyPso se conserva (como los del camino nativo) para no liberar un PSO
// que una command list pueda estar referenciando.
inline void lazy_pso_drop(const void* raw){
  if(!raw)return;
  {
    std::lock_guard<std::mutex> lk(g_lazy_mu);
    auto it=g_lazy_map.find(raw);
    if(it!=g_lazy_map.end()){
      // .554: el registro no se libera aqui (un bind concurrente puede tener el
      // puntero); se guarda como huerfano para que el drop del menu lo cobre.
      if(it->second)g_lazy_orphans.push_back(it->second);
      g_lazy_map.erase(it);
    }
  }
  const size_t h=(reinterpret_cast<uintptr_t>(raw)>>4)%4096;
  if(g_lazy_fast_raw[h].load(std::memory_order_acquire)==raw){
    g_lazy_fast_raw[h].store(nullptr,std::memory_order_release);
    g_lazy_fast_real[h].store(nullptr,std::memory_order_release);
    g_lazy_fast_rec[h].store(nullptr,std::memory_order_release);
  }
}
// .554: cobra los registros huerfanos (placeholder ya destruido por el guest).
// Salta los que estan compilando ahora (state==1) para no pelear con un bind.
inline void lazy_reap_orphans(unsigned& freed_recs,unsigned& freed_real){
  std::lock_guard<std::mutex> lk(g_lazy_mu);
  size_t keep=0;
  for(size_t i=0;i<g_lazy_orphans.size();++i){
    LazyPso* rec=g_lazy_orphans[i];
    if(!rec)continue;
    if(rec->state.load(std::memory_order_acquire)==1){g_lazy_orphans[keep++]=rec;continue;}
    void* r=rec->real.exchange(nullptr,std::memory_order_acq_rel);
    if(r){static_cast<ID3D12PipelineState*>(r)->Release();++freed_real;}
    delete rec;
    ++freed_recs;
    g_lazy_count.fetch_sub(1,std::memory_order_relaxed);
  }
  g_lazy_orphans.resize(keep);
  trt_one_s::gpu.lazy_pso_count=g_lazy_count.load(std::memory_order_relaxed);
}
// .560 H1-2: censo de PSOs vivos por clase y liberacion de PSOs reales
// frios (prueba de humo, bajo demanda). El wrapper que el guest posee no se
// toca: solo se suelta la ref del PSO real compilado en el bind; el proximo
// bind lo recompila por el camino lazy existente.
struct PsoCensus {
  unsigned lazy_total=0, lazy_host_only=0, lazy_host_only_real=0,
           lazy_placeholder=0, lazy_placeholder_real=0, lazy_compiled=0,
           lazy_failed=0, lazy_pending=0, lazy_binding=0, lazy_evictable=0,
           pipeline_live=0;
};
inline PsoCensus pso_census(unsigned ttl_s=60){
  PsoCensus c;
  const uint64_t now=GetTickCount64();
  std::lock_guard<std::mutex> lk(g_lazy_mu);
  for(auto& kv:g_lazy_map){
    LazyPso* r=kv.second;
    if(!r)continue;
    ++c.lazy_total;
    void* real=r->real.load(std::memory_order_relaxed);
    const uint8_t st=r->state.load(std::memory_order_relaxed);
    if(r->host_only){++c.lazy_host_only;if(real)++c.lazy_host_only_real;}
    else{++c.lazy_placeholder;if(real)++c.lazy_placeholder_real;}
    if(real){
      ++c.lazy_compiled;
      const uint64_t lb=r->last_bind_ms.load(std::memory_order_relaxed);
      if(!lb || (now>lb && now-lb>(uint64_t)ttl_s*1000ull))++c.lazy_evictable;
    }
    if(st==3)++c.lazy_failed;
    else if(st==0)++c.lazy_pending;
    else if(st==1)++c.lazy_binding;
  }
  c.pipeline_live=g_pso_live.load(std::memory_order_relaxed);
  return c;
}
// Suelta los reales con last_bind mas viejo que ttl_s (o nunca bindeados).
// Solo se llama desde el endpoint manual; la proteccion de CLs en vuelo es
// el TTL (un PSO referenciado por un CL reciente se bindea a menudo).
inline unsigned pso_free_cold(unsigned ttl_s, unsigned& evicted){
  const uint64_t now=GetTickCount64();
  std::vector<ID3D12PipelineState*> del;
  evicted=0;
  {
    std::lock_guard<std::mutex> lk(g_lazy_mu);
    for(auto& kv:g_lazy_map){
      LazyPso* r=kv.second;
      if(!r)continue;
      if(r->state.load(std::memory_order_acquire)!=2)continue;
      if(!r->real.load(std::memory_order_acquire))continue;
      const uint64_t lb=r->last_bind_ms.load(std::memory_order_relaxed);
      if(lb && now>lb && now-lb<=(uint64_t)ttl_s*1000ull)continue;
      ++evicted;
      r->state.store(0,std::memory_order_release);
      void* old=r->real.exchange(nullptr,std::memory_order_acq_rel);
      if(old)del.push_back(static_cast<ID3D12PipelineState*>(old));
      const size_t h=(reinterpret_cast<uintptr_t>(kv.first)>>4)%4096;
      if(g_lazy_fast_raw[h].load(std::memory_order_acquire)==kv.first||
         g_lazy_fast_rec[h].load(std::memory_order_acquire)==r){
        g_lazy_fast_raw[h].store(nullptr,std::memory_order_release);
        g_lazy_fast_real[h].store(nullptr,std::memory_order_release);
        g_lazy_fast_rec[h].store(nullptr,std::memory_order_release);
      }
    }
  }
  for(auto* p:del)p->Release();
  return (unsigned)del.size();
}
// .545: placeholder host de un PSO stub que no crea objeto nativo en
// D3D12Core/UMD hasta el primer bind (lazy_pso_bind -> lazy_compile_pso con
// el desc stub). Implementa lo que el juego puede llamar de ID3D12PipelineState:
// recipe privada (para PipelineStore/Pipeline::GetCachedBlob), QI, AddRef/Release.
class DeferredPipeline final : public ID3D12PipelineState {
  std::atomic<ULONG> refs_{1};
  ID3D12Device* const owner_;
  bool has_recipe_{false};
  IndexKey recipe_{};
public:
  explicit DeferredPipeline(ID3D12Device* owner):owner_(owner){owner_->AddRef();}
  ~DeferredPipeline(){lazy_pso_drop(this);owner_->Release();}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid,void** out) override{
    if(!out)return E_POINTER;
    *out=nullptr;
    if(iid==__uuidof(IUnknown)||iid==__uuidof(ID3D12Object)||
       iid==__uuidof(ID3D12DeviceChild)||iid==__uuidof(ID3D12Pageable)||
       iid==__uuidof(ID3D12PipelineState)){
      AddRef();*out=static_cast<ID3D12PipelineState*>(this);return S_OK;
    }
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override{return ++refs_;}
  ULONG STDMETHODCALLTYPE Release() override{auto n=--refs_;if(!n)delete this;return n;}
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid,void** out) override{
    return owner_->QueryInterface(iid,out);
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid,UINT size,const void* data) override{
    if(guid==recipeId && data && size==32){
      std::memcpy(recipe_.data(),data,32);has_recipe_=true;return S_OK;
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown*) override{return S_OK;}
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid,UINT* size,void* data) override{
    if(!size)return E_INVALIDARG;
    if(guid==recipeId && has_recipe_){
      if(data){
        if(*size<32){*size=32;return E_INVALIDARG;}
        std::memcpy(data,recipe_.data(),32);
      }
      *size=32;return S_OK;
    }
    *size=0;return E_FAIL;
  }
  HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override{return S_OK;}
  HRESULT STDMETHODCALLTYPE GetCachedBlob(ID3DBlob** out) override{
    if(out)*out=nullptr;
    return E_FAIL;
  }
};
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

// Registro de query heaps creados por OneSDiagnosticDevice. D3D12Core graba
// E_INVALIDARG en la lista cuando EndQuery/BeginQuery/ResolveQueryData recibe
// un heap invalido (tipo/rango/nodo/device) y AUN ASI encola el comando al
// UMD: Close devuelve 80070057 y el UMD puede tumbar el device (887a0020) al
// ejecutar. Guardamos el desc real para filtrar esas llamadas antes del raw.
struct QueryHeapInfo {
  unsigned type=0xffffffffu, count=0, node_mask=0;
  unsigned ts_mask=0;            // bits por D3D12_COMMAND_LIST_TYPE con timestamp OK
  const void* creator=nullptr;   // OneSDiagnosticDevice* que creo el heap
  ID3D12Device* native_device=nullptr;
};
inline std::mutex g_qh_mu;
inline std::unordered_map<const void*,QueryHeapInfo> g_qh_map;
inline std::atomic<unsigned> g_qh_seen{0};
inline void query_heap_register(const void* heap,const D3D12_QUERY_HEAP_DESC* desc,
                                const void* creator,ID3D12Device* native,unsigned ts_mask){
  if(!heap||!desc)return;
  {
    std::lock_guard<std::mutex> lk(g_qh_mu);
    QueryHeapInfo& e=g_qh_map[heap];
    e.type=static_cast<unsigned>(desc->Type);e.count=desc->Count;
    e.node_mask=desc->NodeMask;e.ts_mask=ts_mask;
    e.creator=creator;e.native_device=native;
  }
  if(g_qh_seen.fetch_add(1)<32){
    // Campos internos del heap nativo (validados por 0x227880: +d0 tipo,
    // +d4 count, +d8 node, +dc/+e0 rango de query types, +e4 delta del contador).
    const auto* hb=reinterpret_cast<const volatile unsigned char*>(heap);
    auto f=[&](size_t o){return (unsigned)*reinterpret_cast<const volatile int*>(hb+o);};
    char m[320];
    snprintf(m,sizeof(m),"one-local: qh created #%u ptr=%p type=%u count=%u node=%u dev=%p hr=0 ts=%u raw d0=%x d4=%x d8=%x dc=%x e0=%x e4=%x",
             g_qh_seen.load(),heap,static_cast<unsigned>(desc->Type),desc->Count,
             desc->NodeMask,creator,ts_mask,f(0xd0),f(0xd4),f(0xd8),f(0xdc),f(0xe0),f(0xe4));
    trt_core_log(m);
  }
}
inline bool query_heap_lookup(const void* heap,QueryHeapInfo& out){
  if(!heap)return false;
  std::lock_guard<std::mutex> lk(g_qh_mu);
  auto it=g_qh_map.find(heap);
  if(it==g_qh_map.end())return false;
  out=it->second;
  return true;
}
inline bool query_heap_type_matches(unsigned heap_type,unsigned query_type){
  switch(heap_type){
    case D3D12_QUERY_HEAP_TYPE_OCCLUSION:
      return query_type==D3D12_QUERY_TYPE_OCCLUSION || query_type==D3D12_QUERY_TYPE_BINARY_OCCLUSION;
    case D3D12_QUERY_HEAP_TYPE_TIMESTAMP:
      return query_type==D3D12_QUERY_TYPE_TIMESTAMP;
    case D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS:
      return query_type==D3D12_QUERY_TYPE_PIPELINE_STATISTICS;
    case D3D12_QUERY_HEAP_TYPE_SO_STATISTICS:
      return query_type>=D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0 &&
             query_type<=D3D12_QUERY_TYPE_SO_STATISTICS_STREAM3;
    case D3D12_QUERY_HEAP_TYPE_VIDEO_DECODE_STATISTICS:
      return query_type==D3D12_QUERY_TYPE_VIDEO_DECODE_STATISTICS;
    case D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP:
      return query_type==D3D12_QUERY_TYPE_TIMESTAMP;
    case D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1:
      return query_type==D3D12_QUERY_TYPE_PIPELINE_STATISTICS1;
    default:return false;
  }
}
// op: 0 BeginQuery, 1 EndQuery, 2 ResolveQueryData.
inline const char* query_validate(unsigned op,const QueryHeapInfo& info,unsigned qtype,
                                  unsigned start,unsigned num,unsigned list_type,unsigned list_node){
  if(!query_heap_type_matches(info.type,qtype))return "type_mismatch";
  if(op==0 && qtype==D3D12_QUERY_TYPE_TIMESTAMP)return "begin_timestamp";
  if(info.type==D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP && list_type!=D3D12_COMMAND_LIST_TYPE_COPY)
    return "copy_heap_noncopy";
  if(info.type==D3D12_QUERY_HEAP_TYPE_TIMESTAMP && list_type==D3D12_COMMAND_LIST_TYPE_COPY)
    return "std_ts_copy_list";
  // D3D12Core exige (list_node & heap_node) == list_node.
  if((list_node & info.node_mask)!=list_node)return "node_mask";
  if(op==2){
    if(!num)return "num_zero";
    if(start+num<start || start+num>info.count)return "range";
  }else if(start>=info.count)return "index";
  if(qtype==D3D12_QUERY_TYPE_TIMESTAMP && list_type<=D3D12_COMMAND_LIST_TYPE_COMPUTE &&
     !(info.ts_mask&(1u<<list_type)))return "ts_unsupported";
  return nullptr;
}
inline void log_query_guard(const char* op,unsigned list_id,const void* heap,bool known,
                            const QueryHeapInfo& info,unsigned qtype,unsigned qidx,unsigned qnum,
                            unsigned list_type,const char* why){
  static std::atomic<unsigned> n{0};
  if(n.fetch_add(1,std::memory_order_relaxed)>=48)return;
  char m[320];
  snprintf(m,sizeof(m),
    "one-local: QUERY-GUARD skip op=%s why=%s id=%u qh=%p known=%d htype=%u hcount=%u hnode=%u qt=%u qi=%u qn=%u ls=%u ts=%u",
    op,why,list_id,heap,known?1:0,known?info.type:0xffffffffu,info.count,info.node_mask,
    qtype,qidx,qnum,list_type,info.ts_mask);
  trt_core_log(m);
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
    g_pso_live.fetch_add(1,std::memory_order_relaxed);
  }
  ~Pipeline(){g_pso_live.fetch_sub(1,std::memory_order_relaxed);}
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
  unsigned clear_and_count(){
    std::array<Entry,4> released{};
    {std::lock_guard guard(lock_);released.swap(recent_);}
    unsigned n=0;
    for(auto& e:released)if(e.state){e.state->Release();++n;}
    return n;
  }
  void clear(){clear_and_count();}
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
  // Query bookkeeping: D3D12Core Close rejects a list with an error recorded
  // earlier (E_INVALIDARG) or an outstanding BeginQuery; keep the counters and
  // last query args so a Close failure names the offending query call.
  std::atomic<unsigned> q_begins{0}, q_ends{0}, last_q_type{0xffffffffu}, last_q_idx{0};
  std::atomic<void*> last_q_heap{nullptr};
  std::atomic<unsigned> q_skips{0};
  std::atomic<long> raw_err_{0};
  std::atomic<long> raw_last_{0};
  unsigned list_type_=0, node_mask_=0;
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
  static HRESULT wrapBound(ID3D12Device* owner,REFIID iid,void** result,MinimumPairs& pairs,ID3D12PipelineState* initial,UINT node_mask=0,D3D12_COMMAND_LIST_TYPE type=D3D12_COMMAND_LIST_TYPE_DIRECT){
    auto hr=wrap(owner,iid,result);
    if(SUCCEEDED(hr)){
      auto* list=static_cast<List*>(static_cast<ID3D12GraphicsCommandList10*>(*result));
      list->minimum.pairs=&pairs;list->minimum.bind(initial);
      list->node_mask_=node_mask;list->list_type_=static_cast<unsigned>(type);
    }
    return hr;
  }
  // Layout real del command list de D3D12Core (D3D12Core.bin .396):
  // raw_ = objeto + 0x110 (thunks 0x232dc0/0x232de0 restan 0x110 antes de
  // Close/Reset/validadores). Sobre el objeto base: +0x128 tipo de lista,
  // +0x12c node mask, +0x1a0 HRESULT (RecordError), +0x1a8 sentinel alloc,
  // +0x1b0 contador de queries activas (BeginQuery suma, EndQuery resta),
  // +0x1c0 mascara de query types soportados, +0x298 flags de estado,
  // +0x2f8 render pass abierto. Solo lectura, diagnostico.
  long core_f(size_t base_off) const {
    return static_cast<long>(*reinterpret_cast<const volatile int*>(
        reinterpret_cast<const volatile unsigned char*>(raw_)+base_off-0x110));
  }
  long long core_q(size_t base_off) const {
    return *reinterpret_cast<const volatile long long*>(
        reinterpret_cast<const volatile unsigned char*>(raw_)+base_off-0x110);
  }
  unsigned core_u8(size_t base_off) const {
    return (unsigned)*(reinterpret_cast<const volatile unsigned char*>(raw_)+base_off-0x110);
  }
  void check_raw_error(const char* call){
    if(!raw_)return;
    const long e=core_f(0x1a0);
    const long prev=raw_last_.exchange(e,std::memory_order_relaxed);
    if(e!=prev && (e<0 || prev<0)){
      static std::atomic<unsigned> chg2{0};
      if(chg2.fetch_add(1,std::memory_order_relaxed)<600){
        char m[256];
        snprintf(m,sizeof(m),"one-local: RAW-CORE-CHG call=%s hr=%08lx prev=%08lx list=%u qcnt=%ld mask=%lx state=%lx tid=%u",
                 call,(unsigned long)e,(unsigned long)prev,id,core_f(0x1b0),(unsigned long)core_f(0x1c0),
                 (unsigned long)core_f(0x298),(unsigned)::GetCurrentThreadId());
        trt_core_log(m);
      }
    }
    if(e<0 && raw_err_.exchange(e)>=0){
      char m[208];
      snprintf(m,sizeof(m),"one-local: RAW-LIST-ERR call=%s hr=%08lx list=%u ptr=%p tid=%u",
               call,(unsigned long)e,id,(void*)raw_,(unsigned)::GetCurrentThreadId());
      trt_core_log(m);
    }
  }
  // Ring de argumentos de las ultimas ops (se vuelca en close failure).
  struct ArgRec { unsigned char kind; unsigned long long a,b,c,d; };
  ArgRec args[8]{};
  std::atomic<unsigned> arg_idx{0};
  void argeq(unsigned char k,unsigned long long a,unsigned long long b=0,unsigned long long c=0,unsigned long long d=0){
    unsigned i=arg_idx.fetch_add(1,std::memory_order_relaxed)&7u;
    args[i]={k,a,b,c,d};
  }
  bool query_allowed(const char* op,unsigned kind,ID3D12QueryHeap* pQueryHeap,D3D12_QUERY_TYPE Type,UINT start,UINT num){
    QueryHeapInfo info{};
    const bool known=query_heap_lookup(pQueryHeap,info);
    const char* why=nullptr;
    if(!known)why="heap_unknown";
    else if(info.creator!=(const void*)owner_)why="heap_device";
    else why=query_validate(kind,info,(unsigned)Type,start,num,list_type_,node_mask_);
    if(why){
      q_skips.fetch_add(1);
      log_query_guard(op,id,(const void*)pQueryHeap,known,info,(unsigned)Type,start,num,list_type_,why);
      return false;
    }
    static std::atomic<unsigned> oklog{0};
    if(oklog.fetch_add(1,std::memory_order_relaxed)<16){
      char m[224];
      snprintf(m,sizeof(m),"one-local: QUERY-OK op=%s id=%u qh=%p htype=%u hcount=%u qt=%u qi=%u qn=%u ls=%u ts=%u",
               op,id,(void*)pQueryHeap,info.type,info.count,(unsigned)Type,start,num,list_type_,info.ts_mask);
      trt_core_log(m);
    }
    return true;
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
    check_raw_error("Close");
    auto hr=raw_->Close();
    if(FAILED(hr)){
      const unsigned removed=(unsigned)owner_->GetDeviceRemovedReason();
      char b[1600];
      int off=snprintf(b,sizeof(b),
               "one-local: LIST-CLOSE FAIL hr=%08x ptr=%p type=%d was_closed=%u closes=%u resets=%u rejected=%d removed=%08x id=%u last_alloc=%p last_state=%p reset_tid=%u close_tid=%u ops=%u pso=%u draws=%u disp=%u qb=%u qe=%u qs=%u qh=%p qt=%08x qi=%u hist=",
               (unsigned)hr,(void*)raw_,(int)raw_->GetType(),was_closed?1u:0u,n,
               resets.load(),minimum.rejected?1:0,removed,id,
               last_alloc.load(),last_state.load(),last_reset_tid.load(),close_tid.load(),
               op_total.load(),pso_ops.load(),draw_ops.load(),dispatch_ops.load(),
               q_begins.load(),q_ends.load(),q_skips.load(),last_q_heap.load(),last_q_type.load(),last_q_idx.load());
      off+=snprintf(b+off,sizeof(b)-(off>0?off:0)," c_err=%08lx c_qcnt=%ld c_mask=%lx c_node=%x c_type=%d c_state=%lx c_rp=%u c_sent=%016llx",
        (unsigned long)core_f(0x1a0),core_f(0x1b0),(unsigned long)core_f(0x1c0),
        (unsigned)core_f(0x12c),(int)core_f(0x128),(unsigned long)core_f(0x298),
        core_u8(0x2f8),(unsigned long long)core_q(0x1a8));
      unsigned total=op_total.load(); unsigned first=total>16?total-16:0;
      for(unsigned i=first;i<total && off<(int)sizeof(b)-48;++i){
        auto& e=hist[i&31];
        off+=snprintf(b+off,sizeof(b)-off," %s@%u",e.name?e.name:"?",e.tid);
      }
      { unsigned ai=arg_idx.load(); unsigned an=ai>8?8:ai;
        for(unsigned j=0;j<an && off<(int)sizeof(b)-110;++j){
          auto& a=args[(ai-an+j)&7u];
          off+=snprintf(b+off,sizeof(b)-off," ar%u=%u,%llx,%llx,%llx,%llx",j,(unsigned)a.kind,a.a,a.b,a.c,a.d);
        } }
      trt_core_log(b);
    }
    return minimum.rejected && SUCCEEDED(hr)?E_NOTIMPL:hr;
  }
  HRESULT STDMETHODCALLTYPE Reset(ID3D12CommandAllocator *pAllocator, ID3D12PipelineState *pInitialState) override {note("Reset");
    auto* state=unwrap(pInitialState);
    if(auto* rw=lazy_pso_bind(state)){pInitialState=rw;state=unwrap(rw);}
    else if(lazy_is_deferred(state)){pInitialState=nullptr;state=nullptr;}
    argeq(1,(unsigned long long)(uintptr_t)pAllocator,(unsigned long long)(uintptr_t)state);
    auto hr=raw_->Reset(pAllocator,state);
    check_raw_error("Reset");
    if(SUCCEEDED(hr)){arg_idx.store(1);args[0]={1,(unsigned long long)(uintptr_t)pAllocator,(unsigned long long)(uintptr_t)state,0,0};minimum.rejected=false;minimum.bind(state);closed=false;last_alloc.store(pAllocator);last_state.store(state);last_reset_tid.store((unsigned)::GetCurrentThreadId());resets.fetch_add(1);q_begins.store(0);q_ends.store(0);last_q_heap.store(nullptr);last_q_type.store(0xffffffffu);last_q_idx.store(0);raw_err_.store(0);auto tg=pso_tag_lookup(state); if(!tg.first&&!tg.second)tg=pso_tag_lookup(pInitialState); cur_a=tg.first;cur_b=tg.second;pso_ring_record(1,tg.first,tg.second,(uint64_t)(uintptr_t)state,id);}
    return hr;
  }
  void STDMETHODCALLTYPE ClearState(ID3D12PipelineState *pPipelineState) override {note("ClearState");
    auto* state=unwrap(pPipelineState);
    if(auto* rw=lazy_pso_bind(state)){pPipelineState=rw;state=unwrap(rw);}
    else if(lazy_is_deferred(state)){pPipelineState=nullptr;state=nullptr;}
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
    raw_->CopyBufferRegion(res_unwrap(pDstBuffer), DstOffset, res_unwrap(pSrcBuffer), SrcOffset, NumBytes);
    check_raw_error("CopyBufferRegion");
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
    D3D12_TEXTURE_COPY_LOCATION dst_fix{}, src_fix{};
    const D3D12_TEXTURE_COPY_LOCATION* pd=pDst;
    const D3D12_TEXTURE_COPY_LOCATION* ps=pSrc;
    if(pDst){dst_fix=*pDst;dst_fix.pResource=res_unwrap(pDst->pResource);pd=&dst_fix;}
    if(pSrc){src_fix=*pSrc;src_fix.pResource=res_unwrap(pSrc->pResource);ps=&src_fix;}
    raw_->CopyTextureRegion(pd, DstX, DstY, DstZ, ps, pSrcBox);
    check_raw_error("CopyTextureRegion");
  }
  void STDMETHODCALLTYPE CopyResource(ID3D12Resource *pDstResource, ID3D12Resource *pSrcResource) override {note("CopyResource");
    return raw_->CopyResource(res_unwrap(pDstResource), res_unwrap(pSrcResource));
  }
  void STDMETHODCALLTYPE CopyTiles(ID3D12Resource *pTiledResource, const D3D12_TILED_RESOURCE_COORDINATE *pTileRegionStartCoordinate, const D3D12_TILE_REGION_SIZE *pTileRegionSize, ID3D12Resource *pBuffer, UINT64 BufferStartOffsetInBytes, D3D12_TILE_COPY_FLAGS Flags) override {note("CopyTiles");
    return raw_->CopyTiles(res_unwrap(pTiledResource), pTileRegionStartCoordinate, pTileRegionSize, res_unwrap(pBuffer), BufferStartOffsetInBytes, Flags);
  }
  void STDMETHODCALLTYPE ResolveSubresource(ID3D12Resource *pDstResource, UINT DstSubresource, ID3D12Resource *pSrcResource, UINT SrcSubresource, DXGI_FORMAT Format) override {note("ResolveSubresource");
    return raw_->ResolveSubresource(res_unwrap(pDstResource), DstSubresource, res_unwrap(pSrcResource), SrcSubresource, Format);
  }
  void STDMETHODCALLTYPE IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY PrimitiveTopology) override {note("IASetPrimitiveTopology");
    raw_->IASetPrimitiveTopology(PrimitiveTopology);
    check_raw_error("IASetPrimitiveTopology");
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
    if(auto* rw=lazy_pso_bind(state)){pPipelineState=rw;state=unwrap(rw);}
    else if(lazy_is_deferred(state)){
      static std::atomic<unsigned> def_fail{0};
      if(def_fail.fetch_add(1)<8)trt_core_log("one-local: deferred lazy PSO bind failed (kept previous state)");
      return;
    }
    minimum.bind(state);
    auto tg=pso_tag_lookup(state); if(!tg.first&&!tg.second)tg=pso_tag_lookup(pPipelineState); cur_a=tg.first;cur_b=tg.second;pso_ring_record(1,tg.first,tg.second,(uint64_t)(uintptr_t)state,id);
    raw_->SetPipelineState(state);
    check_raw_error("SetPipelineState");
  }
  void STDMETHODCALLTYPE ResourceBarrier(UINT NumBarriers, const D3D12_RESOURCE_BARRIER *pBarriers) override {note("ResourceBarrier");
    // .560: los recursos committed de virtual_committed son wrappers
    // (CommResource); D3D12 necesita el nativo, y el chequeo de alias lee
    // bytes del objeto nativo ([res+0x1b0]). Traducir siempre.
    D3D12_RESOURCE_BARRIER stack_bar[16];
    std::vector<D3D12_RESOURCE_BARRIER> heap_bar;
    const D3D12_RESOURCE_BARRIER* pb=pBarriers;
    if(NumBarriers&&pBarriers){
      D3D12_RESOURCE_BARRIER* dst=stack_bar;
      if(NumBarriers>16){heap_bar.resize(NumBarriers);dst=heap_bar.data();}
      for(UINT i=0;i<NumBarriers;++i){
        D3D12_RESOURCE_BARRIER b=pBarriers[i];
        if(b.Type==D3D12_RESOURCE_BARRIER_TYPE_TRANSITION)
          b.Transition.pResource=res_unwrap(b.Transition.pResource);
        else if(b.Type==D3D12_RESOURCE_BARRIER_TYPE_UAV)
          b.UAV.pResource=res_unwrap(b.UAV.pResource);
        else if(b.Type==D3D12_RESOURCE_BARRIER_TYPE_ALIASING){
          b.Aliasing.pResourceBefore=res_unwrap(b.Aliasing.pResourceBefore);
          b.Aliasing.pResourceAfter=res_unwrap(b.Aliasing.pResourceAfter);
        }
        dst[i]=b;
      }
      pb=dst;
    }
    // .399: con defer_place=1 los placed resources del juego se respaldan como
    // committed (CreateCommittedResource en OneSHeap::virtual_committed). El
    // validador de ALIASING de D3D12Core (0x240d50) rechaza con E_INVALIDARG
    // cualquier barrier de aliasing que nombre un recurso committed (kind byte
    // [res+0x1b0]==1) y deja el error grabado en la lista -> Close 80070057 ->
    // device removed 887a0020. Un recurso committed tiene memoria propia (no
    // aliasa), asi que el barrier de aliasing es un no-op seguro de descartar.
    auto rkind=[](const void* r)->unsigned {
      return r?(unsigned)*reinterpret_cast<const volatile unsigned char*>(
          reinterpret_cast<const volatile unsigned char*>(r)+0x1b0):0u;
    };
    bool drop_alias=false;
    for(UINT i=0;i<NumBarriers&&pb;++i){
      if(pb[i].Type!=D3D12_RESOURCE_BARRIER_TYPE_ALIASING)continue;
      if(rkind(pb[i].Aliasing.pResourceBefore)==1u||rkind(pb[i].Aliasing.pResourceAfter)==1u){drop_alias=true;break;}
    }
    { unsigned long long b0=0,c0=0,d0=0;
      if(NumBarriers&&pb){
        b0=(unsigned)pb[0].Type|((unsigned)pb[0].Flags<<8);
        if(pb[0].Type==D3D12_RESOURCE_BARRIER_TYPE_TRANSITION){
          c0=(unsigned)pb[0].Transition.StateBefore|((unsigned long long)(unsigned)pb[0].Transition.StateAfter<<32);
          d0=(uintptr_t)pb[0].Transition.pResource;
        } else if(pb[0].Type==D3D12_RESOURCE_BARRIER_TYPE_UAV){
          d0=(uintptr_t)pb[0].UAV.pResource;
        } else { d0=(uintptr_t)pb[0].Aliasing.pResourceBefore; c0=(uintptr_t)pb[0].Aliasing.pResourceAfter; }
      }
      argeq(3,NumBarriers,b0,c0,d0); }
    const long pre=raw_?core_f(0x1a0):0;
    if(!drop_alias){
      raw_->ResourceBarrier(NumBarriers, pb);
    } else {
      static std::atomic<unsigned> alias_log{0};
      D3D12_RESOURCE_BARRIER stack_buf[64];
      std::vector<D3D12_RESOURCE_BARRIER> heap_buf;
      D3D12_RESOURCE_BARRIER* dst=stack_buf;
      if(NumBarriers>64){heap_buf.resize(NumBarriers);dst=heap_buf.data();}
      UINT kept=0;
      for(UINT i=0;i<NumBarriers&&pb;++i){
        const auto& br=pb[i];
        if(br.Type==D3D12_RESOURCE_BARRIER_TYPE_ALIASING &&
           (rkind(br.Aliasing.pResourceBefore)==1u||rkind(br.Aliasing.pResourceAfter)==1u))continue;
        dst[kept++]=br;
      }
      if(alias_log.fetch_add(1,std::memory_order_relaxed)<8){
        char m[192];
        snprintf(m,sizeof(m),"one-local: RB-ALIAS-DROP list=%u n=%u kept=%u tid=%u",id,NumBarriers,kept,(unsigned)::GetCurrentThreadId());
        trt_core_log(m);
      }
      if(kept)raw_->ResourceBarrier(kept,dst);
    }
    check_raw_error("ResourceBarrier");
    if(raw_ && pre>=0 && core_f(0x1a0)<0){
      static std::atomic<unsigned> rb_diag{0};
      if(rb_diag.fetch_add(1,std::memory_order_relaxed)<32){
        char b[900]; int o=snprintf(b,sizeof(b),"one-local: RB-ERR list=%u n=%u node=%x ls=%d",
          id,NumBarriers,(unsigned)core_f(0x12c),(int)core_f(0x128));
        for(UINT k=0;k<NumBarriers&&k<6&&o<(int)sizeof(b)-220;++k){
          const auto& br=pb[k];
          if(br.Type==D3D12_RESOURCE_BARRIER_TYPE_TRANSITION){
            auto* r=br.Transition.pResource;
            unsigned f0=0,f1=0,f2=0;
            if(r){const volatile unsigned* w=(const volatile unsigned*)r; f0=w[0xf0/4];f1=w[0xfc/4];f2=w[0x100/4];}
            o+=snprintf(b+o,sizeof(b)-o," [T f=%u sub=%x sb=%x sa=%x r=%p f0=%08x f1=%08x f2=%08x]",
              (unsigned)br.Flags,br.Transition.Subresource,(unsigned)br.Transition.StateBefore,(unsigned)br.Transition.StateAfter,(void*)r,f0,f1,f2);
          } else if(br.Type==D3D12_RESOURCE_BARRIER_TYPE_ALIASING){
            o+=snprintf(b+o,sizeof(b)-o," [A f=%u b=%p a=%p]",(unsigned)br.Flags,(void*)br.Aliasing.pResourceBefore,(void*)br.Aliasing.pResourceAfter);
          } else {
            o+=snprintf(b+o,sizeof(b)-o," [U t=%u f=%u r=%p]",(unsigned)br.Type,(unsigned)br.Flags,(void*)br.UAV.pResource);
          }
        }
        trt_core_log(b);
      }
    }
  }
  void STDMETHODCALLTYPE ExecuteBundle(ID3D12GraphicsCommandList *pCommandList) override {note("ExecuteBundle");
    raw_->ExecuteBundle(unwrap(pCommandList));
    if(pCommandList && unwrap(pCommandList)!=pCommandList){auto* b=static_cast<List*>(pCommandList);if(b->minimum.low)minimum.bind(b->minimum.low);}
  }
  void STDMETHODCALLTYPE SetDescriptorHeaps(UINT NumDescriptorHeaps, ID3D12DescriptorHeap *const *ppDescriptorHeaps) override {note("SetDescriptorHeaps");
    argeq(2,NumDescriptorHeaps,
      (unsigned long long)(uintptr_t)(NumDescriptorHeaps>0&&ppDescriptorHeaps?ppDescriptorHeaps[0]:nullptr),
      (unsigned long long)(uintptr_t)(NumDescriptorHeaps>1&&ppDescriptorHeaps?ppDescriptorHeaps[1]:nullptr),
      (unsigned long long)(uintptr_t)ppDescriptorHeaps);
    raw_->SetDescriptorHeaps(NumDescriptorHeaps, ppDescriptorHeaps);
    check_raw_error("SetDescriptorHeaps");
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
    argeq(4,NumRenderTargetDescriptors,
      (unsigned long long)(uintptr_t)(NumRenderTargetDescriptors&&pRenderTargetDescriptors?pRenderTargetDescriptors[0].ptr:0),
      (unsigned long long)RTsSingleHandleToDescriptorRange,
      (unsigned long long)(uintptr_t)(pDepthStencilDescriptor?pDepthStencilDescriptor->ptr:0));
    raw_->OMSetRenderTargets(NumRenderTargetDescriptors, pRenderTargetDescriptors, RTsSingleHandleToDescriptorRange, pDepthStencilDescriptor);
    check_raw_error("OMSetRenderTargets");
  }
  void STDMETHODCALLTYPE ClearDepthStencilView(D3D12_CPU_DESCRIPTOR_HANDLE DepthStencilView, D3D12_CLEAR_FLAGS ClearFlags, FLOAT Depth, UINT8 Stencil, UINT NumRects, const D3D12_RECT *pRects) override {note("ClearDepthStencilView");
    argeq(5,(unsigned long long)DepthStencilView.ptr,(unsigned long long)ClearFlags,(unsigned long long)NumRects,0);
    raw_->ClearDepthStencilView(DepthStencilView, ClearFlags, Depth, Stencil, NumRects, pRects);
    check_raw_error("ClearDepthStencilView");
  }
  void STDMETHODCALLTYPE ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE RenderTargetView, const FLOAT ColorRGBA[ 4 ], UINT NumRects, const D3D12_RECT *pRects) override {note("ClearRenderTargetView");
    argeq(6,(unsigned long long)RenderTargetView.ptr,(unsigned long long)NumRects,0,0);
    raw_->ClearRenderTargetView(RenderTargetView, ColorRGBA, NumRects, pRects);
    check_raw_error("ClearRenderTargetView");
  }
  void STDMETHODCALLTYPE ClearUnorderedAccessViewUint(D3D12_GPU_DESCRIPTOR_HANDLE ViewGPUHandleInCurrentHeap, D3D12_CPU_DESCRIPTOR_HANDLE ViewCPUHandle, ID3D12Resource *pResource, const UINT Values[ 4 ], UINT NumRects, const D3D12_RECT *pRects) override {note("ClearUnorderedAccessViewUint");
    argeq(7,(unsigned long long)ViewGPUHandleInCurrentHeap.ptr,(unsigned long long)ViewCPUHandle.ptr,(unsigned long long)(uintptr_t)pResource,(unsigned long long)NumRects);
    raw_->ClearUnorderedAccessViewUint(ViewGPUHandleInCurrentHeap, ViewCPUHandle, res_unwrap(pResource), Values, NumRects, pRects);
    check_raw_error("ClearUnorderedAccessViewUint");
  }
  void STDMETHODCALLTYPE ClearUnorderedAccessViewFloat(D3D12_GPU_DESCRIPTOR_HANDLE ViewGPUHandleInCurrentHeap, D3D12_CPU_DESCRIPTOR_HANDLE ViewCPUHandle, ID3D12Resource *pResource, const FLOAT Values[ 4 ], UINT NumRects, const D3D12_RECT *pRects) override {note("ClearUnorderedAccessViewFloat");
    argeq(8,(unsigned long long)ViewGPUHandleInCurrentHeap.ptr,(unsigned long long)ViewCPUHandle.ptr,(unsigned long long)(uintptr_t)pResource,(unsigned long long)NumRects);
    raw_->ClearUnorderedAccessViewFloat(ViewGPUHandleInCurrentHeap, ViewCPUHandle, res_unwrap(pResource), Values, NumRects, pRects);
    check_raw_error("ClearUnorderedAccessViewFloat");
  }
  void STDMETHODCALLTYPE DiscardResource(ID3D12Resource *pResource, const D3D12_DISCARD_REGION *pRegion) override {note("DiscardResource");
    if(pRegion) argeq(9,(unsigned long long)(uintptr_t)pResource,(unsigned long long)(uintptr_t)pRegion,
      (unsigned long long)pRegion->FirstSubresource|((unsigned long long)pRegion->NumSubresources<<32),
      (unsigned long long)pRegion->NumRects);
    else argeq(9,(unsigned long long)(uintptr_t)pResource,0,0,0);
    raw_->DiscardResource(res_unwrap(pResource), pRegion);
    check_raw_error("DiscardResource");
  }
  // D3D12Core guarda el primer error en la lista y Close() lo devuelve; aun
  // asi encola el comando invalido al UMD (de ahi el 887a0020 posterior). La
  // guarda valida el heap registrado (tipo/rango/nodo/device) y no envia al
  // driver las queries timestamp (ts_mask=0) ni ninguna que D3D12Core vaya a
  // rechazar. Las demas query types pasan intactas.
  void STDMETHODCALLTYPE BeginQuery(ID3D12QueryHeap *pQueryHeap, D3D12_QUERY_TYPE Type, UINT Index) override {note("BeginQuery");
    q_begins.fetch_add(1);
    last_q_heap.store(pQueryHeap);last_q_type.store((unsigned)Type);last_q_idx.store(Index);
    if(!query_allowed("BeginQuery",0,pQueryHeap,Type,Index,1))return;
    raw_->BeginQuery(pQueryHeap, Type, Index);
    check_raw_error("BeginQuery");
  }
  void STDMETHODCALLTYPE EndQuery(ID3D12QueryHeap *pQueryHeap, D3D12_QUERY_TYPE Type, UINT Index) override {note("EndQuery");
    q_ends.fetch_add(1);
    last_q_heap.store(pQueryHeap);last_q_type.store((unsigned)Type);last_q_idx.store(Index);
    if(!query_allowed("EndQuery",1,pQueryHeap,Type,Index,1))return;
    raw_->EndQuery(pQueryHeap, Type, Index);
    check_raw_error("EndQuery");
  }
  void STDMETHODCALLTYPE ResolveQueryData(ID3D12QueryHeap *pQueryHeap, D3D12_QUERY_TYPE Type, UINT StartIndex, UINT NumQueries, ID3D12Resource *pDestinationBuffer, UINT64 AlignedDestinationBufferOffset) override {note("ResolveQueryData");
    if(!query_allowed("ResolveQueryData",2,pQueryHeap,Type,StartIndex,NumQueries))return;
    raw_->ResolveQueryData(pQueryHeap, Type, StartIndex, NumQueries, res_unwrap(pDestinationBuffer), AlignedDestinationBufferOffset);
    check_raw_error("ResolveQueryData");
  }
  void STDMETHODCALLTYPE SetPredication(ID3D12Resource *pBuffer, UINT64 AlignedBufferOffset, D3D12_PREDICATION_OP Operation) override {note("SetPredication");
    return raw_->SetPredication(res_unwrap(pBuffer), AlignedBufferOffset, Operation);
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
    auto* argb=res_unwrap(pArgumentBuffer);
    auto* cntb=res_unwrap(pCountBuffer);
    minimum.record(raw_,!minimum.high||pureDispatch(pCommandSignature),[&]{raw_->ExecuteIndirect(pCommandSignature, MaxCommandCount, argb, ArgumentBufferOffset, cntb, CountBufferOffset);});
  }
  void STDMETHODCALLTYPE AtomicCopyBufferUINT(ID3D12Resource *pDstBuffer, UINT64 DstOffset, ID3D12Resource *pSrcBuffer, UINT64 SrcOffset, UINT Dependencies, ID3D12Resource *const *ppDependentResources, const D3D12_SUBRESOURCE_RANGE_UINT64 *pDependentSubresourceRanges) override {note("AtomicCopyBufferUINT");
    auto* p=extension<ID3D12GraphicsCommandList1,0>();
    if(!p) return;
    std::vector<ID3D12Resource*> dep;
    if(Dependencies&&ppDependentResources){dep.resize(Dependencies);for(UINT i=0;i<Dependencies;++i)dep[i]=res_unwrap(ppDependentResources[i]);}
    return p->AtomicCopyBufferUINT(res_unwrap(pDstBuffer), DstOffset, res_unwrap(pSrcBuffer), SrcOffset, Dependencies, dep.empty()?ppDependentResources:dep.data(), pDependentSubresourceRanges);
  }
  void STDMETHODCALLTYPE AtomicCopyBufferUINT64(ID3D12Resource *pDstBuffer, UINT64 DstOffset, ID3D12Resource *pSrcBuffer, UINT64 SrcOffset, UINT Dependencies, ID3D12Resource *const *ppDependentResources, const D3D12_SUBRESOURCE_RANGE_UINT64 *pDependentSubresourceRanges) override {note("AtomicCopyBufferUINT64");
    auto* p=extension<ID3D12GraphicsCommandList1,0>();
    if(!p) return;
    std::vector<ID3D12Resource*> dep;
    if(Dependencies&&ppDependentResources){dep.resize(Dependencies);for(UINT i=0;i<Dependencies;++i)dep[i]=res_unwrap(ppDependentResources[i]);}
    return p->AtomicCopyBufferUINT64(res_unwrap(pDstBuffer), DstOffset, res_unwrap(pSrcBuffer), SrcOffset, Dependencies, dep.empty()?ppDependentResources:dep.data(), pDependentSubresourceRanges);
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
    return p->ResolveSubresourceRegion(res_unwrap(pDstResource), DstSubresource, DstX, DstY, res_unwrap(pSrcResource), SrcSubresource, pSrcRect, Format, ResolveMode);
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
    return p->RSSetShadingRateImage(res_unwrap(shadingRateImage));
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
    return raw_->UpdateTileMappings(res_unwrap(pResource), NumResourceRegions, pResourceRegionStartCoordinates, pResourceRegionSizes, pHeap, NumRanges, pRangeFlags, pHeapRangeStartOffsets, pRangeTileCounts, Flags);
  }
  void STDMETHODCALLTYPE CopyTileMappings(ID3D12Resource *pDstResource, const D3D12_TILED_RESOURCE_COORDINATE *pDstRegionStartCoordinate, ID3D12Resource *pSrcResource, const D3D12_TILED_RESOURCE_COORDINATE *pSrcRegionStartCoordinate, const D3D12_TILE_REGION_SIZE *pRegionSize, D3D12_TILE_MAPPING_FLAGS Flags) override {
    return raw_->CopyTileMappings(res_unwrap(pDstResource), pDstRegionStartCoordinate, res_unwrap(pSrcResource), pSrcRegionStartCoordinate, pRegionSize, Flags);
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
