#pragma once
#include <mutex>
#include <shared_mutex>
#include <functional>
#include <memory>
#include <cstdlib>
#include "ones_heap.h"
#include "ones_catalog.h"
#include "ones_pipelines.h"
#include "ones_index.h"
#include "ones_objects.h"
#include "ones_psocache.h"
#include "ones_transfer.h"
#include "../trt/ones_boot_markers.h"
#include "ones_staging.h"
#include "../trt/thunk.h"
#include "../trt/ones_local.h"
#include "../trt/one_s_profile.h"
#include "../trt/ones_gpu.h"
extern "C" int trt_sm51_parallel_pso;
extern "C" int trt_sm51_no_index;
// D3D12Core caches the device's max shader model at [device+0x224] and reads
// it when choosing the UMD compile path (SM5.1 legacy vs SM6.x newbe). With
// the global cap patched off the device stays SM5.1 (fast legacy path for
// catalog shaders); for an untranslated DXIL shader we bump the field to 0x66
// only for that Create*PipelineState call, serialized against other toggles.
inline uint32_t trt_dev_sm_read(ID3D12Device* dev) {
  if(!dev) return 0;
  return *reinterpret_cast<volatile uint32_t*>(
      reinterpret_cast<unsigned char*>(dev) + 0x224);
}
inline void trt_dev_sm_write(ID3D12Device* dev, uint32_t v) {
  if(!dev) return;
  *reinterpret_cast<volatile uint32_t*>(
      reinterpret_cast<unsigned char*>(dev) + 0x224) = v;
}
// Driver shader compilation (SC_DLL) uses deep stack frames; guest worker
// threads/fibers can run with small stacks. Run native PSO creation on a
// dedicated 4 MiB-stack worker per calling thread. Every wait is bounded so a
// stuck driver call cannot wedge the guest: TRT_PSO_TIMEOUT_MS overrides;
// default is 20 s for diagnostic stub pairs and 300 s otherwise. A create
// still pending after 10 s logs "pso create slow" and keeps waiting. Jobs own
// heap copies of their descriptor/GUID/out-slot, so abandoning a stuck worker
// never leaves it pointing into caller stack.
struct TrtBigStackRunner {
  HANDLE req=nullptr, done=nullptr, th=nullptr;
  std::function<HRESULT()> job;
  HRESULT hr=E_FAIL;
  std::atomic<DWORD> tid{0};
  bool timed_out=false, dead=false, faulted=false;
  DWORD exit_code=0;
  static int seh_filter(DWORD code){
    return code==EXCEPTION_ACCESS_VIOLATION || code==EXCEPTION_ILLEGAL_INSTRUCTION ||
           code==EXCEPTION_DATATYPE_MISALIGNMENT || code==EXCEPTION_IN_PAGE_ERROR;
  }
  // newbe/scdxil can null-deref on specific shaders; catch SEH on the worker
  // so the host survives and the caller can fall back to the catalog.
  static HRESULT call_job_seh(std::function<HRESULT()>* fn,bool* faulted){
    *faulted=false;
    __try{
      return (*fn)();
    }__except(seh_filter(GetExceptionCode())?EXCEPTION_EXECUTE_HANDLER:EXCEPTION_CONTINUE_SEARCH){
      *faulted=true;
      return E_FAIL;
    }
  }
  static DWORD WINAPI proc(LPVOID arg){
    auto* r=static_cast<TrtBigStackRunner*>(arg);
    r->tid.store(GetCurrentThreadId());
    // Driver/newbe compilation is CPU-bound; keep the render/main threads and
    // catalog compiles ahead of native workers so FPS holds during warmup.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for(;;){
      WaitForSingleObject(r->req, INFINITE);
      if(!r->job)break;
      HRESULT h=E_FAIL;
      bool seh=false;
      try{ h=call_job_seh(&r->job,&seh); }catch(...){ h=E_FAIL; }
      r->hr=h;
      r->faulted=seh;
      r->job=nullptr;
      SetEvent(r->done);
      if(seh)return 0;
    }
    return 0;
  }
  void reset(){
    if(th)CloseHandle(th);
    if(req)CloseHandle(req);
    if(done)CloseHandle(done);
    th=req=done=nullptr;
    job=nullptr;hr=E_FAIL;tid.store(0);timed_out=dead=faulted=false;exit_code=0;
  }
  bool start(){
    if(th)return true;
    req=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    done=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    if(!req || !done){reset();return false;}
    // newbe's LLVM backend recurses deeply: old toggle threads used 16 MiB.
    th=CreateThread(nullptr,16u*1024u*1024u,&proc,this,0,nullptr);
    if(!th){reset();return false;}
    return true;
  }
  HRESULT wait_job(DWORD limit,DWORD slow_ms,const std::function<void(DWORD)>& slow_cb,
                   bool* abort_stop=nullptr){
    LARGE_INTEGER f{},q0{},q1{};
    QueryPerformanceFrequency(&f);QueryPerformanceCounter(&q0);
    bool slow=false;
    for(;;){
      HANDLE h[2]={done,th};
      const DWORD w=WaitForMultipleObjects(2,h,FALSE,50);
      if(w==WAIT_OBJECT_0)return hr;
      if(w==WAIT_OBJECT_0+1){
        DWORD code=0;GetExitCodeThread(th,&code);
        exit_code=code;dead=true;
        return E_FAIL;
      }
      if(w==WAIT_FAILED){exit_code=0xffffffffu;dead=true;return E_FAIL;}
      QueryPerformanceCounter(&q1);
      const DWORD elapsed=(DWORD)(f.QuadPart?((q1.QuadPart-q0.QuadPart)*1000)/f.QuadPart:0);
      if(!slow && slow_ms && elapsed>=slow_ms){slow=true;if(slow_cb)slow_cb(elapsed);}
      // After any newbe SEH/timeout the driver compiler state is suspect:
      // stop waiting on in-flight work quickly instead of paying 300 s each.
      if(abort_stop && trt_one_s::native_abort.load(std::memory_order_relaxed) && elapsed>=20000u){
        *abort_stop=true;
        timed_out=true;
        return DXGI_ERROR_UNSUPPORTED;
      }
      if(elapsed>=limit){timed_out=true;return DXGI_ERROR_UNSUPPORTED;}
    }
  }
};
// Reap the idle worker when its calling host thread exits (bounded 2 s wait;
// if the worker does not stop, leak it rather than close live handles).
struct TrtBigStackSlot {
  TrtBigStackRunner* r=nullptr;
  ~TrtBigStackSlot(){
    if(!r)return;
    if(r->th){
      SetEvent(r->req);
      if(WaitForSingleObject(r->th,2000)!=WAIT_OBJECT_0)return;
    }
    r->reset();
    delete r;
  }
};
inline TrtBigStackRunner*& trt_big_runner(){
  static thread_local TrtBigStackSlot slot;
  return slot.r;
}
inline DWORD trt_pso_worker_tid(){
  auto* r=trt_big_runner();
  return r?r->tid.load():0;
}
// Worker CPU time in ms: near wall time means spinning, near 0 means blocked.
inline unsigned long long trt_thread_cpu_ms(HANDLE th){
  if(!th)return 0;
  FILETIME c{},e{},k{},u{};
  if(!GetThreadTimes(th,&c,&e,&k,&u))return 0;
  ULARGE_INTEGER kk,uu;
  kk.LowPart=k.dwLowDateTime;kk.HighPart=k.dwHighDateTime;
  uu.LowPart=u.dwLowDateTime;uu.HighPart=u.dwHighDateTime;
  return (kk.QuadPart+uu.QuadPart)/10000ull;
}
inline DWORD trt_pso_timeout_ms(bool stub){
  static const long env=[]{
    const char* s=getenv("TRT_PSO_TIMEOUT_MS");
    return (s && *s)?strtol(s,nullptr,10):0L;
  }();
  if(env>=500)return (DWORD)(env>1800000?1800000:env);
  return stub?120000u:300000u;
}
inline HRESULT on_big_stack(const std::function<HRESULT()>& fn,
                            uint32_t tag_a=0,uint32_t tag_b=0,bool compute=false,
                            bool* timed_out=nullptr,bool stub=false,bool native_dxil=false,
                            bool* seh_fault=nullptr,bool* aborted_by_peer=nullptr){
  // Native and legacy budgets are separate: leaked newbe workers must never
  // exhaust the budget catalog/stub SM5.1 creates need to keep recovering.
  static std::atomic<unsigned> abandoned_native{0}, abandoned_other{0};
  static std::atomic<unsigned> slow_logged{0}, abort_logged{0};
  if(timed_out)*timed_out=false;
  if(seh_fault)*seh_fault=false;
  if(aborted_by_peer)*aborted_by_peer=false;
  std::atomic<unsigned>* leaked=native_dxil?&abandoned_native:&abandoned_other;
  const unsigned cap=native_dxil?32u:16u;
  if(leaked->load(std::memory_order_relaxed)>=cap){
    static std::atomic<unsigned> once_native{0}, once_other{0};
    std::atomic<unsigned>* once=native_dxil?&once_native:&once_other;
    if(once->fetch_add(1)==0)
      trt_core_log(native_dxil?"one-local: native runner cap reached":"one-local: legacy runner cap reached");
    return DXGI_ERROR_UNSUPPORTED;
  }
  for(int attempt=0;attempt<2;attempt++){
    auto*& r=trt_big_runner();
    if(!r)r=new TrtBigStackRunner();
    if(!r->start()){
      delete r;r=nullptr;
      return E_OUTOFMEMORY;
    }
    r->timed_out=false;r->dead=false;
    r->job=fn;
    SetEvent(r->req);
    auto slow=[&](DWORD ms){
      if(slow_logged.fetch_add(1)>=16)return;
      char msg[192];
      if(compute)
        snprintf(msg,sizeof(msg),"one-local: pso create slow ms=%lu cs=%08x tid=%lu wtid=%lu",
                 (unsigned long)ms,(unsigned)tag_a,(unsigned long)GetCurrentThreadId(),(unsigned long)r->tid.load());
      else
        snprintf(msg,sizeof(msg),"one-local: pso create slow ms=%lu vs=%08x ps=%08x tid=%lu wtid=%lu",
                 (unsigned long)ms,(unsigned)tag_a,(unsigned)tag_b,(unsigned long)GetCurrentThreadId(),(unsigned long)r->tid.load());
      trt_core_log(msg);
    };
    const DWORD limit=trt_pso_timeout_ms(stub);
    bool abort_stop=false;
    const HRESULT hr=r->wait_job(limit,10000,slow,&abort_stop);
    if(r->faulted){
      char msg[208];
      if(compute)
        snprintf(msg,sizeof(msg),"one-local: pso worker SEH fault cs=%08x tid=%lu wtid=%lu",
                 (unsigned)tag_a,(unsigned long)GetCurrentThreadId(),(unsigned long)r->tid.load());
      else
        snprintf(msg,sizeof(msg),"one-local: pso worker SEH fault vs=%08x ps=%08x tid=%lu wtid=%lu",
                 (unsigned)tag_a,(unsigned)tag_b,(unsigned long)GetCurrentThreadId(),(unsigned long)r->tid.load());
      trt_core_log(msg);
      if(seh_fault)*seh_fault=true;
      if(native_dxil && !trt_one_s::native_abort.exchange(true))
        trt_core_log("one-local: native compile abort -> rest of boot uses catalog");
      // Wake gate waiters immediately: they must route to catalog now.
      trt_one_s::native_compile_gate().wake_all();
      if(r->th)WaitForSingleObject(r->th,2000);
      r->reset();delete r;r=nullptr;
      return E_FAIL;
    }
    if(r->dead){
      char msg[160];
      snprintf(msg,sizeof(msg),"one-local: pso worker died exit=%08lx tid=%lu attempt=%d",
               (unsigned long)r->exit_code,(unsigned long)r->tid.load(),attempt+1);
      trt_core_log(msg);
      if(native_dxil && trt_one_s::native_abort.load(std::memory_order_relaxed) && aborted_by_peer)
        *aborted_by_peer=true;
      r->reset();delete r;r=nullptr;
      if(attempt==0)continue;
      return E_FAIL;
    }
    if(r->timed_out){
      const unsigned n=leaked->fetch_add(1)+1;
      const unsigned long long cpu=trt_thread_cpu_ms(r->th);
      if(abort_stop){
        if(aborted_by_peer)*aborted_by_peer=true;
        if(abort_logged.fetch_add(1)<16){
          char msg[224];
          if(compute)
            snprintf(msg,sizeof(msg),"one-local: pso create abort-stop limit=%lu cs=%08x tid=%lu wtid=%lu leaked=%u",
                     (unsigned long)limit,(unsigned)tag_a,(unsigned long)GetCurrentThreadId(),(unsigned long)r->tid.load(),n);
          else
            snprintf(msg,sizeof(msg),"one-local: pso create abort-stop limit=%lu vs=%08x ps=%08x tid=%lu wtid=%lu leaked=%u",
                     (unsigned long)limit,(unsigned)tag_a,(unsigned)tag_b,(unsigned long)GetCurrentThreadId(),(unsigned long)r->tid.load(),n);
          trt_core_log(msg);
        }
      } else {
        char msg[256];
        if(compute)
          snprintf(msg,sizeof(msg),"one-local: pso create timeout ms=%lu cs=%08x tid=%lu wtid=%lu cpu_ms=%llu abandoned=%u",
                   (unsigned long)limit,(unsigned)tag_a,(unsigned long)GetCurrentThreadId(),(unsigned long)r->tid.load(),cpu,n);
        else
          snprintf(msg,sizeof(msg),"one-local: pso create timeout ms=%lu vs=%08x ps=%08x tid=%lu wtid=%lu cpu_ms=%llu abandoned=%u",
                   (unsigned long)limit,(unsigned)tag_a,(unsigned)tag_b,(unsigned long)GetCurrentThreadId(),(unsigned long)r->tid.load(),cpu,n);
        trt_core_log(msg);

        if(native_dxil && !trt_one_s::native_abort.exchange(true)){
          trt_core_log("one-local: native compile timeout -> rest of boot uses catalog");
          trt_one_s::native_compile_gate().wake_all();
        }
      }
      // Abandon: worker is stuck inside the driver and its handles must stay
      // open; never reuse it. Start fresh next call (bounded by the per-kind cap).
      r=nullptr;
      if(timed_out)*timed_out=true;
      return DXGI_ERROR_UNSUPPORTED;
    }
    if(FAILED(hr) && native_dxil && trt_one_s::native_abort.load(std::memory_order_relaxed) && aborted_by_peer)
      *aborted_by_peer=true;
    return hr;
  }
  return E_FAIL;
}
// newbe.DLL (LLVM SM6.6 backend) recurses deeply and can overflow the small
// guest worker stacks; run native-toggle creates on a dedicated 16 MiB-stack
// thread and join before returning.
struct TrtToggleCtx {
  ID3D12Device9* dev; bool compute; const void* desc; REFIID riid; void** out; HRESULT hr;
};
static DWORD WINAPI trt_toggle_thread_proc(LPVOID arg) {
  auto* c = static_cast<TrtToggleCtx*>(arg);
  if (c->compute)
    c->hr = c->dev->CreateComputePipelineState(
        static_cast<const D3D12_COMPUTE_PIPELINE_STATE_DESC*>(c->desc), c->riid, c->out);
  else
    c->hr = c->dev->CreateGraphicsPipelineState(
        static_cast<const D3D12_GRAPHICS_PIPELINE_STATE_DESC*>(c->desc), c->riid, c->out);
  return 0;
}
inline HRESULT trt_toggle_create(bool compute, ID3D12Device9* dev, const void* desc,
                                 REFIID riid, void** out) {
  TrtToggleCtx c{dev, compute, desc, riid, out, E_FAIL};
  HANDLE h = CreateThread(nullptr, (SIZE_T)16 << 20, &trt_toggle_thread_proc, &c, 0, nullptr);
  if (!h) {
    if (compute)
      return dev->CreateComputePipelineState(
          static_cast<const D3D12_COMPUTE_PIPELINE_STATE_DESC*>(desc), riid, out);
    return dev->CreateGraphicsPipelineState(
        static_cast<const D3D12_GRAPHICS_PIPELINE_STATE_DESC*>(desc), riid, out);
  }
  WaitForSingleObject(h, INFINITE);
  CloseHandle(h);
  return c.hr;
}
inline void one_shader_result(const char* stage,const D3D12_SHADER_BYTECODE& code,HRESULT hr) {
  if(!(trt_log_mask & TRT_LOG_SHADER))return;
  if(!trt_one_s::local_gpu.load() || !code.BytecodeLength)return;
  static std::atomic<unsigned> good{},bad{};
  if((FAILED(hr)?bad:good).fetch_add(1)>=24)return;
  const auto sm=trt_one_s::shader_model(code.pShaderBytecode,code.BytecodeLength);
  uint32_t ref=0;
  if(code.BytecodeLength>=8) std::memcpy(&ref,static_cast<const unsigned char*>(code.pShaderBytecode)+4,4);
  char msg[192];
  snprintf(msg,sizeof(msg),"one-local: stage=%s model=%02x bytes=%llu ref=%08x pipeline_hr=%08lx",
           stage,sm,(unsigned long long)code.BytecodeLength,(unsigned)ref,(unsigned long)hr);
  trt_core_log(msg);
}
// Diagnostic for the One S test package. The native driver performs every
// query. Log the unmodified result first. Only the opt-in, pre-tested
// translator can offer its limited input model to this specific guest.
namespace {
inline void trace12_feature(D3D12_FEATURE feature, UINT bytes, void* data,
                            UINT before, HRESULT hr, UINT adapter) {
  if(adapter==0xd000 && trt_one_s::local_gpu.load()){
    auto& g=trt_one_s::gpu;
    ++g.features;
    if(FAILED(hr))g.fail_feature(static_cast<uint32_t>(feature),hr);
    if(data && SUCCEEDED(hr)){
      switch(feature){
        case D3D12_FEATURE_FEATURE_LEVELS:
          if(bytes==sizeof(D3D12_FEATURE_DATA_FEATURE_LEVELS))
            g.feature_level=static_cast<D3D12_FEATURE_DATA_FEATURE_LEVELS*>(data)->MaxSupportedFeatureLevel;
          break;
        case D3D12_FEATURE_SHADER_MODEL:
          if(bytes==sizeof(D3D12_FEATURE_DATA_SHADER_MODEL)){
            g.shader_request=before;
            g.shader_model=static_cast<D3D12_FEATURE_DATA_SHADER_MODEL*>(data)->HighestShaderModel;
          }
          break;
        case D3D12_FEATURE_ROOT_SIGNATURE:
          if(bytes==sizeof(D3D12_FEATURE_DATA_ROOT_SIGNATURE))
            g.root_version=static_cast<D3D12_FEATURE_DATA_ROOT_SIGNATURE*>(data)->HighestVersion;
          break;
        case D3D12_FEATURE_D3D12_OPTIONS:
          if(bytes==sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS)){
            auto* d=static_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS*>(data);
            g.binding_tier=d->ResourceBindingTier;
            g.heap_tier=d->ResourceHeapTier;
          }
          break;
        case D3D12_FEATURE_D3D12_OPTIONS1:
          if(bytes==sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS1)){
            auto* d=static_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS1*>(data);
            g.wave=d->WaveOps;
            g.int64_ops=d->Int64ShaderOps;
          }
          break;
        case D3D12_FEATURE_D3D12_OPTIONS4:
          if(bytes==sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS4))
            g.native16=static_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS4*>(data)->Native16BitShaderOpsSupported;
          break;
        default:break;
      }
    }
  }
  static std::atomic<unsigned> n{0};
  if (n.fetch_add(1,std::memory_order_relaxed)>=180) return;
  char cap[192]{}, msg[296]{};
  // The selected D3D12 option structures are arrays of public, scalar fields.
  // Never log memory addresses or arbitrary feature data.
  if (data && SUCCEEDED(hr) && bytes<=60 && bytes%4==0) {
    switch ((UINT)feature) {
      case 0: case 6: case 7: case 8: case 12: case 19: case 21: case 22:
      case 23: case 27: case 30: case 32: case 36: case 37: case 39: case 40:
      case 41: case 42: case 43: case 44: {
        size_t pos=0;
        for (unsigned i=0;i<bytes && pos+12<sizeof(cap);i+=4) {
          UINT value=0;
          memcpy(&value,static_cast<const unsigned char*>(data)+i,4);
          pos+=snprintf(cap+pos,sizeof(cap)-pos," %u",value);
        }
        snprintf(msg,sizeof(msg),"gpu-test: caps %04x %u %u%s",adapter,feature,bytes,cap);
        trt_core_log(msg);
        cap[0]=0;
      } break;
      default:break;
    }
  }
  if (data && SUCCEEDED(hr)) {
    switch (feature) {
    case D3D12_FEATURE_FEATURE_LEVELS:
      if (bytes==sizeof(D3D12_FEATURE_DATA_FEATURE_LEVELS)) {
        auto d=static_cast<D3D12_FEATURE_DATA_FEATURE_LEVELS*>(data);
        snprintf(cap,sizeof(cap),"maxLevel=0x%x",d->MaxSupportedFeatureLevel);
      }
      break;
    case D3D12_FEATURE_D3D12_OPTIONS:
      if (bytes==sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS)) {
        auto d=static_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS*>(data);
        snprintf(cap,sizeof(cap),"binding=%u heaps=%u tiled=%u ROV=%d double=%d logic=%d",
             d->ResourceBindingTier,d->ResourceHeapTier,d->TiledResourcesTier,
             d->ROVsSupported,d->DoublePrecisionFloatShaderOps,d->OutputMergerLogicOp);
      }
      break;
    case D3D12_FEATURE_D3D12_OPTIONS1:
      if (bytes==sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS1)) {
        auto d=static_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS1*>(data);
        snprintf(cap,sizeof(cap),"waveops=%d lanes=%u-%u int64=%d",d->WaveOps,
              d->WaveLaneCountMin,d->WaveLaneCountMax,d->Int64ShaderOps);
      }
      break;
    case D3D12_FEATURE_D3D12_OPTIONS4:
      if (bytes==sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS4))
        snprintf(cap,sizeof(cap),"native16=%d",static_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS4*>(data)->Native16BitShaderOpsSupported);
      break;
    case D3D12_FEATURE_ARCHITECTURE:
      if (bytes==sizeof(D3D12_FEATURE_DATA_ARCHITECTURE))
        snprintf(cap,sizeof(cap),"UMA=%d",static_cast<D3D12_FEATURE_DATA_ARCHITECTURE*>(data)->UMA);
      break;
    case D3D12_FEATURE_ARCHITECTURE1:
      if (bytes==sizeof(D3D12_FEATURE_DATA_ARCHITECTURE1))
        snprintf(cap,sizeof(cap),"UMA=%d",static_cast<D3D12_FEATURE_DATA_ARCHITECTURE1*>(data)->UMA);
      break;
    case D3D12_FEATURE_SHADER_MODEL: case D3D12_FEATURE_ROOT_SIGNATURE:
      if (bytes==4) {
        UINT after=0;
        memcpy(&after,data,4);
        snprintf(cap,sizeof(cap),"%s request=0x%x actual=0x%x",
                feature==D3D12_FEATURE_SHADER_MODEL?"shader":"root",before,after);
      }
      break;
    case D3D12_FEATURE_FORMAT_SUPPORT:
      if (bytes==sizeof(D3D12_FEATURE_DATA_FORMAT_SUPPORT)) {
        auto d=static_cast<D3D12_FEATURE_DATA_FORMAT_SUPPORT*>(data);
        snprintf(cap,sizeof(cap),"format=%u flags=%x/%x",d->Format,d->Support1,d->Support2);
      }
      break;
    default:break;
    }
  }
  snprintf(msg,sizeof(msg),"gpu-test: device=%04x feature=%u bytes=%u hr=0x%08lx %s",
        adapter,feature,bytes,(unsigned long)hr,cap);
  trt_core_log(msg);
}

