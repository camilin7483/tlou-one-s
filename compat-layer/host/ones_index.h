#pragma once
// The retail One S reports LIBRARY but can lose the D3D12 device even on an
// empty CreatePipelineLibrary. Keep a bounded recipe index in the bridge.
// Store/load ordinary PSOs, never an opaque driver library. No shaders, native
// pointers, object names or executable data are accepted from an index file.
#include <array>
#include <map>
#include <mutex>
#include <memory>
#include <type_traits>
#include <bcrypt.h>

namespace trt_one_s {
using IndexKey=std::array<unsigned char,32>;
inline constexpr GUID recipeId={0x93b40f13,0x2e21,0x4ca2,{0x9e,0x61,0x5f,0x93,0x82,0xba,0xe5,0x87}};
inline constexpr GUID rootId={0x7bdf0618,0x0f16,0x4388,{0xa5,0xb2,0xce,0x67,0x08,0x5a,0xb7,0x47}};

struct IndexHash {
  BCRYPT_HASH_HANDLE hash{};
  bool ok{};
  struct Provider {
    BCRYPT_ALG_HANDLE h{};
    Provider(){if(BCryptOpenAlgorithmProvider(&h,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0)h=nullptr;}
    ~Provider(){if(h)BCryptCloseAlgorithmProvider(h,0);}
  };
  IndexHash(){
    static Provider alg;
    ok=alg.h && BCryptCreateHash(alg.h,&hash,nullptr,0,nullptr,0,0)>=0;
  }
  ~IndexHash(){if(hash)BCryptDestroyHash(hash);}
  IndexHash(const IndexHash&)=delete;
  void add(const void* data,size_t len){
    if(!len || !ok)return;
    ok=data && len<=0xffffffffu &&
       BCryptHashData(hash,(PUCHAR)const_cast<void*>(data),static_cast<ULONG>(len),0)>=0;
  }
  template<class T> void scalar(const T& value){add(&value,sizeof(value));}
  void string(const char* s){
    if(!s){ok=false;return;}
    size_t n=0;while(n<4096 && s[n])++n;
    if(n==4096){ok=false;return;}
    add(s,n+1);
  }
  bool finish(IndexKey& key){return ok && BCryptFinishHash(hash,key.data(),32,0)>=0;}
};

struct IndexRecipe:IndexHash {
  static bool read(ID3D12Object* obj,REFGUID tag,IndexKey& out){
    UINT n=32;
    return obj && SUCCEEDED(obj->GetPrivateData(tag,&n,out.data())) && n==32;
  }
  void root(ID3D12RootSignature* sig){
    IndexKey k{};
    scalar(static_cast<UINT>(sig!=nullptr));
    if(sig && !read(sig,rootId,k)){ok=false;return;}
    scalar(k);
  }
  void shader(const D3D12_SHADER_BYTECODE& code){
    scalar(code.BytecodeLength);
    if(code.BytecodeLength>(64u<<20)){ok=false;return;}
    add(code.pShaderBytecode,code.BytecodeLength);
  }
  void input(const D3D12_INPUT_LAYOUT_DESC& layout){
    scalar(layout.NumElements);
    if(layout.NumElements>32 || (layout.NumElements && !layout.pInputElementDescs)){ok=false;return;}
    for(UINT i=0;i<layout.NumElements;++i){
      const auto& e=layout.pInputElementDescs[i];
      string(e.SemanticName);scalar(e.SemanticIndex);scalar(e.Format);scalar(e.InputSlot);
      scalar(e.AlignedByteOffset);scalar(e.InputSlotClass);scalar(e.InstanceDataStepRate);
    }
  }
  void output(const D3D12_STREAM_OUTPUT_DESC& so){
    scalar(so.NumEntries);scalar(so.NumStrides);scalar(so.RasterizedStream);
    if(so.NumEntries>512 || so.NumStrides>4 || (so.NumEntries && !so.pSODeclaration) ||
       (so.NumStrides && !so.pBufferStrides)){ok=false;return;}
    add(so.pBufferStrides,sizeof(UINT)*so.NumStrides);
    for(UINT i=0;i<so.NumEntries;++i){
      const auto& v=so.pSODeclaration[i];
      scalar(v.Stream);scalar(static_cast<UINT>(v.SemanticName!=nullptr));
      if(v.SemanticName)string(v.SemanticName);
      scalar(v.SemanticIndex);scalar(v.StartComponent);scalar(v.ComponentCount);scalar(v.OutputSlot);
    }
  }
  void blend(const D3D12_BLEND_DESC& d){
    scalar(d.AlphaToCoverageEnable);scalar(d.IndependentBlendEnable);
    for(auto& v:d.RenderTarget){
      scalar(v.BlendEnable);scalar(v.LogicOpEnable);scalar(v.SrcBlend);scalar(v.DestBlend);scalar(v.BlendOp);
      scalar(v.SrcBlendAlpha);scalar(v.DestBlendAlpha);scalar(v.BlendOpAlpha);scalar(v.LogicOp);
      scalar(v.RenderTargetWriteMask);
    }
  }
  template<class D> void depth(const D& d){
    scalar(d.DepthEnable);scalar(d.DepthWriteMask);scalar(d.DepthFunc);scalar(d.StencilEnable);
    if constexpr(requires{d.StencilReadMask;}){scalar(d.StencilReadMask);scalar(d.StencilWriteMask);}
    auto face=[&](const auto& v){
      scalar(v.StencilFailOp);scalar(v.StencilDepthFailOp);scalar(v.StencilPassOp);scalar(v.StencilFunc);
      if constexpr(requires{v.StencilReadMask;}){scalar(v.StencilReadMask);scalar(v.StencilWriteMask);}
    };
    face(d.FrontFace);face(d.BackFace);
    if constexpr(requires{d.DepthBoundsTestEnable;})scalar(d.DepthBoundsTestEnable);
  }
  void recipe(const D3D12_COMPUTE_PIPELINE_STATE_DESC& d){
    scalar(1u);root(d.pRootSignature);shader(d.CS);scalar(d.NodeMask);scalar(d.Flags);
  }
  void recipe(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d){
    scalar(2u);root(d.pRootSignature);shader(d.VS);shader(d.PS);shader(d.DS);shader(d.HS);shader(d.GS);
    output(d.StreamOutput);blend(d.BlendState);scalar(d.SampleMask);scalar(d.RasterizerState);
    depth(d.DepthStencilState);input(d.InputLayout);scalar(d.IBStripCutValue);
    scalar(d.PrimitiveTopologyType);scalar(d.NumRenderTargets);
    if(d.NumRenderTargets>8){ok=false;return;}
    add(d.RTVFormats,d.NumRenderTargets*sizeof(DXGI_FORMAT));scalar(d.DSVFormat);scalar(d.SampleDesc);
    scalar(d.NodeMask);scalar(d.Flags);
  }
  template<typename T> static T value(const unsigned char* p) {
    T v;std::memcpy(&v,p+offsetof(OneSSubobject<T>,value),sizeof(v));return v;
  }
  void recipe(const D3D12_PIPELINE_STATE_STREAM_DESC& d){
    // Ignore cached blobs. A compute-only stream has the same key as its
    // typed equivalent. Canonical order permits reordered stream fields.
    if(!d.pPipelineStateSubobjectStream || !d.SizeInBytes || d.SizeInBytes>4096 ||
       (uintptr_t)d.pPipelineStateSubobjectStream%alignof(void*)){ok=false;return;}
    const unsigned char* entries[32]{};
    bool compute=true;
    D3D12_COMPUTE_PIPELINE_STATE_DESC cs{};
    for(size_t pos=0;pos<d.SizeInBytes;){
      if(d.SizeInBytes-pos<sizeof(UINT)){ok=false;return;}
      auto ptr=static_cast<const unsigned char*>(d.pPipelineStateSubobjectStream)+pos;
      unsigned tag;std::memcpy(&tag,ptr,sizeof(tag));
      const size_t len=OneSStream::size(tag);
      if(tag>=32 || !len || len>d.SizeInBytes-pos || entries[tag]){ok=false;return;}
      pos+=len;entries[tag]=ptr;
      switch(tag){
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE:cs.pRootSignature=value<ID3D12RootSignature*>(ptr);break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS:cs.CS=value<D3D12_SHADER_BYTECODE>(ptr);break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK:cs.NodeMask=value<UINT>(ptr);break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS:cs.Flags=value<D3D12_PIPELINE_STATE_FLAGS>(ptr);break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO:break;
        default:compute=false;break;
      }
    }
    if(compute && cs.CS.BytecodeLength){recipe(cs);return;}
    scalar(3u);
    for(unsigned k=0;k<32;++k){
      const auto ptr=entries[k]; if(!ptr || k==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO)continue;
      scalar(k);
      if(k>=D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS && k<=D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS){
        shader(value<D3D12_SHADER_BYTECODE>(ptr));continue;
      }
      switch(k){
#define TRT_INDEX_CASE(TAG,F,T) case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_##TAG:F(value<T>(ptr));break;
        TRT_INDEX_CASE(ROOT_SIGNATURE,root,ID3D12RootSignature*)
        TRT_INDEX_CASE(INPUT_LAYOUT,input,D3D12_INPUT_LAYOUT_DESC)
        TRT_INDEX_CASE(STREAM_OUTPUT,output,D3D12_STREAM_OUTPUT_DESC)
        TRT_INDEX_CASE(BLEND,blend,D3D12_BLEND_DESC)
        TRT_INDEX_CASE(DEPTH_STENCIL,depth,D3D12_DEPTH_STENCIL_DESC)
        TRT_INDEX_CASE(DEPTH_STENCIL1,depth,D3D12_DEPTH_STENCIL_DESC1)
        TRT_INDEX_CASE(DEPTH_STENCIL2,depth,D3D12_DEPTH_STENCIL_DESC2)
        TRT_INDEX_CASE(SAMPLE_MASK,scalar,UINT)
        TRT_INDEX_CASE(RASTERIZER,scalar,D3D12_RASTERIZER_DESC)
        TRT_INDEX_CASE(RASTERIZER1,scalar,D3D12_RASTERIZER_DESC1)
        TRT_INDEX_CASE(RASTERIZER2,scalar,D3D12_RASTERIZER_DESC2)
        TRT_INDEX_CASE(IB_STRIP_CUT_VALUE,scalar,D3D12_INDEX_BUFFER_STRIP_CUT_VALUE)
        TRT_INDEX_CASE(PRIMITIVE_TOPOLOGY,scalar,D3D12_PRIMITIVE_TOPOLOGY_TYPE)
        TRT_INDEX_CASE(DEPTH_STENCIL_FORMAT,scalar,DXGI_FORMAT)
        TRT_INDEX_CASE(SAMPLE_DESC,scalar,DXGI_SAMPLE_DESC)
        TRT_INDEX_CASE(NODE_MASK,scalar,UINT)
        TRT_INDEX_CASE(FLAGS,scalar,D3D12_PIPELINE_STATE_FLAGS)
#undef TRT_INDEX_CASE
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS:{
          auto v=value<D3D12_RT_FORMAT_ARRAY>(ptr);
          if(v.NumRenderTargets>8){ok=false;return;}
          scalar(v.NumRenderTargets);add(v.RTFormats,v.NumRenderTargets*sizeof(DXGI_FORMAT));break;
        }
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING:{
          auto v=value<D3D12_VIEW_INSTANCING_DESC>(ptr);
          if(v.ViewInstanceCount>4){ok=false;return;}
          scalar(v.ViewInstanceCount);scalar(v.Flags);
          add(v.pViewInstanceLocations,v.ViewInstanceCount*sizeof(D3D12_VIEW_INSTANCE_LOCATION));break;
        }
        default:ok=false;return;
      }
    }
  }
  static void tag_root(UINT node,const void* blob,size_t n,REFIID riid,void** out){
    if(!out || !*out || riid!=__uuidof(ID3D12RootSignature))return;
    IndexHash h;IndexKey k{};h.scalar(node);h.add(blob,n);
    auto* sig=static_cast<ID3D12RootSignature*>(*out);
    if(!h.finish(k) || FAILED(sig->SetPrivateData(rootId,32,k.data())))++gpu.cache_tag_fail;
  }
  template<class D> static void tag(const D* d,REFIID riid,void** out){
    if(!d || !out || !*out || riid!=__uuidof(ID3D12PipelineState))return;
    IndexRecipe h;IndexKey k{};h.recipe(*d);
    auto* pso=static_cast<ID3D12PipelineState*>(*out);
    if(!h.finish(k) || FAILED(pso->SetPrivateData(recipeId,32,k.data())))++gpu.cache_tag_fail;
  }
};

// The on-disk payload is a sorted list of 32-byte name and description
// fingerprints. A match is usable only with a live descriptor from the app.
// A cold match goes through the same real translation and creation path.
class IndexLibrary final:public ID3D12PipelineLibrary1 {
  using Table=std::map<IndexKey,IndexKey>;
  static constexpr size_t maxEntries=32768,header=64,entry=64;
  static constexpr unsigned char marker[16]={'T','R','T','-','O','n','e','S','-','P','S','O',1,0,0,0};
  static inline std::atomic<unsigned> resident{0};
  struct Recent {IndexKey key{};ID3D12PipelineState* pso{};};
  Recent recent_[4]{};
  unsigned next_{};
  Table entries_;
  std::mutex mu_;
  std::atomic<ULONG> refs_{1};
  ID3D12Device2* owner_;
  ID3D12Device* native_;
  std::atomic<ID3D12Fence*> metadata_{};
  explicit IndexLibrary(ID3D12Device2* owner,ID3D12Device* native):owner_(owner),native_(native){owner_->AddRef();}
  ~IndexLibrary(){
    for(auto& r:recent_)if(r.pso){r.pso->Release();--resident;}
    if(auto* m=metadata_.load())m->Release();
    owner_->Release();
  }
  ID3D12Fence* metadata(){
    // Use an independent D3D object for the optional private-data methods.
    // No command queues, signals or waits ever use this fence.
    if(auto m=metadata_.load())return m;
    ID3D12Fence* created{};
    if(FAILED(native_->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&created))))return nullptr;
    ID3D12Fence* absent=nullptr;
    if(!metadata_.compare_exchange_strong(absent,created))created->Release();
    return metadata_.load();
  }
  // At most 4 hot states per library and 16 across the process. Release old
  // COM objects after unlocking so their callbacks cannot re-enter the lock.
  void keep(const IndexKey& name,ID3D12PipelineState* pso) {
    ID3D12PipelineState* old=nullptr;
    {
      std::lock_guard lock(mu_);
      for(auto& r:recent_)if(r.pso && r.key==name)return;
      auto& slot=recent_[next_%4u];
      old=slot.pso;
      if(!old && resident.fetch_add(1)>=16u){--resident;return;}
      pso->AddRef();
      slot={name,pso};++next_;
    }
    if(old)old->Release();
  }
  static bool key(LPCWSTR name,IndexKey& k){
    if(!name)return false;
    size_t n=0;
    while(n<4096 && name[n])++n;
    if(n>=4096)return false;
    IndexHash h;h.add(name,n*sizeof(*name));return h.finish(k);
  }
  static bool digest(const unsigned char* p,size_t n,IndexKey& k){
    IndexHash h;h.add(p,32);h.add(p+header,n-header);return h.finish(k);
  }
  HRESULT open(const void* data,size_t n){
    if(!n)return S_OK;
    if(!data)return E_INVALIDARG;
    auto* p=static_cast<const unsigned char*>(data);
    if(n<header || n>header+entry*maxEntries || (n-header)%entry || memcmp(p,marker,16))
      return D3D12_ERROR_DRIVER_VERSION_MISMATCH;
    const auto id=native_->GetAdapterLuid();
    if(memcmp(p+16,&id,8))return D3D12_ERROR_ADAPTER_NOT_FOUND;
    uint64_t count=0;memcpy(&count,p+24,8);
    if(count!=(n-header)/entry)return E_INVALIDARG;
    IndexKey k;
    if(!digest(p,n,k))return E_FAIL;
    if(memcmp(p+32,k.data(),32))return E_INVALIDARG;
    for(size_t at=header;at<n;at+=entry){
      IndexKey name,description;
      memcpy(name.data(),p+at,32);memcpy(description.data(),p+at+32,32);
      if(!entries_.empty() && !(entries_.rbegin()->first<name))return E_INVALIDARG;
      entries_.emplace_hint(entries_.end(),name,description);
    }
    return S_OK;
  }
  static HRESULT miss(){++gpu.cache_miss;return E_INVALIDARG;}
  template<class D,class Fn>
  HRESULT load(LPCWSTR name,const D* source,REFIID riid,void** out,Fn create) {
    if(out)*out=nullptr;
    if(!out || !source || !name)return E_INVALIDARG;
    IndexKey id,stored;
    if(!key(name,id))return E_INVALIDARG;
    {
      std::lock_guard lock(mu_);
      auto it=entries_.find(id);
      if(it==entries_.end())return miss();
      stored=it->second;
    }
    D tmp{};
    OneSStream stream;
    const D* actual=source;
    bool changed=false;
    HRESULT hr;
    if constexpr(std::is_same_v<D,D3D12_PIPELINE_STATE_STREAM_DESC>){
      hr=stream.translate(*source,changed);
      if(changed)actual=&stream.desc;
    }else{
      hr=OneSPipelines::convert(*source,tmp,changed);
      if(changed)actual=&tmp;
    }
    if(FAILED(hr))return OneSPipelines::blocked(hr,out);
    IndexRecipe recipe;IndexKey requested;
    recipe.recipe(*actual);
    if(!recipe.finish(requested) || requested!=stored)return miss();
    ID3D12PipelineState* hot=nullptr;
    {
      std::lock_guard lock(mu_);
      for(auto& r:recent_)if(r.pso && r.key==id){hot=r.pso;hot->AddRef();break;}
    }
    if(hot){
      hr=hot->QueryInterface(riid,out);
      hot->Release();
      if(SUCCEEDED(hr) && *out){++gpu.cache_hot;++gpu.library_hits;}
      return hr;
    }
    // Recreate from the caller's verified description, never from disk bytes.
    ID3D12PipelineState* result=nullptr;
    hr=create(&result);
    if(FAILED(hr) || !result){
      if(result)result->Release();
      if(SUCCEEDED(hr))hr=E_FAIL;
      OneSCache::error(hr);return hr;
    }
    keep(id,result);
    hr=result->QueryInterface(riid,out);
    result->Release();
    if(SUCCEEDED(hr) && *out){++gpu.cache_rebuild;++gpu.library_hits;}
    return hr;
  }
public:
  static HRESULT create(ID3D12Device2* owner,ID3D12Device* native,const void* data,SIZE_T n,REFIID iid,void** out) {
    if(out)*out=nullptr;
    if(iid!=__uuidof(ID3D12PipelineLibrary) && iid!=__uuidof(ID3D12PipelineLibrary1))return E_NOINTERFACE;
    IndexLibrary* result=nullptr;
    HRESULT hr=E_FAIL;
    try{
      result=new IndexLibrary(owner,native);
      hr=result->open(data,n);
    }catch(const std::bad_alloc&){hr=E_OUTOFMEMORY;}catch(...){hr=E_FAIL;}
    if(FAILED(hr) || !out){
      if(result)result->Release();
      if(FAILED(hr) && n)++gpu.cache_skips;
      return FAILED(hr)?hr:S_FALSE;
    }
    *out=static_cast<ID3D12PipelineLibrary1*>(result);
    if(n)++gpu.cache_reopens;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid,void** out) override{
    if(!out)return E_POINTER;
    *out=nullptr;
    if(iid!=__uuidof(IUnknown) && iid!=__uuidof(ID3D12Object) && iid!=__uuidof(ID3D12DeviceChild) &&
       iid!=__uuidof(ID3D12PipelineLibrary) && iid!=__uuidof(ID3D12PipelineLibrary1))return E_NOINTERFACE;
    *out=static_cast<ID3D12PipelineLibrary1*>(this);AddRef();return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override{return ++refs_;}
  ULONG STDMETHODCALLTYPE Release() override{const auto n=--refs_;if(!n)delete this;return n;}
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID id,void** out) override{return owner_->QueryInterface(id,out);}
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID id,UINT* n,void* p) override{
    auto obj=metadata();return obj?obj->GetPrivateData(id,n,p):E_OUTOFMEMORY;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID id,UINT n,const void* p) override{
    auto obj=metadata();return obj?obj->SetPrivateData(id,n,p):E_OUTOFMEMORY;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID id,const IUnknown* p) override{
    auto obj=metadata();return obj?obj->SetPrivateDataInterface(id,p):E_OUTOFMEMORY;
  }
  HRESULT STDMETHODCALLTYPE SetName(LPCWSTR name) override{
    auto obj=metadata();return obj?obj->SetName(name):E_OUTOFMEMORY;
  }
  HRESULT STDMETHODCALLTYPE StorePipeline(LPCWSTR name,ID3D12PipelineState* state) override{
    IndexKey n,desc;
    if(!state || !key(name,n) || !IndexRecipe::read(state,recipeId,desc))return E_INVALIDARG;
    ID3D12Device* device=nullptr;
    if(FAILED(state->GetDevice(IID_PPV_ARGS(&device))) || !device)return E_INVALIDARG;
    const bool match=(device==native_ || device==owner_);
    device->Release();
    if(!match)return E_INVALIDARG;
    try{
      {
        std::lock_guard lock(mu_);
        if(entries_.find(n)!=entries_.end())return E_INVALIDARG;
        if(entries_.size()>=maxEntries)return E_OUTOFMEMORY;
        entries_.emplace(n,desc);
      }
      keep(n,state);++gpu.cache_store;return S_OK;
    }catch(const std::bad_alloc&){return E_OUTOFMEMORY;}catch(...){return E_FAIL;}
  }
  SIZE_T STDMETHODCALLTYPE GetSerializedSize() override{
    std::lock_guard lock(mu_);return header+entry*entries_.size();
  }
  HRESULT STDMETHODCALLTYPE Serialize(void* data,SIZE_T n) override{
    std::lock_guard lock(mu_);
    if(!data || n<header+entry*entries_.size())return E_INVALIDARG;
    auto p=static_cast<unsigned char*>(data);
    const auto id=native_->GetAdapterLuid();
    const uint64_t count=entries_.size();
    memcpy(p,marker,16);memcpy(p+16,&id,8);memcpy(p+24,&count,8);
    size_t pos=header;
    for(auto& [name,desc]:entries_){
      memcpy(p+pos,name.data(),32);memcpy(p+pos+32,desc.data(),32);pos+=entry;
    }
    IndexKey k;
    if(!digest(p,pos,k))return E_FAIL;
    memcpy(p+32,k.data(),32);
    ++gpu.cache_writes;return S_OK;
  }
  HRESULT STDMETHODCALLTYPE LoadGraphicsPipeline(LPCWSTR name,const D3D12_GRAPHICS_PIPELINE_STATE_DESC* d,REFIID id,void** out) override{
    return load(name,d,id,out,[&](auto** p){return owner_->CreateGraphicsPipelineState(d,IID_PPV_ARGS(p));});
  }
  HRESULT STDMETHODCALLTYPE LoadComputePipeline(LPCWSTR name,const D3D12_COMPUTE_PIPELINE_STATE_DESC* d,REFIID id,void** out) override{
    return load(name,d,id,out,[&](auto** p){return owner_->CreateComputePipelineState(d,IID_PPV_ARGS(p));});
  }
  HRESULT STDMETHODCALLTYPE LoadPipeline(LPCWSTR name,const D3D12_PIPELINE_STATE_STREAM_DESC* d,REFIID id,void** out) override{
    return load(name,d,id,out,[&](auto** p){return owner_->CreatePipelineState(d,IID_PPV_ARGS(p));});
  }
};
}
