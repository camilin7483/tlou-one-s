#pragma once
#include <array>
#include <atomic>
#include <mutex>
namespace trt_one_s::objects {
// Los comandos no retienen referencias. El dispositivo conserva las dos PSO.
class MinimumPairs {
  struct Entry { ID3D12PipelineState* low{}; ID3D12PipelineState* high{}; };
  std::array<Entry,32> items_{};
  std::atomic<unsigned> count_{0};
  std::mutex mutex_;
public:
  ~MinimumPairs(){clear();}
  void clear(){
    for(unsigned i=0,n=count_.exchange(0);i<n;++i){
      items_[i].low->Release();items_[i].high->Release();
    }
  }
  ID3D12PipelineState* find(ID3D12PipelineState* low)const{
    if(low)for(unsigned i=0,n=count_.load();i<n;++i)
      if(items_[i].low==low)return items_[i].high;
    return nullptr;
  }
  HRESULT attach(ID3D12PipelineState* low,ID3D12PipelineState* high){
    if(!low||!high||low==high)return E_INVALIDARG;
    std::lock_guard guard(mutex_);
    if(find(low))return S_OK;
    unsigned n=count_.load();
    if(n==items_.size())return E_OUTOFMEMORY;
    low->AddRef();high->AddRef();items_[n]={low,high};count_.store(n+1);
    return S_OK;
  }
};
inline constexpr GUID dispatchOnlyId={0x1c7d42a7,0xfa17,0x47cf,{0x81,0xd1,0x62,0xb3,0x1f,0x25,0xb6,0x52}};
inline bool pureDispatch(ID3D12CommandSignature* sig){
  UINT v=0,size=sizeof(v);
  return sig && sig->GetPrivateData(dispatchOnlyId,&size,&v)==S_OK && size==sizeof(v) && v==1;
}
struct MinimumBinding {
  MinimumPairs* pairs{};
  ID3D12PipelineState *low{},*high{};
  bool rejected=false;
  void bind(ID3D12PipelineState* p){
    low=p;high=pairs?pairs->find(p):nullptr;
  }
  template<class F> void record(ID3D12GraphicsCommandList* list,bool allowed,F run){
    if(!high){run();return;}
    if(!allowed||list->GetType()==D3D12_COMMAND_LIST_TYPE_BUNDLE){
      rejected=true;
      trt_core_log("one-local: split64 unsupported command, list rejected");
      return;
    }
    D3D12_RESOURCE_BARRIER order{};
    order.Type=D3D12_RESOURCE_BARRIER_TYPE_UAV;
    list->SetPipelineState(high);
    run();
    list->ResourceBarrier(1,&order);
    list->SetPipelineState(low);
    run();
    static std::atomic<bool> first{};
    if(!first.exchange(true))trt_core_log("one-local: split64 double dispatch recorded");
  }
};
}