template<class Desc>
inline void trace_committed_ok(const char* api,const Desc* d,HRESULT hr) {
  if(!d || FAILED(hr))return;
  char msg[200];
  if(d->Dimension==D3D12_RESOURCE_DIMENSION_BUFFER){
    if(d->Width<(16ull<<20))return;
    snprintf(msg,sizeof(msg),"gpu-test: %s ok dim=1 bytes=%llu",api,(unsigned long long)d->Width);
  }else{
    if(d->Width<2048 || d->Height<1024)return;
    snprintf(msg,sizeof(msg),"gpu-test: %s ok dim=%u width=%llu height=%u mips=%u array=%u fmt=%u",
        api,(unsigned)d->Dimension,(unsigned long long)d->Width,(unsigned)d->Height,
        (unsigned)d->MipLevels,(unsigned)d->DepthOrArraySize,(unsigned)d->Format);
  }
  trt_core_log(msg);
}

inline void trace12_heap(const char* api,const D3D12_HEAP_DESC* desc,void** out,HRESULT hr) {
  static std::atomic<unsigned> calls{0};
  const auto id=++calls;
  if (!desc || (id>96 && SUCCEEDED(hr)) || id>256) return;
  unsigned long long used=0,limit=0;
#if defined(TIRAMISU_UWP_HOST)
  try {
    using winrt::Windows::System::MemoryManager;
    used=MemoryManager::AppMemoryUsage()>>20;
    limit=MemoryManager::AppMemoryUsageLimit()>>20;
  } catch (...) {}
#endif
  char msg[246];
  snprintf(msg,sizeof(msg),"gpu-test: %s #%u bytes=%llu type=%u page=%u pool=%u align=%llu flags=%x out=%d hr=%08lx usage=%llu/%llu MiB",
      api,id,desc->SizeInBytes,desc->Properties.Type,desc->Properties.CPUPageProperty,desc->Properties.MemoryPoolPreference,
      desc->Alignment,(unsigned)desc->Flags,out?1:0,(unsigned long)hr,used,limit);
  trt_core_log(msg);
}

// Used only with an actual ID3D12Device9. The factory returns a reference
// which this object owns until the last guest reference has been released.
class OneSDiagnosticDevice final : public ID3D12Device9 {
  ID3D12Device9* const native_;
  const UINT adapter_;
  const bool defer_;
  const bool translate_;
  const bool portable_;
  const bool indexed_;
  bool device_sm66_=false;
  trt_one_s::objects::PipelineStore receipts_;
  trt_one_s::objects::MinimumPairs minimum_;
  // Bound transient driver allocation during parallel guest PSO warmup.
  // Serialize native compilation of translated CS and all other native PSO
  // creates so four workers never hold peak driver scratch at once.
  std::mutex translated_cs_;
  inline static std::mutex pso_create_;
  inline static std::shared_mutex pso_sm_mu_;
  using Metric=trt_one_s::GpuStats;
  // Most operations are sampled only during startup. High-volume allocator
  // and command-list creation use checkpoints, not per-frame tracing.
  std::atomic<unsigned> counts_[22]{};
  struct Check {
    OneSDiagnosticDevice* owner;
    Metric::Api api;
    unsigned index{};
    Check(OneSDiagnosticDevice* d,Metric::Api kind):owner(d),api(kind) {
      if(!d->translate_ || trt_one_s::gpu.removed_hr){owner=nullptr;return;}
      auto& counter=d->counts_[kind];
      const auto n=counter.load(std::memory_order_relaxed);
      const bool batch=kind==Metric::allocator || kind==Metric::create_list;
      if(n>=(batch?4096u:64u)){owner=nullptr;return;}
      index=counter.fetch_add(1,std::memory_order_relaxed)+1;
      if(batch && index>4 && (index%128)){owner=nullptr;return;}
      check(1);
    }
    void check(unsigned edge) {
      if(!owner)return;
      const HRESULT hr=owner->native_->GetDeviceRemovedReason();
      auto& g=trt_one_s::gpu;
      g.health(api,edge,index,hr);
      if(FAILED(hr)){
        char msg[180];
        snprintf(msg,sizeof(msg),"one-local: device loss api=%u edge=%u ordinal=%u hr=%08lx last_ok=%u",
          unsigned(api),edge,index,(unsigned long)hr,g.healthy_api.load());
        trt_core_log(msg);owner=nullptr;
      }
    }
    ~Check(){check(2);}
  };
  template<class Desc>
  void fix_buffer(D3D12_HEAP_TYPE type,const Desc* desc,D3D12_RESOURCE_STATES& state,
                  D3D12_HEAP_FLAGS* flags=nullptr) {
    if(!translate_ || !desc)return;
    if(trt_one_s::fix_transfer_state(type,desc->Dimension,state)){
      if(type==D3D12_HEAP_TYPE_READBACK)++trt_one_s::gpu.state_readback;
      else ++trt_one_s::gpu.state_upload;
    }
    if(flags && trt_one_s::safe_transfer_flags(type,desc->Dimension,*flags))++trt_one_s::gpu.zeroed;
  }
  OneSStaging staging_;
  std::atomic<ULONG> refs_{1};
  void note(trt_one_s::GpuStats::Api api,HRESULT hr) const {
    if(adapter_==0xd000 && trt_one_s::local_gpu.load())
      trt_one_s::gpu.result(api,static_cast<uint32_t>(hr));
  }
  bool local() const { return adapter_==0xd000 && trt_one_s::local_gpu.load(); }
  void heap_result(const D3D12_HEAP_DESC* desc,HRESULT hr,bool deferred,bool mapped=false) const {
    if(!local())return;
    auto& g=trt_one_s::gpu;
    if(desc)g.last_heap_mib=static_cast<uint32_t>(desc->SizeInBytes>>20);
    if(SUCCEEDED(hr)){
      if(deferred)++g.deferred_heaps;
      if(mapped)++g.mapped_heaps;
    }else g.heap_error=hr;
    note(trt_one_s::GpuStats::heap,hr);
  }
 public:
  OneSDiagnosticDevice(ID3D12Device9* device,UINT adapter,bool defer=false,bool portable=true,bool useIndex=true)
     :native_(device),adapter_(adapter),defer_(defer),
      translate_(trt_one_s::gpu.translator_ready(trt_one_s::has_local_translation,
        trt_one_s::local_gpu.load() && !trt_one_s::cpu_render.load() && !trt_one_s::warp.load(),
        adapter==0xd000)),portable_(translate_ && portable),indexed_(portable_ && useIndex && !trt_sm51_no_index) {
    device_sm66_ = trt_dev_sm_read(native_) == 0x66;
    trt_one_s::dxil_device_sm66.store(device_sm66_, std::memory_order_release);
    if(translate_){
      {
        char smm[176];
        snprintf(smm,sizeof(smm),"one-local: device sm=%02x native_mode=%d cap_ok=%d p1=%d p2=%d",
                 trt_dev_sm_read(native_),trt_one_s::dxil_native_effective(),
                 trt_one_s::dxil_cap_ok?1:0,trt_one_s::dxil_cap_p1_hits,trt_one_s::dxil_cap_p2_hits);
        trt_core_log(smm);
      }
      trt_one_s::gpu.translator=1;
      if(portable_){
        trt_core_log("one-local: device checks and fixed transfer states");
        if(indexed_){
          trt_one_s::gpu.cache_index=1;
          trt_core_log("one-local: indexed library, native PSO creation");
          trt_core_log("one-local: portable individual pipeline receipts");
        }
      }
      trt_core_log("one-local: limited SM6.6 input translator / D3D12 SM5.1 output");
    }
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override {
    if(!out)return E_POINTER;
    if(id==__uuidof(IUnknown) || id==__uuidof(ID3D12Object) ||
       id==__uuidof(ID3D12Device) || id==__uuidof(ID3D12Device1) ||
       id==__uuidof(ID3D12Device2) || id==__uuidof(ID3D12Device3) ||
       id==__uuidof(ID3D12Device4) || id==__uuidof(ID3D12Device5) ||
       id==__uuidof(ID3D12Device6) || id==__uuidof(ID3D12Device7) ||
       id==__uuidof(ID3D12Device8) || id==__uuidof(ID3D12Device9)) {
      AddRef();
      *out=static_cast<ID3D12Device9*>(this);
      return S_OK;
    }
    HRESULT hr=native_->QueryInterface(id,out);
    char msg[120];
    snprintf(msg,sizeof(msg),"gpu-test: device QI %08lx hr=0x%08lx",id.Data1,(unsigned long)hr);
    trt_core_log(msg);
    return hr;
  }
  ULONG STDMETHODCALLTYPE AddRef() override {return ++refs_;}
  ULONG STDMETHODCALLTYPE Release() override {
    ULONG count=--refs_;
    if (!count) {minimum_.clear();receipts_.clear();native_->Release(); delete this;}
    return count;
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, UINT *pDataSize, void *pData) override {
    const HRESULT hr=native_->GetPrivateData(guid,pDataSize,pData);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: GetPrivateData hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, UINT DataSize, const void *pData) override {
    const HRESULT hr=native_->SetPrivateData(guid,DataSize,pData);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: SetPrivateData hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID guid, const IUnknown *pData) override {
    const HRESULT hr=native_->SetPrivateDataInterface(guid,pData);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: SetPrivateDataInterface hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE SetName(LPCWSTR Name) override {
    const HRESULT hr=native_->SetName(Name);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: SetName hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  UINT STDMETHODCALLTYPE GetNodeCount() override {
    return native_->GetNodeCount();
  }
  HRESULT STDMETHODCALLTYPE CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC *pDesc, REFIID riid, void **ppCommandQueue) override {
    Check observe(this,Metric::queue);
    HRESULT hr=native_->CreateCommandQueue(pDesc,riid,ppCommandQueue);
    if(indexed_ && hr==S_OK && ppCommandQueue && *ppCommandQueue)
      hr=trt_one_s::objects::Queue::wrap(this,riid,ppCommandQueue);
    if (true) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateCommandQueue hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    note(trt_one_s::GpuStats::queue,hr);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE type, REFIID riid, void **ppCommandAllocator) override {
    Check observe(this,Metric::allocator);
    const HRESULT hr=native_->CreateCommandAllocator(type,riid,ppCommandAllocator);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateCommandAllocator hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    note(trt_one_s::GpuStats::allocator,hr);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC *pDesc, REFIID riid, void **ppPipelineState) override {
    Check observe(this,Metric::graphics_pso);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC local{};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC fallback_local{};
    const auto supplied=pDesc?pDesc->CachedPSO:D3D12_CACHED_PIPELINE_STATE{};
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC* const orig_desc=pDesc;
    bool gfx_changed=false, gfx_stub=false, gfx_timeout=false;
    bool gfx_abort_skip=false, gfx_seh=false, gfx_peer_abort=false;
    uint32_t gfx_vs=0, gfx_ps=0;
    uint64_t gfx_vs_in=0, gfx_ps_in=0;
    if(pDesc){
      gfx_vs_in=pDesc->VS.BytecodeLength; gfx_ps_in=pDesc->PS.BytecodeLength;
      if(gfx_vs_in>=8 && pDesc->VS.pShaderBytecode) std::memcpy(&gfx_vs,static_cast<const unsigned char*>(pDesc->VS.pShaderBytecode)+4,4);
      if(gfx_ps_in>=8 && pDesc->PS.pShaderBytecode) std::memcpy(&gfx_ps,static_cast<const unsigned char*>(pDesc->PS.pShaderBytecode)+4,4);
    }
    LARGE_INTEGER gfx_t0{},gfx_f{};
    QueryPerformanceCounter(&gfx_t0);QueryPerformanceFrequency(&gfx_f);
    auto elapsed_ms=[&]()->unsigned long long{
      LARGE_INTEGER q;QueryPerformanceCounter(&q);
      return (unsigned long long)(gfx_f.QuadPart?((q.QuadPart-gfx_t0.QuadPart)*1000)/gfx_f.QuadPart:0);
    };
    const int native_mode=trt_one_s::dxil_native_effective();
    const bool device_lost_before=trt_one_s::gpu.removed_hr.load(std::memory_order_relaxed)!=0;
    auto desc_ctx=[&](const char* why,unsigned long long ms){
      trt_one_s::PsoDescLog c;
      c.vs=gfx_vs;c.ps=gfx_ps;c.tid=(unsigned)GetCurrentThreadId();
      c.wtid=(unsigned)trt_pso_worker_tid();
      c.ms=ms;c.local=this->local()?1:0;c.indexed=indexed_?1:0;
      c.parallel=trt_sm51_parallel_pso?1:0;c.why=why;
      return c;
    };
    if(pDesc && this->local()){
      bool changed=false;
      const auto status=trt_one_s::OneSPipelines::convert(*pDesc,local,changed);
      // Hybrid mode 1 returns S_OK with the original DXIL for catalog misses
      // that may go native; a failed convert is always a hard block.
      if(FAILED(status) && translate_){
        if(orig_desc)trt_one_s::pso_desc_fail(*orig_desc,desc_ctx("blocked",elapsed_ms()));
        note(trt_one_s::GpuStats::graphics_pso,status);
        return trt_one_s::OneSPipelines::blocked(status,ppPipelineState);
      }
      if(changed){
        pDesc=&local;
        gfx_changed=true;
        gfx_stub=local.VS.pShaderBytecode==trt_one_s::stub_vs || local.PS.pShaderBytecode==trt_one_s::stub_ps;
        ++trt_one_s::gpu.graphics_hits;
        if (trt_log_mask & TRT_LOG_SHADER) {
          static std::atomic<unsigned> gfx_log_n{0};
          const unsigned ln=gfx_log_n.fetch_add(1)+1;
          if(ln<=256 || (ln%256)==0){
            char gm[256];
            snprintf(gm,sizeof(gm),"one-local: gfx begin vs=%08x %llu->%llu ps=%08x %llu->%llu",
              (unsigned)gfx_vs,(unsigned long long)gfx_vs_in,(unsigned long long)local.VS.BytecodeLength,
              (unsigned)gfx_ps,(unsigned long long)gfx_ps_in,(unsigned long long)local.PS.BytecodeLength);
            trt_core_log(gm);
            trt_core_log("one-local: SM5.1 graphics exact match");
          }
          if(orig_desc)trt_one_s::pso_desc_once(*orig_desc,desc_ctx("begin",0));
        }
      }
    }
    bool gfx_native=false;
    if(pDesc && native_mode>=1){
      auto high=[&](const D3D12_SHADER_BYTECODE& c){
        return c.pShaderBytecode && c.BytecodeLength>=8 &&
            trt_one_s::shader_model(c.pShaderBytecode,c.BytecodeLength)>0x51;
      };
      gfx_native=high(pDesc->VS)||high(pDesc->PS)||high(pDesc->GS)||high(pDesc->HS)||high(pDesc->DS);
    }
    if(indexed_ && pDesc && (supplied.pCachedBlob || supplied.CachedBlobSizeInBytes)){
      if(pDesc!=&local)local=*pDesc;
      local.CachedPSO={};
      pDesc=&local;
    }
    trt_one_s::PsoCache* const pso_cache=indexed_ ? trt_one_s::PsoCache::get(native_) : nullptr;
    auto create=[&](){
      bool need_native=false;
      if(pDesc && native_mode==1 && !trt_one_s::dxil_device_sm66.load()){
        auto chk=[&](const D3D12_SHADER_BYTECODE& c){
          if(c.BytecodeLength && trt_one_s::shader_model(c.pShaderBytecode,c.BytecodeLength)>0x51) need_native=true;
        };
        chk(pDesc->VS);chk(pDesc->PS);chk(pDesc->GS);chk(pDesc->HS);chk(pDesc->DS);
      }
      auto uncached=[&](const D3D12_GRAPHICS_PIPELINE_STATE_DESC* d)->HRESULT {
        if(gfx_timeout)return DXGI_ERROR_UNSUPPORTED;
        struct Call {
          D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;
          std::vector<unsigned char> cached;
          GUID iid{}; void* out=nullptr;
        };
        std::shared_ptr<Call> c;
        try{
          c=std::make_shared<Call>();
          c->desc=*d; c->iid=riid;
          if(c->desc.CachedPSO.pCachedBlob && c->desc.CachedPSO.CachedBlobSizeInBytes){
            auto* p=static_cast<const unsigned char*>(c->desc.CachedPSO.pCachedBlob);
            c->cached.assign(p,p+c->desc.CachedPSO.CachedBlobSizeInBytes);
            c->desc.CachedPSO.pCachedBlob=c->cached.data();
          }
        }catch(...){ return E_OUTOFMEMORY; }
        const std::function<HRESULT()> job=[c,dev=native_]{
          c->out=nullptr;
          return dev->CreateGraphicsPipelineState(&c->desc,c->iid,&c->out);
        };
        auto exec=[&]()->HRESULT {
          bool dx_high=false;
          auto chk=[&](const D3D12_SHADER_BYTECODE& s){
            if(s.pShaderBytecode && s.BytecodeLength>=8 &&
               trt_one_s::shader_model(s.pShaderBytecode,s.BytecodeLength)>0x51)dx_high=true;
          };
          chk(d->VS);chk(d->PS);chk(d->GS);chk(d->HS);chk(d->DS);
          if(dx_high && trt_one_s::native_abort.load(std::memory_order_relaxed)){
            gfx_abort_skip=true;
            return DXGI_ERROR_UNSUPPORTED;
          }
          trt_one_s::NativeCompileHold gate(dx_high);
          if(dx_high && (!gate.held || trt_one_s::native_abort.load(std::memory_order_relaxed))){
            gfx_abort_skip=true;
            return DXGI_ERROR_UNSUPPORTED;
          }
          bool to=false, seh=false, peer=false;
          const HRESULT r=on_big_stack(job,gfx_vs,gfx_ps,false,&to,gfx_stub,dx_high,&seh,&peer);
          if(seh)gfx_seh=true;
          if(peer)gfx_peer_abort=true;
          if(to)gfx_timeout=true;
          if(!to && ppPipelineState)*ppPipelineState=c->out;
          return r;
        };
        if(trt_sm51_parallel_pso)return exec();
        std::lock_guard<std::mutex> pso_lock(pso_create_);
        return exec();
      };
      if(need_native){
        std::unique_lock<std::shared_mutex> lk(pso_sm_mu_);
        const uint32_t before=trt_dev_sm_read(native_);
        const bool ok=(before==0x51 || before==0x66);
        LARGE_INTEGER q0,q1,f; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&q0);
        if(ok) trt_dev_sm_write(native_,0x66);
        const HRESULT r=trt_one_s::pso_cached_create(ok?0x66u:before,pDesc,native_,riid,ppPipelineState,pso_cache,
          [&](const D3D12_GRAPHICS_PIPELINE_STATE_DESC* d){
            return trt_toggle_create(false,native_,d,riid,ppPipelineState);
          });
        QueryPerformanceCounter(&q1);
        if(ok) trt_dev_sm_write(native_,before);
        static std::atomic<unsigned> tl{};
        if((trt_log_mask & TRT_LOG_SHADER) && tl.fetch_add(1)<16){
          char tm[176];
          snprintf(tm,sizeof(tm),"one-local: native gfx toggle sm=%08x hr=%08lx ms=%llu vs=%08x ps=%08x",
                   before,(unsigned long)r,
                   (unsigned long long)(f.QuadPart?((q1.QuadPart-q0.QuadPart)*1000)/f.QuadPart:0),
                   (unsigned)gfx_vs,(unsigned)gfx_ps);
          trt_core_log(tm);
        }
        return r;
      }
      std::shared_lock<std::shared_mutex> lk(pso_sm_mu_);
      return trt_one_s::pso_cached_create(trt_dev_sm_read(native_),pDesc,native_,riid,ppPipelineState,pso_cache,uncached);
    };
    HRESULT hr=indexed_?receipts_.create(this,pDesc,supplied,riid,ppPipelineState,create):create();
    if(FAILED(hr) && ppPipelineState)*ppPipelineState=nullptr;
    if(FAILED(hr) && native_mode>=1 && gfx_native && orig_desc && !device_lost_before){
      const HRESULT removed=native_->GetDeviceRemovedReason();
      const bool peer=gfx_abort_skip||gfx_peer_abort;
      const char* why=peer?"abort":(gfx_timeout?"timeout":(FAILED(removed)?"device-lost":(gfx_seh?"seh":"fail")));
      auto persist=[&](const D3D12_SHADER_BYTECODE& c){
        if(!c.pShaderBytecode || c.BytecodeLength<8)return;
        if(trt_one_s::shader_model(c.pShaderBytecode,c.BytecodeLength)<=0x51)return;
        uint32_t t=0; std::memcpy(&t,static_cast<const unsigned char*>(c.pShaderBytecode)+4,4);
        trt_one_s::native_blacklist_persist(t,why);
      };
      // A peer abort/SEH must not blacklist this PSO's tags: only the owner of
      // the fault (or a genuine timeout/failure with no abort) is persisted.
      if(!peer && orig_desc){
        persist(orig_desc->VS);persist(orig_desc->PS);persist(orig_desc->GS);persist(orig_desc->HS);persist(orig_desc->DS);
      }
      unsigned fail_sm=0;
      if(orig_desc){
        auto m=[&](const D3D12_SHADER_BYTECODE& c){
          if(c.pShaderBytecode && c.BytecodeLength>=8)
            fail_sm=std::max<unsigned>(fail_sm,trt_one_s::shader_model(c.pShaderBytecode,c.BytecodeLength));
        };
        m(orig_desc->VS);m(orig_desc->PS);m(orig_desc->GS);m(orig_desc->HS);m(orig_desc->DS);
      }
      trt_one_s::native_log_fail(0xff,gfx_vs,fail_sm,hr,removed,why);
      if(removed==S_OK && trt_one_s::native_fallback){
        bool ch2=false;
        const HRESULT s2=trt_one_s::OneSPipelines::convert(*orig_desc,fallback_local,ch2,true);
        if(SUCCEEDED(s2) && ch2){
          if(indexed_) fallback_local.CachedPSO={};
          pDesc=&fallback_local;
          gfx_changed=true;
          gfx_native=false;  // catalog fallback is legacy SM5.1, not a native success
          gfx_stub=fallback_local.VS.pShaderBytecode==trt_one_s::stub_vs ||
                   fallback_local.PS.pShaderBytecode==trt_one_s::stub_ps;
          gfx_timeout=false;
          ++trt_one_s::gpu.graphics_hits;
          const HRESULT hr2=indexed_? receipts_.create(this,pDesc,D3D12_CACHED_PIPELINE_STATE{},riid,ppPipelineState,create):create();
          trt_one_s::native_log_fallback(SUCCEEDED(hr2),0,gfx_vs,gfx_ps,hr2,why);
          hr=hr2;
          if(FAILED(hr) && ppPipelineState)*ppPipelineState=nullptr;
        } else {
          trt_one_s::native_log_fallback(false,0,gfx_vs,gfx_ps,s2,"catalog-convert");
        }
      }
    }
    const unsigned long long gfx_ms=elapsed_ms();
    if(SUCCEEDED(hr) && ppPipelineState && *ppPipelineState)
      trt_one_s::pso_tag_register(*ppPipelineState,gfx_vs,gfx_ps);
    if(SUCCEEDED(hr) && gfx_native && (trt_log_mask & TRT_LOG_SHADER)){
      static std::atomic<unsigned> ng{};
      if(ng.fetch_add(1)<64){
        char nm[192];
        snprintf(nm,sizeof(nm),"one-local: native gfx pso ok vs=%08x ps=%08x ms=%llu",
                 (unsigned)gfx_vs,(unsigned)gfx_ps,gfx_ms);
        trt_core_log(nm);
      }
    }
    if(gfx_changed && (trt_log_mask & TRT_LOG_SHADER)){
      static std::atomic<unsigned> gfx_done_n{0};
      const unsigned gn=gfx_done_n.fetch_add(1)+1;
      if(FAILED(hr) ? gn<=128 : (gn<=256 || (gn%256)==0)){
        char gm[200];
        snprintf(gm,sizeof(gm),"one-local: gfx done hr=%08lx vs=%08x ps=%08x ms=%llu",(unsigned long)hr,(unsigned)gfx_vs,(unsigned)gfx_ps,gfx_ms);
        trt_core_log(gm);
      }
    }
    if(pDesc){
      one_shader_result("VS",pDesc->VS,hr);
      one_shader_result("PS",pDesc->PS,hr);
      one_shader_result("DS",pDesc->DS,hr);
      one_shader_result("HS",pDesc->HS,hr);
      one_shader_result("GS",pDesc->GS,hr);
    }
    if (FAILED(hr)) {
      if(orig_desc){
        if(gfx_timeout)trt_one_s::pso_desc_fail(*orig_desc,desc_ctx("timeout",gfx_ms),true);
        else trt_one_s::pso_desc_fail(*orig_desc,desc_ctx("fail",gfx_ms));
      }
      char m[128];snprintf(m,sizeof(m),"gpu-test: CreateGraphicsPipelineState hr=0x%08lx",(unsigned long)hr);trt_core_log(m);
    }
    note(trt_one_s::GpuStats::graphics_pso,hr);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC *pDesc, REFIID riid, void **ppPipelineState) override {
    Check observe(this,Metric::compute_pso);
    D3D12_COMPUTE_PIPELINE_STATE_DESC local{};
    D3D12_COMPUTE_PIPELINE_STATE_DESC fallback_local{};
    if(pDesc && !trt_one_s::skip_cs_refs.empty() && pDesc->CS.BytecodeLength>=8 && pDesc->CS.pShaderBytecode){
      uint32_t sk=0; std::memcpy(&sk,static_cast<const unsigned char*>(pDesc->CS.pShaderBytecode)+4,4);
      char sb[16]; snprintf(sb,sizeof(sb),"%08x",(unsigned)sk);
      if(strstr(trt_one_s::skip_cs_refs.c_str(),sb)){
        // Diagnostic: run a no-op stub CS instead of the suspect shader.
        local=*pDesc;
        local.CS.pShaderBytecode=trt_one_s::stub_cs;
        local.CS.BytecodeLength=sizeof(trt_one_s::stub_cs);
        local.CachedPSO={};
        pDesc=&local;
        static std::atomic<unsigned> sl{};
        if(sl.fetch_add(1)<16){char m[128];snprintf(m,sizeof(m),"one-local: skip_cs ref=%08x -> stub",(unsigned)sk);trt_core_log(m);}
      }
    }
    uint32_t source_tag=0;
    size_t source_size=0;
    uint32_t cs_tag=0;
    if(pDesc && pDesc->CS.BytecodeLength>=8 && pDesc->CS.pShaderBytecode)
      std::memcpy(&cs_tag,static_cast<const unsigned char*>(pDesc->CS.pShaderBytecode)+4,4);
    bool forced_native=false;
    if(pDesc && pDesc->CS.BytecodeLength>=8 && pDesc->CS.pShaderBytecode && !trt_one_s::native_refs.empty()){
      char nb[16]; snprintf(nb,sizeof(nb),"%08x",(unsigned)cs_tag);
      forced_native=strstr(trt_one_s::native_refs.c_str(),nb)!=nullptr;
    }
    const auto supplied=pDesc?pDesc->CachedPSO:D3D12_CACHED_PIPELINE_STATE{};
    const int native_mode=trt_one_s::dxil_native_effective();
    const bool device_lost_before=trt_one_s::gpu.removed_hr.load(std::memory_order_relaxed)!=0;
    const D3D12_COMPUTE_PIPELINE_STATE_DESC* const pre_convert=pDesc;
    if(pDesc && this->local()){
      bool changed=false;
      const auto status=trt_one_s::OneSPipelines::convert(*pDesc,local,changed);
      if(FAILED(status) && translate_){
        note(trt_one_s::GpuStats::compute_pso,status);
        return trt_one_s::OneSPipelines::blocked(status,ppPipelineState);
      }
      if(changed){
        if(pDesc->CS.BytecodeLength>=8 && pDesc->CS.pShaderBytecode){
          source_size=pDesc->CS.BytecodeLength;
          std::memcpy(&source_tag,static_cast<const unsigned char*>(pDesc->CS.pShaderBytecode)+4,sizeof(source_tag));
        }
        pDesc=&local;
        ++trt_one_s::gpu.compute_hits;
        if (trt_log_mask & TRT_LOG_SHADER){
          static std::atomic<unsigned> cs_hit_log{0};
          const unsigned ln=cs_hit_log.fetch_add(1)+1;
          if(ln<=128 || (ln%256)==0)
            trt_core_log("one-local: SM5.1 compute exact match");
        }
      }
    }
    bool cs_native=false;
    if(pDesc && native_mode>=1 && pDesc->CS.pShaderBytecode && pDesc->CS.BytecodeLength>=8 &&
       trt_one_s::shader_model(pDesc->CS.pShaderBytecode,pDesc->CS.BytecodeLength)>0x51)
      cs_native=true;
    if(indexed_ && pDesc && (supplied.pCachedBlob || supplied.CachedBlobSizeInBytes)){
      if(pDesc!=&local)local=*pDesc;
      local.CachedPSO={};
      pDesc=&local;
    }
    trt_one_s::PsoCache* const pso_cache=indexed_ ? trt_one_s::PsoCache::get(native_) : nullptr;
    bool cs_stub=pDesc && pDesc->CS.pShaderBytecode==trt_one_s::stub_cs;
    bool cs_timeout=false;
    bool cs_abort_skip=false, cs_seh=false, cs_peer_abort=false;
    auto create=[&](){
      auto native_call=[&](const D3D12_COMPUTE_PIPELINE_STATE_DESC& d,REFIID iid,void** out)->HRESULT {
        if(cs_timeout)return DXGI_ERROR_UNSUPPORTED;
        struct Call {
          D3D12_COMPUTE_PIPELINE_STATE_DESC desc;
          std::vector<unsigned char> cached;
          GUID iid{}; void* out=nullptr;
        };
        std::shared_ptr<Call> c;
        try{
          c=std::make_shared<Call>();
          c->desc=d; c->iid=iid;
          if(c->desc.CachedPSO.pCachedBlob && c->desc.CachedPSO.CachedBlobSizeInBytes){
            auto* p=static_cast<const unsigned char*>(c->desc.CachedPSO.pCachedBlob);
            c->cached.assign(p,p+c->desc.CachedPSO.CachedBlobSizeInBytes);
            c->desc.CachedPSO.pCachedBlob=c->cached.data();
          }
        }catch(...){ return E_OUTOFMEMORY; }
        const std::function<HRESULT()> job=[c,dev=native_]{
          c->out=nullptr;
          return dev->CreateComputePipelineState(&c->desc,c->iid,&c->out);
        };
        const bool dx_high=d.CS.pShaderBytecode && d.CS.BytecodeLength>=8 &&
            trt_one_s::shader_model(d.CS.pShaderBytecode,d.CS.BytecodeLength)>0x51;
        if(dx_high && trt_one_s::native_abort.load(std::memory_order_relaxed)){
          cs_abort_skip=true;
          return DXGI_ERROR_UNSUPPORTED;
        }
        trt_one_s::NativeCompileHold gate(dx_high);
        if(dx_high && (!gate.held || trt_one_s::native_abort.load(std::memory_order_relaxed))){
          cs_abort_skip=true;
          return DXGI_ERROR_UNSUPPORTED;
        }
        bool to=false, seh=false, peer=false;
        const HRESULT r=on_big_stack(job,cs_tag,0,true,&to,cs_stub,dx_high,&seh,&peer);
        if(seh)cs_seh=true;
        if(peer)cs_peer_abort=true;
        if(to)cs_timeout=true;
        if(!to && out)*out=c->out;
        return r;
      };
      auto uncached=[&](const D3D12_COMPUTE_PIPELINE_STATE_DESC* d)->HRESULT {
        if(!source_size){
          if(trt_sm51_parallel_pso) return native_call(*d,riid,ppPipelineState);
          std::lock_guard<std::mutex> pso_lock(pso_create_);
          return native_call(*d,riid,ppPipelineState);
        }
        std::unique_lock<std::mutex> guard(translated_cs_, std::defer_lock);
        std::unique_lock<std::mutex> pso_lock(pso_create_, std::defer_lock);
        if(!trt_sm51_parallel_pso){ guard.lock(); pso_lock.lock(); }
        if(d->CS.BytecodeLength>=131072 && (trt_log_mask & TRT_LOG_SHADER)){
          char msg[128];
          snprintf(msg,sizeof(msg),"one-local: large CS begin ref=%08x output=%llu",
                   (unsigned)source_tag,(unsigned long long)d->CS.BytecodeLength);
          trt_core_log(msg);
        }
#ifdef TRT_PRIVATE_MULTI
        for(size_t i=0;i<trt_one_s::lowTable.count;++i){
          if(d->CS.pShaderBytecode!=trt_one_s::lowItems[i].converted)continue;
          if(!indexed_)return HRESULT(DXGI_ERROR_UNSUPPORTED);
          auto desc=*d;
          desc.CS=trt_one_s::highItems[i];
          ID3D12PipelineState* high=nullptr;
          HRESULT status=native_call(desc,__uuidof(ID3D12PipelineState),reinterpret_cast<void**>(&high));
          if(FAILED(status))return status;
          status=native_call(*d,riid,ppPipelineState);
          if(status==S_OK && ppPipelineState && *ppPipelineState){
            auto* obj=static_cast<IUnknown*>(*ppPipelineState);
            ID3D12PipelineState* low=nullptr;
            status=obj->QueryInterface(IID_PPV_ARGS(&low));
            if(SUCCEEDED(status)){status=minimum_.attach(low,high);low->Release();}
            if(FAILED(status)){obj->Release();*ppPipelineState=nullptr;}
            else trt_core_log("one-local: split64 native PSO pair ready");
          }
          high->Release();
          return status;
        }
#endif
        return native_call(*d,riid,ppPipelineState);
      };
      const bool toggle=!source_size && pDesc && pDesc->CS.BytecodeLength &&
          (native_mode==1 || (native_mode==0 && forced_native)) &&
          !trt_one_s::dxil_device_sm66.load() &&
          trt_one_s::shader_model(pDesc->CS.pShaderBytecode,pDesc->CS.BytecodeLength)>0x51;
      if(toggle){
        std::unique_lock<std::shared_mutex> lk(pso_sm_mu_);
        const uint32_t before=trt_dev_sm_read(native_);
        const bool ok=(before==0x51 || before==0x66);
        LARGE_INTEGER q0,q1,f; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&q0);
        if(ok) trt_dev_sm_write(native_,0x66);
        const HRESULT r=trt_one_s::pso_cached_create(ok?0x66u:before,pDesc,native_,riid,ppPipelineState,pso_cache,
          [&](const D3D12_COMPUTE_PIPELINE_STATE_DESC* d){
            return trt_toggle_create(true,native_,d,riid,ppPipelineState);
          });
        QueryPerformanceCounter(&q1);
        if(ok) trt_dev_sm_write(native_,before);
        static std::atomic<unsigned> tl{};
        if((trt_log_mask & TRT_LOG_SHADER) && tl.fetch_add(1)<16){
          char tm[160];
          snprintf(tm,sizeof(tm),"one-local: native cs toggle sm=%08x hr=%08lx ms=%llu",
                   before,(unsigned long)r,
                   (unsigned long long)(f.QuadPart?((q1.QuadPart-q0.QuadPart)*1000)/f.QuadPart:0));
          trt_core_log(tm);
        }
        return r;
      }
      std::shared_lock<std::shared_mutex> sm_lk(pso_sm_mu_);
      return trt_one_s::pso_cached_create(trt_dev_sm_read(native_),pDesc,native_,riid,ppPipelineState,pso_cache,uncached);
    };
    LARGE_INTEGER pso_t0{},pso_t1{},pso_freq{};
    QueryPerformanceCounter(&pso_t0);
    HRESULT hr=indexed_?receipts_.create(this,pDesc,supplied,riid,ppPipelineState,create):create();
    if(FAILED(hr) && ppPipelineState)*ppPipelineState=nullptr;
    if(FAILED(hr) && native_mode>=1 && cs_native && pre_convert && !device_lost_before){
      const HRESULT removed=native_->GetDeviceRemovedReason();
      const bool peer=cs_abort_skip||cs_peer_abort;
      const char* why=peer?"abort":(cs_timeout?"timeout":(FAILED(removed)?"device-lost":(cs_seh?"seh":"fail")));
      const unsigned csm=trt_one_s::shader_model(pre_convert->CS.pShaderBytecode,pre_convert->CS.BytecodeLength);
      // Only the PSO that actually faulted/timed out is persisted; peer abort
      // victims fall back to the catalog without polluting the blacklist.
      if(!peer)trt_one_s::native_blacklist_persist(cs_tag,why);
      trt_one_s::native_log_fail(5,cs_tag,csm,hr,removed,why);
      if(removed==S_OK && trt_one_s::native_fallback){
        bool ch2=false;
        const HRESULT s2=trt_one_s::OneSPipelines::convert(*pre_convert,fallback_local,ch2,true);
        if(SUCCEEDED(s2) && ch2){
          if(indexed_) fallback_local.CachedPSO={};
          pDesc=&fallback_local;
          source_size=pre_convert->CS.BytecodeLength;
          source_tag=cs_tag;
          cs_stub=fallback_local.CS.pShaderBytecode==trt_one_s::stub_cs;
          cs_timeout=false;
          ++trt_one_s::gpu.compute_hits;
          const HRESULT hr2=indexed_? receipts_.create(this,pDesc,D3D12_CACHED_PIPELINE_STATE{},riid,ppPipelineState,create):create();
          trt_one_s::native_log_fallback(SUCCEEDED(hr2),5,cs_tag,0,hr2,why);
          hr=hr2;
          if(FAILED(hr) && ppPipelineState)*ppPipelineState=nullptr;
        } else {
          trt_one_s::native_log_fallback(false,5,cs_tag,0,s2,"catalog-convert");
        }
      }
    }
    if(SUCCEEDED(hr) && ppPipelineState && *ppPipelineState)
      trt_one_s::pso_tag_register(*ppPipelineState,cs_tag,0);
    QueryPerformanceCounter(&pso_t1);
    static std::atomic<unsigned> pso_timed{};
    if((trt_log_mask & TRT_LOG_SHADER) && pso_timed.fetch_add(1)<48){
      if(!pso_freq.QuadPart)QueryPerformanceFrequency(&pso_freq);
      char tm[128];
      snprintf(tm,sizeof(tm),"one-local: CS create ms=%llu hr=%08lx",
               (unsigned long long)(pso_freq.QuadPart?((pso_t1.QuadPart-pso_t0.QuadPart)*1000)/pso_freq.QuadPart:0),
               (unsigned long)hr);
      trt_core_log(tm);
    }
    if(pDesc){
      one_shader_result("CS",pDesc->CS,hr);
      if(source_size && (trt_log_mask & TRT_LOG_SHADER)){
        char msg[144];
        snprintf(msg,sizeof(msg),"one-local: translated CS ref=%08x input=%llu output=%llu hr=%08lx",
                 (unsigned)source_tag,(unsigned long long)source_size,
                 (unsigned long long)pDesc->CS.BytecodeLength,(unsigned long)hr);
        trt_core_log(msg);
      }
    }
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateComputePipelineState hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    note(trt_one_s::GpuStats::compute_pso,hr);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateCommandList(UINT nodeMask, D3D12_COMMAND_LIST_TYPE type, ID3D12CommandAllocator *pCommandAllocator, ID3D12PipelineState *pInitialState, REFIID riid, void **ppCommandList) override {
    Check observe(this,Metric::create_list);
    if(indexed_)pInitialState=trt_one_s::objects::unwrap(pInitialState);
    HRESULT hr=native_->CreateCommandList(nodeMask,type,pCommandAllocator,pInitialState,riid,ppCommandList);
    if(indexed_ && type<=D3D12_COMMAND_LIST_TYPE_COPY && hr==S_OK && ppCommandList && *ppCommandList)
      hr=trt_one_s::objects::List::wrapBound(this,riid,ppCommandList,minimum_,pInitialState);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateCommandList hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    note(trt_one_s::GpuStats::create_list,hr);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D12_FEATURE Feature, void *pFeatureSupportData, UINT FeatureSupportDataSize) override {
    UINT before=0;
    if ((Feature==D3D12_FEATURE_SHADER_MODEL || Feature==D3D12_FEATURE_ROOT_SIGNATURE) &&
        pFeatureSupportData && FeatureSupportDataSize==sizeof(before))
      memcpy(&before,pFeatureSupportData,sizeof(before));
    const HRESULT hr=native_->CheckFeatureSupport(Feature,pFeatureSupportData,FeatureSupportDataSize);
    trace12_feature(Feature,FeatureSupportDataSize,pFeatureSupportData,before,hr,adapter_);
    if(portable_ && SUCCEEDED(hr) && Feature==D3D12_FEATURE_SHADER_CACHE &&
       pFeatureSupportData && FeatureSupportDataSize==sizeof(D3D12_FEATURE_DATA_SHADER_CACHE)){
      auto* data=static_cast<D3D12_FEATURE_DATA_SHADER_CACHE*>(pFeatureSupportData);
      trt_one_s::gpu.cache_native=data->SupportFlags;
      // Expose only explicit native libraries. A single-PSO blob still
      // describes the guest shader model, not our SM5.1 translations.
      data->SupportFlags=static_cast<D3D12_SHADER_CACHE_SUPPORT_FLAGS>(
            indexed_ ? D3D12_SHADER_CACHE_SUPPORT_LIBRARY : (data->SupportFlags & D3D12_SHADER_CACHE_SUPPORT_LIBRARY));
      trt_one_s::gpu.cache_visible=data->SupportFlags;
      trt_one_s::gpu.cache_off=!data->SupportFlags;
    }
    if(local() && SUCCEEDED(hr) && Feature==D3D12_FEATURE_SHADER_MODEL &&
       pFeatureSupportData && FeatureSupportDataSize==sizeof(D3D12_FEATURE_DATA_SHADER_MODEL)){
      auto* data=static_cast<D3D12_FEATURE_DATA_SHADER_MODEL*>(pFeatureSupportData);
      auto& stats=trt_one_s::gpu;
      const auto native=static_cast<unsigned>(data->HighestShaderModel);
      const auto guest=stats.guest_model(before,native,translate_);
      stats.guest_sm=guest;
      if(guest!=native){
        ++stats.guest_queries;
        data->HighestShaderModel=static_cast<D3D_SHADER_MODEL>(guest);
      }
    }
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC *pDescriptorHeapDesc, REFIID riid, void **ppvHeap) override {
    Check observe(this,Metric::descriptors);
    const HRESULT hr=native_->CreateDescriptorHeap(pDescriptorHeapDesc,riid,ppvHeap);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateDescriptorHeap hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    note(trt_one_s::GpuStats::descriptors,hr);
    return hr;
  }
  UINT STDMETHODCALLTYPE GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE DescriptorHeapType) override {
    return native_->GetDescriptorHandleIncrementSize(DescriptorHeapType);
  }
  HRESULT STDMETHODCALLTYPE CreateRootSignature(UINT nodeMask, const void *pBlobWithRootSignature, SIZE_T blobLengthInBytes, REFIID riid, void **ppvRootSignature) override {
    Check observe(this,Metric::root);
    // A startup shader may also carry its root signature. The catalog
    // generator verifies identical serialized RTS0 bytes before packaging.
    if(adapter_==0xd000 && trt_one_s::local_gpu.load() && pBlobWithRootSignature){
      D3D12_SHADER_BYTECODE input{pBlobWithRootSignature,blobLengthInBytes};
      bool changed=false;
      if((trt_one_s::startup_shaders.lookup(input,5,changed) ||
          trt_one_s::intro_shaders.lookup(input,0,changed)) && changed){
        pBlobWithRootSignature=input.pShaderBytecode;
        blobLengthInBytes=input.BytecodeLength;
        ++trt_one_s::gpu.root_hits;
      }
    }
    const void* rootBlob=pBlobWithRootSignature; SIZE_T rootLen=blobLengthInBytes;
    HRESULT hr=native_->CreateRootSignature(nodeMask,rootBlob,rootLen,riid,ppvRootSignature);
    if(defer_ && FAILED(hr))hr=ones_retry_root(native_,nodeMask,rootBlob,rootLen,riid,ppvRootSignature,hr);
    if(indexed_ && hr==S_OK)
      trt_one_s::IndexRecipe::tag_root(nodeMask,rootBlob,rootLen,riid,ppvRootSignature);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateRootSignature hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    note(trt_one_s::GpuStats::root,hr);
    return hr;
  }
  void STDMETHODCALLTYPE CreateConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC *pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) override {
    Check observe(this,Metric::cbv);
    return native_->CreateConstantBufferView(pDesc,DestDescriptor);
  }
  void STDMETHODCALLTYPE CreateShaderResourceView(ID3D12Resource *pResource, const D3D12_SHADER_RESOURCE_VIEW_DESC *pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) override {
    Check observe(this,Metric::srv);
    if(translate_)++trt_one_s::gpu.srv_count;
    const bool big=portable_ && pResource && pDesc && pDesc->ViewDimension==D3D12_SRV_DIMENSION_BUFFER &&
                   pResource->GetDesc().Width==OneSHeap::dedicated_bytes;
    if(big)trt_one_s::gpu.upload_stage=5;
    native_->CreateShaderResourceView(pResource,pDesc,DestDescriptor);
    if(big){
      ++trt_one_s::gpu.upload_views;
      trt_one_s::gpu.upload_stage=6;
      trt_one_s::start_markers(trt_one_s::gpu,::GetCurrentThreadId());
      static std::atomic<unsigned> uvlog{}; if(uvlog.fetch_add(1,std::memory_order_relaxed)<64)trt_core_log("one-local: committed upload view submitted");
    }
  }
  void STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D12Resource *pResource, ID3D12Resource *pCounterResource, const D3D12_UNORDERED_ACCESS_VIEW_DESC *pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) override {
    Check observe(this,Metric::uav);
    return native_->CreateUnorderedAccessView(pResource,pCounterResource,pDesc,DestDescriptor);
  }
  void STDMETHODCALLTYPE CreateRenderTargetView(ID3D12Resource *pResource, const D3D12_RENDER_TARGET_VIEW_DESC *pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) override {
    return native_->CreateRenderTargetView(pResource,pDesc,DestDescriptor);
  }
  void STDMETHODCALLTYPE CreateDepthStencilView(ID3D12Resource *pResource, const D3D12_DEPTH_STENCIL_VIEW_DESC *pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) override {
    return native_->CreateDepthStencilView(pResource,pDesc,DestDescriptor);
  }
  void STDMETHODCALLTYPE CreateSampler(const D3D12_SAMPLER_DESC *pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) override {
    return native_->CreateSampler(pDesc,DestDescriptor);
  }
  void STDMETHODCALLTYPE CopyDescriptors(UINT NumDestDescriptorRanges, const D3D12_CPU_DESCRIPTOR_HANDLE *pDestDescriptorRangeStarts, const UINT *pDestDescriptorRangeSizes, UINT NumSrcDescriptorRanges, const D3D12_CPU_DESCRIPTOR_HANDLE *pSrcDescriptorRangeStarts, const UINT *pSrcDescriptorRangeSizes, D3D12_DESCRIPTOR_HEAP_TYPE DescriptorHeapsType) override {
    Check observe(this,Metric::copy);
    return native_->CopyDescriptors(NumDestDescriptorRanges,pDestDescriptorRangeStarts,pDestDescriptorRangeSizes,NumSrcDescriptorRanges,pSrcDescriptorRangeStarts,pSrcDescriptorRangeSizes,DescriptorHeapsType);
  }
  void STDMETHODCALLTYPE CopyDescriptorsSimple(UINT NumDescriptors, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptorRangeStart, D3D12_CPU_DESCRIPTOR_HANDLE SrcDescriptorRangeStart, D3D12_DESCRIPTOR_HEAP_TYPE DescriptorHeapsType) override {
    Check observe(this,Metric::copy);
    return native_->CopyDescriptorsSimple(NumDescriptors,DestDescriptorRangeStart,SrcDescriptorRangeStart,DescriptorHeapsType);
  }
  D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo(UINT visibleMask, UINT numResourceDescs, const D3D12_RESOURCE_DESC *pResourceDescs) override {
    Check observe(this,Metric::allocation);
    return native_->GetResourceAllocationInfo(visibleMask,numResourceDescs,pResourceDescs);
  }
  D3D12_HEAP_PROPERTIES STDMETHODCALLTYPE GetCustomHeapProperties(UINT nodeMask, D3D12_HEAP_TYPE heapType) override {
    return native_->GetCustomHeapProperties(nodeMask,heapType);
  }
  HRESULT STDMETHODCALLTYPE CreateCommittedResource(const D3D12_HEAP_PROPERTIES *pHeapProperties, D3D12_HEAP_FLAGS HeapFlags, const D3D12_RESOURCE_DESC *pDesc, D3D12_RESOURCE_STATES InitialResourceState, const D3D12_CLEAR_VALUE *pOptimizedClearValue, REFIID riidResource, void **ppvResource) override {
    Check observe(this,Metric::committed);
    if(pHeapProperties)fix_buffer(pHeapProperties->Type,pDesc,InitialResourceState,&HeapFlags);
    const HRESULT hr=native_->CreateCommittedResource(pHeapProperties,HeapFlags,pDesc,InitialResourceState,pOptimizedClearValue,riidResource,ppvResource);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateCommittedResource hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    else trace_committed_ok("CreateCommittedResource",pDesc,hr);
    note(trt_one_s::GpuStats::committed,hr);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateHeap(const D3D12_HEAP_DESC *pDesc, REFIID riid, void **ppvHeap) override {
    Check observe(this,Metric::heap);
    const bool deferred=defer_ && OneSHeap::eligible(pDesc,riid,ppvHeap);
    const HRESULT hr=deferred
        ?OneSHeap::create(this,native_,pDesc,riid,ppvHeap,false)
        :native_->CreateHeap(pDesc,riid,ppvHeap);
    trace12_heap("CreateHeap",pDesc,ppvHeap,hr);
    heap_result(pDesc,hr,deferred);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreatePlacedResource(ID3D12Heap *pHeap, UINT64 HeapOffset, const D3D12_RESOURCE_DESC *pDesc, D3D12_RESOURCE_STATES InitialState, const D3D12_CLEAR_VALUE *pOptimizedClearValue, REFIID riid, void **ppvResource) override {
    Check observe(this,Metric::placed);
    if(portable_){
      auto* proxy=OneSHeap::find(pHeap);
      if(proxy && proxy->dedicated_upload()){
        auto& gpu=trt_one_s::gpu;
        gpu.upload_stage=3;
        fix_buffer(D3D12_HEAP_TYPE_UPLOAD,pDesc,InitialState);
        const auto hr=proxy->bind_upload(HeapOffset,pDesc,InitialState,pOptimizedClearValue,riid,ppvResource);
        if(hr==S_OK){++gpu.upload_bound;gpu.upload_stage=4;}
        else if(FAILED(hr)){gpu.upload_hr=hr;gpu.heap_error=hr;}
        note(Metric::placed,hr);
        return hr;
      }
    }
    if(defer_ && pHeap && pDesc) {
      if(auto* proxy=OneSHeap::find(pHeap);
         proxy && proxy->wants_virtual_place(OneSHeap::defer_place_mode(),
             pDesc->Dimension==D3D12_RESOURCE_DIMENSION_BUFFER)) {
        D3D12_RESOURCE_STATES state=InitialState;
        if(translate_)fix_buffer(proxy->heap_properties().Type,pDesc,state);
        const HRESULT vh=proxy->virtual_committed(native_,HeapOffset,pDesc,state,
            pOptimizedClearValue,riid,ppvResource);
        if(vh==S_OK) {
          auto& gpu=trt_one_s::gpu;
          gpu.placed_virtual=OneSHeap::virtual_places();
          gpu.placed_virtual_mib=static_cast<uint32_t>(OneSHeap::virtual_bytes()>>20);
          gpu.place_pool_mib=static_cast<uint32_t>(OneSHeap::virtual_heap_bytes()>>20);
          note(Metric::placed,vh);
          return vh;
        }
        if(vh==E_OUTOFMEMORY) {
          if(ppvResource)*ppvResource=nullptr;
          note(Metric::placed,vh);
          return vh;
        }
      }
    }
    if(defer_) {
      const auto status=OneSHeap::unwrap(pHeap,HeapOffset,pDesc?pDesc->Width:0);
      if(FAILED(status)){
        if(ppvResource)*ppvResource=nullptr;
        if(local())trt_one_s::gpu.heap_error=status;
        note(trt_one_s::GpuStats::placed,status);
        return status;
      }
    }
    const bool staged_upload=portable_ && pDesc && pDesc->Dimension==D3D12_RESOURCE_DIMENSION_BUFFER &&
        pDesc->Width==OneSHeap::dedicated_bytes && OneSStaging::mapped(pHeap);
    if(staged_upload)trt_one_s::gpu.upload_stage=3;
    D3D12_RESOURCE_DESC replacement{};
    if(translate_ && pHeap)fix_buffer(pHeap->GetDesc().Properties.Type,pDesc,InitialState);
    if(defer_ || portable_)OneSStaging::placement(pHeap,pDesc,replacement);
    const HRESULT hr=native_->CreatePlacedResource(pHeap,HeapOffset,pDesc,InitialState,pOptimizedClearValue,riid,ppvResource);
    if(staged_upload) {
      if(SUCCEEDED(hr)){++trt_one_s::gpu.upload_bound;trt_one_s::gpu.upload_stage=4;}
      else if(FAILED(hr)){trt_one_s::gpu.upload_hr=hr;trt_one_s::gpu.heap_error=hr;}
    }
    if(defer_ && pDesc && pDesc->Dimension==D3D12_RESOURCE_DIMENSION_BUFFER && pDesc->Width>=(64ull<<20)) {
      char m[184];
      snprintf(m,sizeof(m),"gpu-test: buffer at=%llu bytes=%llu state=%x flags=%x hr=%08lx",
        HeapOffset,pDesc->Width,(UINT)InitialState,(UINT)pDesc->Flags,(unsigned long)hr);
      trt_core_log(m);
    }
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreatePlacedResource hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    note(trt_one_s::GpuStats::placed,hr);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateReservedResource(const D3D12_RESOURCE_DESC *pDesc, D3D12_RESOURCE_STATES InitialState, const D3D12_CLEAR_VALUE *pOptimizedClearValue, REFIID riid, void **ppvResource) override {
    const HRESULT hr=native_->CreateReservedResource(pDesc,InitialState,pOptimizedClearValue,riid,ppvResource);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateReservedResource hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateSharedHandle(ID3D12DeviceChild *pObject, const SECURITY_ATTRIBUTES *pAttributes, DWORD Access, LPCWSTR Name, HANDLE *pHandle) override {
    if(defer_ && OneSHeap::find(pObject))return E_INVALIDARG;
    const HRESULT hr=native_->CreateSharedHandle(pObject,pAttributes,Access,Name,pHandle);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateSharedHandle hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE OpenSharedHandle(HANDLE NTHandle, REFIID riid, void **ppvObj) override {
    const HRESULT hr=native_->OpenSharedHandle(NTHandle,riid,ppvObj);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: OpenSharedHandle hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE OpenSharedHandleByName(LPCWSTR Name, DWORD Access, HANDLE *pNTHandle) override {
    const HRESULT hr=native_->OpenSharedHandleByName(Name,Access,pNTHandle);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: OpenSharedHandleByName hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE MakeResident(UINT NumObjects, ID3D12Pageable *const *ppObjects) override {
    std::vector<ID3D12Pageable*> storage;
    if(defer_) {
      const auto status=OneSHeap::pageables(NumObjects,ppObjects,storage,"MakeResident");
      if(FAILED(status))return status;
    }
    if(indexed_){
      const auto status=trt_one_s::objects::pageables(NumObjects,ppObjects,storage);
      if(FAILED(status))return status;
    }
    const HRESULT hr=native_->MakeResident(NumObjects,ppObjects);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: MakeResident hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE Evict(UINT NumObjects, ID3D12Pageable *const *ppObjects) override {
    std::vector<ID3D12Pageable*> storage;
    if(defer_) {
      const auto status=OneSHeap::pageables(NumObjects,ppObjects,storage,"Evict");
      if(FAILED(status))return status;
    }
    if(indexed_){
      const auto status=trt_one_s::objects::pageables(NumObjects,ppObjects,storage);
      if(FAILED(status))return status;
    }
    const HRESULT hr=native_->Evict(NumObjects,ppObjects);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: Evict hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateFence(UINT64 InitialValue, D3D12_FENCE_FLAGS Flags, REFIID riid, void **ppFence) override {
    Check observe(this,Metric::create_fence);
    const HRESULT hr=native_->CreateFence(InitialValue,Flags,riid,ppFence);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateFence hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    note(trt_one_s::GpuStats::create_fence,hr);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override {
    const HRESULT hr=native_->GetDeviceRemovedReason();
    if(FAILED(hr)){char w[40];snprintf(w,sizeof(w),"devrem-%08x",(unsigned)hr);trt_one_s::pso_ring_dump(w);}
    if(local() && FAILED(hr) && !trt_one_s::gpu.removed_hr)
      trt_one_s::gpu.health(Metric::device_check,1,1,hr);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: GetDeviceRemovedReason hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  void STDMETHODCALLTYPE GetCopyableFootprints(const D3D12_RESOURCE_DESC *pResourceDesc, UINT FirstSubresource, UINT NumSubresources, UINT64 BaseOffset, D3D12_PLACED_SUBRESOURCE_FOOTPRINT *pLayouts, UINT *pNumRows, UINT64 *pRowSizeInBytes, UINT64 *pTotalBytes) override {
    return native_->GetCopyableFootprints(pResourceDesc,FirstSubresource,NumSubresources,BaseOffset,pLayouts,pNumRows,pRowSizeInBytes,pTotalBytes);
  }
  HRESULT STDMETHODCALLTYPE CreateQueryHeap(const D3D12_QUERY_HEAP_DESC *pDesc, REFIID riid, void **ppvHeap) override {
    Check observe(this,Metric::query_heap);
    const HRESULT hr=native_->CreateQueryHeap(pDesc,riid,ppvHeap);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateQueryHeap hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    note(Metric::query_heap,hr);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE SetStablePowerState(BOOL Enable) override {
    const HRESULT hr=native_->SetStablePowerState(Enable);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: SetStablePowerState hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC *pDesc, ID3D12RootSignature *pRootSignature, REFIID riid, void **ppvCommandSignature) override {
    const HRESULT hr=native_->CreateCommandSignature(pDesc,pRootSignature,riid,ppvCommandSignature);
    if(hr==S_OK && indexed_ && ppvCommandSignature && *ppvCommandSignature && pDesc && pDesc->NumArgumentDescs==1 &&
       pDesc->pArgumentDescs && pDesc->pArgumentDescs[0].Type==D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH){
      ID3D12CommandSignature* sig=nullptr;
      if(SUCCEEDED(static_cast<IUnknown*>(*ppvCommandSignature)->QueryInterface(IID_PPV_ARGS(&sig)))){
        const UINT value=1;
        sig->SetPrivateData(trt_one_s::objects::dispatchOnlyId,sizeof(value),&value);
        sig->Release();
      }
    }
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateCommandSignature hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  void STDMETHODCALLTYPE GetResourceTiling(ID3D12Resource *pTiledResource, UINT *pNumTilesForEntireResource, D3D12_PACKED_MIP_INFO *pPackedMipDesc, D3D12_TILE_SHAPE *pStandardTileShapeForNonPackedMips, UINT *pNumSubresourceTilings, UINT FirstSubresourceTilingToGet, D3D12_SUBRESOURCE_TILING *pSubresourceTilingsForNonPackedMips) override {
    return native_->GetResourceTiling(pTiledResource,pNumTilesForEntireResource,pPackedMipDesc,pStandardTileShapeForNonPackedMips,pNumSubresourceTilings,FirstSubresourceTilingToGet,pSubresourceTilingsForNonPackedMips);
  }
  LUID STDMETHODCALLTYPE GetAdapterLuid() override {
    return native_->GetAdapterLuid();
  }
  HRESULT STDMETHODCALLTYPE CreatePipelineLibrary(const void *pLibraryBlob, SIZE_T BlobLength, REFIID riid, void **ppPipelineLibrary) override {
    Check observe(this,Metric::library);
    if(indexed_){
      auto& g=trt_one_s::gpu;
      const HRESULT result=trt_one_s::IndexLibrary::create(this,native_,pLibraryBlob,BlobLength,riid,ppPipelineLibrary);
      if(result==S_OK){
        note(Metric::library,result);
        if(g.libraries<=4)trt_core_log("one-local: index opened");
      }else if(FAILED(result) && !BlobLength){
        trt_one_s::OneSCache::error(result);
        note(Metric::library,result);
      }
      return result;
    }
    const bool reopening=portable_ && BlobLength;
    if(portable_){
      if(ppPipelineLibrary)*ppPipelineLibrary=nullptr;
      if(riid!=__uuidof(ID3D12PipelineLibrary) && riid!=__uuidof(ID3D12PipelineLibrary1))return E_NOINTERFACE;
      if(reopening && !trt_one_s::OneSCache::unwrap(pLibraryBlob,BlobLength,native_->GetAdapterLuid())){
        ++trt_one_s::gpu.cache_skips;
        return pLibraryBlob ? D3D12_ERROR_DRIVER_VERSION_MISMATCH : E_INVALIDARG;
      }
    }
    if(local())++trt_one_s::gpu.cache_native_calls;
    HRESULT hr=native_->CreatePipelineLibrary(pLibraryBlob,BlobLength,riid,ppPipelineLibrary);
    if(translate_ && SUCCEEDED(hr) && ppPipelineLibrary && *ppPipelineLibrary &&
       (riid==__uuidof(ID3D12PipelineLibrary) || riid==__uuidof(ID3D12PipelineLibrary1))){
      auto* base=static_cast<ID3D12PipelineLibrary*>(*ppPipelineLibrary);
      auto* lib=new(std::nothrow) trt_one_s::OneSLibrary(base,this,portable_);
      if(!lib){base->Release();*ppPipelineLibrary=nullptr;hr=E_OUTOFMEMORY;}
      else *ppPipelineLibrary=static_cast<ID3D12PipelineLibrary1*>(lib);
    }
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreatePipelineLibrary hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    if(portable_){
      if(FAILED(hr))trt_one_s::OneSCache::error(hr);
      if(reopening && SUCCEEDED(hr) && ppPipelineLibrary && *ppPipelineLibrary)++trt_one_s::gpu.cache_reopens;
    }
    note(trt_one_s::GpuStats::library,hr);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE SetEventOnMultipleFenceCompletion(ID3D12Fence *const *ppFences, const UINT64 *pFenceValues, UINT NumFences, D3D12_MULTIPLE_FENCE_WAIT_FLAGS Flags, HANDLE hEvent) override {
    const HRESULT hr=native_->SetEventOnMultipleFenceCompletion(ppFences,pFenceValues,NumFences,Flags,hEvent);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: SetEventOnMultipleFenceCompletion hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE SetResidencyPriority(UINT NumObjects, ID3D12Pageable *const *ppObjects, const D3D12_RESIDENCY_PRIORITY *pPriorities) override {
    Check observe(this,Metric::priority);
    std::vector<ID3D12Pageable*> storage;
    if(indexed_){
      const auto status=trt_one_s::objects::pageables(NumObjects,ppObjects,storage);
      if(FAILED(status))return status;
    }
    const HRESULT hr=defer_?OneSHeap::priorities(native_,NumObjects,ppObjects,pPriorities):
        native_->SetResidencyPriority(NumObjects,ppObjects,pPriorities);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: SetResidencyPriority hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    note(Metric::priority,hr);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreatePipelineState(const D3D12_PIPELINE_STATE_STREAM_DESC *pDesc, REFIID riid, void **ppPipelineState) override {
    Check observe(this,Metric::stream);
    const D3D12_PIPELINE_STATE_STREAM_DESC* const orig_stream=pDesc;
    const int native_mode=trt_one_s::dxil_native_effective();
    const bool device_lost_before=trt_one_s::gpu.removed_hr.load(std::memory_order_relaxed)!=0;
    trt_one_s::OneSStream stream;
    trt_one_s::OneSStream stream_fb;
    trt_one_s::OneSStream* active_stream=&stream;
    if(translate_ && pDesc){
      bool changed=false;
      const auto r=stream.translate(*pDesc,changed,indexed_);
      if(FAILED(r)){
        note(trt_one_s::GpuStats::stream,r);
        return trt_one_s::OneSPipelines::blocked(r,ppPipelineState);
      }
      if(changed || indexed_)pDesc=&stream.desc;
      if(changed)++trt_one_s::gpu.stream_hits;
    }
    bool stream_native=false;
    uint32_t native_tags_buf[8]{};
    unsigned native_tag_count=0;
    if(translate_ && pDesc && native_mode>=1){
      native_tag_count=trt_one_s::OneSStream::native_tags(*pDesc,native_tags_buf,8);
      stream_native=native_tag_count>0;
    }
    trt_one_s::PsoCache* const pso_cache=indexed_ ? trt_one_s::PsoCache::get(native_) : nullptr;
    bool stream_timeout=false;
    bool stream_abort_skip=false, stream_seh=false, stream_peer_abort=false;
    auto native_stream=[&](const D3D12_PIPELINE_STATE_STREAM_DESC* d)->HRESULT {
      if(!d)return E_INVALIDARG;
      if(stream_timeout)return DXGI_ERROR_UNSUPPORTED;
      struct Call {
        std::vector<unsigned char> bytes, cached;
        D3D12_PIPELINE_STATE_STREAM_DESC desc{};
        GUID iid{};
        void* out=nullptr;
      };
      std::shared_ptr<Call> c;
      try{
        c=std::make_shared<Call>();
        c->iid=riid;
        c->desc.SizeInBytes=d->SizeInBytes;
        if(d->SizeInBytes && d->pPipelineStateSubobjectStream){
          auto* p=static_cast<const unsigned char*>(d->pPipelineStateSubobjectStream);
          c->bytes.assign(p,p+d->SizeInBytes);
          c->desc.pPipelineStateSubobjectStream=c->bytes.data();
          // Copy any CACHED_PSO blob bytes too: the caller's blob is not
          // guaranteed to outlive an abandoned worker.
          for(size_t pos=0;pos<c->bytes.size();){
            unsigned tag=0;
            if(pos+sizeof(tag)>c->bytes.size())break;
            memcpy(&tag,c->bytes.data()+pos,sizeof(tag));
            const size_t n=trt_one_s::OneSStream::size(tag);
            if(!n || pos+n>c->bytes.size())break;
            if(tag==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO){
              const size_t vo=pos+offsetof(trt_one_s::OneSSubobject<D3D12_CACHED_PIPELINE_STATE>,value);
              D3D12_CACHED_PIPELINE_STATE cp{};
              memcpy(&cp,c->bytes.data()+vo,sizeof(cp));
              if(cp.pCachedBlob && cp.CachedBlobSizeInBytes){
                auto* b=static_cast<const unsigned char*>(cp.pCachedBlob);
                c->cached.assign(b,b+cp.CachedBlobSizeInBytes);
                cp.pCachedBlob=c->cached.data();
                memcpy(c->bytes.data()+vo,&cp,sizeof(cp));
              }
            }
            pos+=n;
          }
        }
      }catch(...){ return E_OUTOFMEMORY; }
      const std::function<HRESULT()> job=[c,dev=native_]{
        c->out=nullptr;
        return dev->CreatePipelineState(&c->desc,c->iid,&c->out);
      };
      uint32_t stag = 0;
      const bool dx_high=trt_one_s::OneSStream::native_tags(*d,&stag,1)>0;
      if(dx_high && trt_one_s::native_abort.load(std::memory_order_relaxed)){
        stream_abort_skip=true;
        return DXGI_ERROR_UNSUPPORTED;
      }
      trt_one_s::NativeCompileHold gate(dx_high);
      if(dx_high && (!gate.held || trt_one_s::native_abort.load(std::memory_order_relaxed))){
        stream_abort_skip=true;
        return DXGI_ERROR_UNSUPPORTED;
      }
      bool to=false, seh=false, peer=false;
      const HRESULT r=on_big_stack(job,stag,0,false,&to,false,dx_high,&seh,&peer);
      if(seh)stream_seh=true;
      if(peer)stream_peer_abort=true;
      if(to)stream_timeout=true;
      if(!to && ppPipelineState)*ppPipelineState=c->out;
      return r;
    };
    auto create=[&]()->HRESULT {
      // Serialize with the [device+0x224] shader-model toggle: a stream PSO
      // created while another thread holds the unique lock can otherwise be
      // routed by D3D12Core to newbe (SM6) with SM5.1 bytecode.
      std::shared_lock<std::shared_mutex> sm_lk(pso_sm_mu_);
      std::unique_lock<std::mutex> pso_lock(pso_create_, std::defer_lock);
      if(!trt_sm51_parallel_pso)pso_lock.lock();
      if(!pso_cache)return native_stream(pDesc);
      return trt_one_s::pso_cached_create_stream(trt_dev_sm_read(native_),*active_stream,native_,riid,ppPipelineState,pso_cache,
        [&](const D3D12_PIPELINE_STATE_STREAM_DESC* d){return native_stream(d);});
    };
    HRESULT hr=indexed_?receipts_.create(this,pDesc,stream.supplied,riid,ppPipelineState,create):create();
    if(FAILED(hr) && ppPipelineState)*ppPipelineState=nullptr;
    if(FAILED(hr) && translate_ && native_mode>=1 && stream_native && orig_stream && !device_lost_before){
      const HRESULT removed=native_->GetDeviceRemovedReason();
      const bool peer=stream_abort_skip||stream_peer_abort;
      const char* why=peer?"abort":(stream_timeout?"timeout":(FAILED(removed)?"device-lost":(stream_seh?"seh":"fail")));
      if(!peer)
        for(unsigned i=0;i<native_tag_count;++i)
          trt_one_s::native_blacklist_persist(native_tags_buf[i],why);
      const uint32_t ta=native_tag_count?native_tags_buf[0]:0;
      const uint32_t tb=native_tag_count>1?native_tags_buf[1]:0;
      trt_one_s::native_log_fail(0xff,ta,0,hr,removed,why);
      if(removed==S_OK && trt_one_s::native_fallback){
        bool ch2=false;
        const HRESULT s2=stream_fb.translate(*orig_stream,ch2,indexed_,true);
        if(SUCCEEDED(s2) && ch2){
          pDesc=&stream_fb.desc;
          active_stream=&stream_fb;
          stream_timeout=false;
          ++trt_one_s::gpu.stream_hits;
          const HRESULT hr2=indexed_? receipts_.create(this,pDesc,D3D12_CACHED_PIPELINE_STATE{},riid,ppPipelineState,create):create();
          trt_one_s::native_log_fallback(SUCCEEDED(hr2),2,ta,tb,hr2,why);
          hr=hr2;
          if(FAILED(hr) && ppPipelineState)*ppPipelineState=nullptr;
        } else {
          trt_one_s::native_log_fallback(false,2,ta,tb,s2,"catalog-convert");
        }
      }
    }
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreatePipelineState hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    note(trt_one_s::GpuStats::stream,hr);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE OpenExistingHeapFromAddress(const void *pAddress, REFIID riid, void **ppvHeap) override {
    const HRESULT hr=native_->OpenExistingHeapFromAddress(pAddress,riid,ppvHeap);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: OpenExistingHeapFromAddress hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE OpenExistingHeapFromFileMapping(HANDLE hFileMapping, REFIID riid, void **ppvHeap) override {
    const HRESULT hr=native_->OpenExistingHeapFromFileMapping(hFileMapping,riid,ppvHeap);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: OpenExistingHeapFromFileMapping hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE EnqueueMakeResident(D3D12_RESIDENCY_FLAGS Flags, UINT NumObjects, ID3D12Pageable *const *ppObjects, ID3D12Fence *pFenceToSignal, UINT64 FenceValueToSignal) override {
    std::vector<ID3D12Pageable*> storage;
    if(defer_) {
      const auto status=OneSHeap::pageables(NumObjects,ppObjects,storage,"EnqueueMakeResident");
      if(FAILED(status))return status;
    }
    if(indexed_){
      const auto status=trt_one_s::objects::pageables(NumObjects,ppObjects,storage);
      if(FAILED(status))return status;
    }
    const HRESULT hr=native_->EnqueueMakeResident(Flags,NumObjects,ppObjects,pFenceToSignal,FenceValueToSignal);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: EnqueueMakeResident hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateCommandList1(UINT nodeMask, D3D12_COMMAND_LIST_TYPE type, D3D12_COMMAND_LIST_FLAGS flags, REFIID riid, void **ppCommandList) override {
    Check observe(this,Metric::create_list);
    HRESULT hr=native_->CreateCommandList1(nodeMask,type,flags,riid,ppCommandList);
    if(indexed_ && type<=D3D12_COMMAND_LIST_TYPE_COPY && hr==S_OK && ppCommandList && *ppCommandList)
      hr=trt_one_s::objects::List::wrapBound(this,riid,ppCommandList,minimum_,nullptr);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateCommandList1 hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    note(trt_one_s::GpuStats::create_list,hr);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession(const D3D12_PROTECTED_RESOURCE_SESSION_DESC *pDesc, REFIID riid, void **ppSession) override {
    const HRESULT hr=native_->CreateProtectedResourceSession(pDesc,riid,ppSession);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateProtectedResourceSession hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateCommittedResource1(const D3D12_HEAP_PROPERTIES *pHeapProperties, D3D12_HEAP_FLAGS HeapFlags, const D3D12_RESOURCE_DESC *pDesc, D3D12_RESOURCE_STATES InitialResourceState, const D3D12_CLEAR_VALUE *pOptimizedClearValue, ID3D12ProtectedResourceSession *pProtectedSession, REFIID riidResource, void **ppvResource) override {
    Check observe(this,Metric::committed);
    if(pHeapProperties)fix_buffer(pHeapProperties->Type,pDesc,InitialResourceState,&HeapFlags);
    const HRESULT hr=native_->CreateCommittedResource1(pHeapProperties,HeapFlags,pDesc,InitialResourceState,pOptimizedClearValue,pProtectedSession,riidResource,ppvResource);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateCommittedResource1 hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    else trace_committed_ok("CreateCommittedResource1",pDesc,hr);
    note(trt_one_s::GpuStats::committed,hr);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateHeap1(const D3D12_HEAP_DESC *pDesc, ID3D12ProtectedResourceSession *pProtectedSession, REFIID riid, void **ppvHeap) override {
    Check observe(this,Metric::heap);
    if(!pProtectedSession && OneSHeap::accepts_upload(pDesc,riid,ppvHeap)){
      if(defer_ && staging_.try_upload(native_,pDesc,riid,ppvHeap)) {
        if(portable_){
          auto& gpu=trt_one_s::gpu;
          gpu.upload_mib=UINT(pDesc->SizeInBytes>>20);
          ++gpu.upload_count;
          gpu.upload_stage=2;
        }
        trace12_heap("MappedHeap1",pDesc,ppvHeap,S_OK);
        heap_result(pDesc,S_OK,false,true);
        return S_OK;
      }
      if(portable_){
        auto& gpu=trt_one_s::gpu;
        gpu.upload_mib=UINT(pDesc->SizeInBytes>>20);
        if(gpu.upload_count==0)gpu.upload_stage=1;
        trt_core_log("one-local: committed upload begin");
        const auto hr=OneSHeap::dedicated(this,native_,pDesc,riid,ppvHeap);
        if(SUCCEEDED(hr)){++gpu.upload_count;gpu.upload_stage=2;}
        else gpu.upload_hr=hr;
        heap_result(pDesc,hr,false);
        trace12_heap("CommittedUpload",pDesc,ppvHeap,hr);
        return hr;
      }
    }
    if(defer_ && !portable_ && !pProtectedSession && staging_.try_upload(native_,pDesc,riid,ppvHeap)) {
      trace12_heap("MappedHeap1",pDesc,ppvHeap,S_OK);
      heap_result(pDesc,S_OK,false,true);
      return S_OK;
    }
    const bool deferred=defer_ && !pProtectedSession && OneSHeap::eligible(pDesc,riid,ppvHeap);
    const HRESULT hr=deferred
        ?OneSHeap::create(this,native_,pDesc,riid,ppvHeap,true)
        :native_->CreateHeap1(pDesc,pProtectedSession,riid,ppvHeap);
    trace12_heap("CreateHeap1",pDesc,ppvHeap,hr);
    heap_result(pDesc,hr,deferred);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateReservedResource1(const D3D12_RESOURCE_DESC *pDesc, D3D12_RESOURCE_STATES InitialState, const D3D12_CLEAR_VALUE *pOptimizedClearValue, ID3D12ProtectedResourceSession *pProtectedSession, REFIID riid, void **ppvResource) override {
    const HRESULT hr=native_->CreateReservedResource1(pDesc,InitialState,pOptimizedClearValue,pProtectedSession,riid,ppvResource);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateReservedResource1 hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo1(UINT visibleMask, UINT numResourceDescs, const D3D12_RESOURCE_DESC *pResourceDescs, D3D12_RESOURCE_ALLOCATION_INFO1 *pResourceAllocationInfo1) override {
    Check observe(this,Metric::allocation);
    return native_->GetResourceAllocationInfo1(visibleMask,numResourceDescs,pResourceDescs,pResourceAllocationInfo1);
  }
  HRESULT STDMETHODCALLTYPE CreateLifetimeTracker(ID3D12LifetimeOwner *pOwner, REFIID riid, void **ppvTracker) override {
    const HRESULT hr=native_->CreateLifetimeTracker(pOwner,riid,ppvTracker);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateLifetimeTracker hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  void STDMETHODCALLTYPE RemoveDevice() override {
    return native_->RemoveDevice();
  }
  HRESULT STDMETHODCALLTYPE EnumerateMetaCommands(UINT *pNumMetaCommands, D3D12_META_COMMAND_DESC *pDescs) override {
    const HRESULT hr=native_->EnumerateMetaCommands(pNumMetaCommands,pDescs);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: EnumerateMetaCommands hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE EnumerateMetaCommandParameters(REFGUID CommandId, D3D12_META_COMMAND_PARAMETER_STAGE Stage, UINT *pTotalStructureSizeInBytes, UINT *pParameterCount, D3D12_META_COMMAND_PARAMETER_DESC *pParameterDescs) override {
    const HRESULT hr=native_->EnumerateMetaCommandParameters(CommandId,Stage,pTotalStructureSizeInBytes,pParameterCount,pParameterDescs);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: EnumerateMetaCommandParameters hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateMetaCommand(REFGUID CommandId, UINT NodeMask, const void *pCreationParametersData, SIZE_T CreationParametersDataSizeInBytes, REFIID riid, void **ppMetaCommand) override {
    const HRESULT hr=native_->CreateMetaCommand(CommandId,NodeMask,pCreationParametersData,CreationParametersDataSizeInBytes,riid,ppMetaCommand);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateMetaCommand hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateStateObject(const D3D12_STATE_OBJECT_DESC *pDesc, REFIID riid, void **ppStateObject) override {
    const HRESULT hr=native_->CreateStateObject(pDesc,riid,ppStateObject);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateStateObject hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  void STDMETHODCALLTYPE GetRaytracingAccelerationStructurePrebuildInfo(const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS *pDesc, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO *pInfo) override {
    return native_->GetRaytracingAccelerationStructurePrebuildInfo(pDesc,pInfo);
  }
  D3D12_DRIVER_MATCHING_IDENTIFIER_STATUS STDMETHODCALLTYPE CheckDriverMatchingIdentifier(D3D12_SERIALIZED_DATA_TYPE SerializedDataType, const D3D12_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER *pIdentifierToCheck) override {
    return native_->CheckDriverMatchingIdentifier(SerializedDataType,pIdentifierToCheck);
  }
  HRESULT STDMETHODCALLTYPE SetBackgroundProcessingMode(D3D12_BACKGROUND_PROCESSING_MODE Mode, D3D12_MEASUREMENTS_ACTION MeasurementsAction, HANDLE hEventToSignalUponCompletion, BOOL *pbFurtherMeasurementsDesired) override {
    const HRESULT hr=native_->SetBackgroundProcessingMode(Mode,MeasurementsAction,hEventToSignalUponCompletion,pbFurtherMeasurementsDesired);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: SetBackgroundProcessingMode hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE AddToStateObject(const D3D12_STATE_OBJECT_DESC *pAddition, ID3D12StateObject *pStateObjectToGrowFrom, REFIID riid, void **ppNewStateObject) override {
    const HRESULT hr=native_->AddToStateObject(pAddition,pStateObjectToGrowFrom,riid,ppNewStateObject);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: AddToStateObject hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession1(const D3D12_PROTECTED_RESOURCE_SESSION_DESC1 *pDesc, REFIID riid, void **ppSession) override {
    const HRESULT hr=native_->CreateProtectedResourceSession1(pDesc,riid,ppSession);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateProtectedResourceSession1 hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo2(UINT visibleMask, UINT numResourceDescs, const D3D12_RESOURCE_DESC1 *pResourceDescs, D3D12_RESOURCE_ALLOCATION_INFO1 *pResourceAllocationInfo1) override {
    Check observe(this,Metric::allocation);
    return native_->GetResourceAllocationInfo2(visibleMask,numResourceDescs,pResourceDescs,pResourceAllocationInfo1);
  }
  HRESULT STDMETHODCALLTYPE CreateCommittedResource2(const D3D12_HEAP_PROPERTIES *pHeapProperties, D3D12_HEAP_FLAGS HeapFlags, const D3D12_RESOURCE_DESC1 *pDesc, D3D12_RESOURCE_STATES InitialResourceState, const D3D12_CLEAR_VALUE *pOptimizedClearValue, ID3D12ProtectedResourceSession *pProtectedSession, REFIID riidResource, void **ppvResource) override {
    Check observe(this,Metric::committed);
    if(pHeapProperties)fix_buffer(pHeapProperties->Type,pDesc,InitialResourceState,&HeapFlags);
    const HRESULT hr=native_->CreateCommittedResource2(pHeapProperties,HeapFlags,pDesc,InitialResourceState,pOptimizedClearValue,pProtectedSession,riidResource,ppvResource);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateCommittedResource2 hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    else trace_committed_ok("CreateCommittedResource2",pDesc,hr);
    note(trt_one_s::GpuStats::committed,hr);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreatePlacedResource1(ID3D12Heap *pHeap, UINT64 HeapOffset, const D3D12_RESOURCE_DESC1 *pDesc, D3D12_RESOURCE_STATES InitialState, const D3D12_CLEAR_VALUE *pOptimizedClearValue, REFIID riid, void **ppvResource) override {
    Check observe(this,Metric::placed);
    if(portable_){
      auto* proxy=OneSHeap::find(pHeap);
      if(proxy && proxy->dedicated_upload()){
        auto& gpu=trt_one_s::gpu;
        gpu.upload_stage=3;
        fix_buffer(D3D12_HEAP_TYPE_UPLOAD,pDesc,InitialState);
        const auto hr=proxy->bind_upload(HeapOffset,pDesc,InitialState,pOptimizedClearValue,riid,ppvResource);
        if(hr==S_OK){++gpu.upload_bound;gpu.upload_stage=4;}
        else if(FAILED(hr)){gpu.upload_hr=hr;gpu.heap_error=hr;}
        note(Metric::placed,hr);
        return hr;
      }
    }
    if(defer_ && pHeap && pDesc) {
      if(auto* proxy=OneSHeap::find(pHeap);
         proxy && proxy->wants_virtual_place(OneSHeap::defer_place_mode(),
             pDesc->Dimension==D3D12_RESOURCE_DIMENSION_BUFFER)) {
        D3D12_RESOURCE_STATES state=InitialState;
        if(translate_)fix_buffer(proxy->heap_properties().Type,pDesc,state);
        const HRESULT vh=proxy->virtual_committed(native_,HeapOffset,pDesc,state,
            pOptimizedClearValue,riid,ppvResource);
        if(vh==S_OK) {
          auto& gpu=trt_one_s::gpu;
          gpu.placed_virtual=OneSHeap::virtual_places();
          gpu.placed_virtual_mib=static_cast<uint32_t>(OneSHeap::virtual_bytes()>>20);
          gpu.place_pool_mib=static_cast<uint32_t>(OneSHeap::virtual_heap_bytes()>>20);
          note(Metric::placed,vh);
          return vh;
        }
        if(vh==E_OUTOFMEMORY) {
          if(ppvResource)*ppvResource=nullptr;
          note(Metric::placed,vh);
          return vh;
        }
      }
    }
    if(defer_) {
      const auto status=OneSHeap::unwrap(pHeap,HeapOffset,pDesc?pDesc->Width:0);
      if(FAILED(status)){
        if(ppvResource)*ppvResource=nullptr;
        if(local())trt_one_s::gpu.heap_error=status;
        note(trt_one_s::GpuStats::placed,status);
        return status;
      }
    }
    const bool staged_upload=portable_ && pDesc && pDesc->Dimension==D3D12_RESOURCE_DIMENSION_BUFFER &&
        pDesc->Width==OneSHeap::dedicated_bytes && OneSStaging::mapped(pHeap);
    if(staged_upload)trt_one_s::gpu.upload_stage=3;
    D3D12_RESOURCE_DESC1 replacement{};
    if(translate_ && pHeap)fix_buffer(pHeap->GetDesc().Properties.Type,pDesc,InitialState);
    if(defer_ || portable_)OneSStaging::placement(pHeap,pDesc,replacement);
    const HRESULT hr=native_->CreatePlacedResource1(pHeap,HeapOffset,pDesc,InitialState,pOptimizedClearValue,riid,ppvResource);
    if(staged_upload) {
      if(SUCCEEDED(hr)){++trt_one_s::gpu.upload_bound;trt_one_s::gpu.upload_stage=4;}
      else if(FAILED(hr)){trt_one_s::gpu.upload_hr=hr;trt_one_s::gpu.heap_error=hr;}
    }
    if(defer_ && pDesc && pDesc->Dimension==D3D12_RESOURCE_DIMENSION_BUFFER && pDesc->Width>=(64ull<<20)) {
      char m[184];
      snprintf(m,sizeof(m),"gpu-test: buffer at=%llu bytes=%llu state=%x flags=%x hr=%08lx",
        HeapOffset,pDesc->Width,(UINT)InitialState,(UINT)pDesc->Flags,(unsigned long)hr);
      trt_core_log(m);
    }
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreatePlacedResource1 hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    note(trt_one_s::GpuStats::placed,hr);
    return hr;
  }
  void STDMETHODCALLTYPE CreateSamplerFeedbackUnorderedAccessView(ID3D12Resource *pTargetedResource, ID3D12Resource *pFeedbackResource, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) override {
    return native_->CreateSamplerFeedbackUnorderedAccessView(pTargetedResource,pFeedbackResource,DestDescriptor);
  }
  void STDMETHODCALLTYPE GetCopyableFootprints1(const D3D12_RESOURCE_DESC1 *pResourceDesc, UINT FirstSubresource, UINT NumSubresources, UINT64 BaseOffset, D3D12_PLACED_SUBRESOURCE_FOOTPRINT *pLayouts, UINT *pNumRows, UINT64 *pRowSizeInBytes, UINT64 *pTotalBytes) override {
    return native_->GetCopyableFootprints1(pResourceDesc,FirstSubresource,NumSubresources,BaseOffset,pLayouts,pNumRows,pRowSizeInBytes,pTotalBytes);
  }
  HRESULT STDMETHODCALLTYPE CreateShaderCacheSession(const D3D12_SHADER_CACHE_SESSION_DESC *pDesc, REFIID riid, void **ppvSession) override {
    const HRESULT hr=native_->CreateShaderCacheSession(pDesc,riid,ppvSession);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateShaderCacheSession hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE ShaderCacheControl(D3D12_SHADER_CACHE_KIND_FLAGS Kinds, D3D12_SHADER_CACHE_CONTROL_FLAGS Control) override {
    const HRESULT hr=native_->ShaderCacheControl(Kinds,Control);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: ShaderCacheControl hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    return hr;
  }
  HRESULT STDMETHODCALLTYPE CreateCommandQueue1(const D3D12_COMMAND_QUEUE_DESC *pDesc, REFIID CreatorID, REFIID riid, void **ppCommandQueue) override {
    Check observe(this,Metric::queue);
    HRESULT hr=native_->CreateCommandQueue1(pDesc,CreatorID,riid,ppCommandQueue);
    if(indexed_ && hr==S_OK && ppCommandQueue && *ppCommandQueue)
      hr=trt_one_s::objects::Queue::wrap(this,riid,ppCommandQueue);
    if (FAILED(hr)) {char m[128];snprintf(m,sizeof(m),"gpu-test: CreateCommandQueue1 hr=0x%08lx",(unsigned long)hr);trt_core_log(m);}
    note(trt_one_s::GpuStats::queue,hr);
    return hr;
  }
};
} // anonymous namespace
