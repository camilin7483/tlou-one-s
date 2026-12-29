#pragma once
#include <d3dcompiler.h>
// Opt-in, validated upload path. No swap file, system setting or persisted game data.
// The heap opens the section directly and holds the file and section handles
// via SetPrivateDataInterface until released. Delete-on-close removes only our new file.
namespace {
class OneSView final:public IUnknown {
  std::atomic<ULONG> refs_{1};
  void* const data_;
  ~OneSView() {if(data_)VirtualFree(data_,0,MEM_RELEASE);}
 public:
  explicit OneSView(void* data):data_(data){}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override {
    if(!out)return E_POINTER;
    *out=nullptr;
    if(id!=__uuidof(IUnknown))return E_NOINTERFACE;
    *out=static_cast<IUnknown*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override{return ++refs_;}
  ULONG STDMETHODCALLTYPE Release() override {
    ULONG left=--refs_;
    if(!left)delete this;
    return left;
  }
};

struct OneSStaging {
  inline static bool enabled=true;
  std::mutex mutex;
  int supported=0;
  unsigned supplied=0;
  static constexpr UINT64 capacity=992ull<<20;
  static constexpr GUID viewId={0x71e0bf97,0x7b8c,0x4a12,{0x9d,0x4f,0x04,0x32,0xb1,0x81,0xa1,0x95}};
  static bool mapped(ID3D12Heap* h) {
    if(!h)return false;
    IUnknown* owner=nullptr;
    UINT len=sizeof(owner);
    if(FAILED(h->GetPrivateData(viewId,&len,&owner))||!owner)return false;
    owner->Release();
    return true;
  }
  template<class Desc>
  static void placement(ID3D12Heap* h,const Desc*& source,Desc& local) {
    if(!source||source->Dimension!=D3D12_RESOURCE_DIMENSION_BUFFER||
        source->Width!=capacity||!mapped(h))return;
    if((h->GetDesc().Flags&D3D12_HEAP_FLAG_SHARED_CROSS_ADAPTER) &&
        !(source->Flags&D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER)) {
      local=*source;
      local.Flags=static_cast<decltype(local.Flags)>(
          local.Flags|D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER);
      source=&local;
    }
  }
  static HRESULT report(const char* stage,HRESULT hr,UINT64 bytes) {
    char msg[160];
    snprintf(msg,sizeof(msg),"gpu-test: staging %s bytes=%llu hr=%08lx",stage,bytes,(unsigned long)hr);
    trt_core_log(msg);
    return hr;
  }
  static HRESULT open(ID3D12Device9* dev,UINT64 bytes,ID3D12Heap** out,bool verify) {
    *out=nullptr;
    void* base=VirtualAlloc(nullptr,(SIZE_T)bytes,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);
    if(!base)return report("alloc",HRESULT_FROM_WIN32(GetLastError()),bytes);
    ID3D12Heap* h=nullptr;
    // OpenExistingHeapFromAddress wraps a real VirtualAlloc region; the heap
    // keeps the region alive via SetPrivateDataInterface until released.
    HRESULT hr=dev->OpenExistingHeapFromAddress(base,IID_PPV_ARGS(&h));
    if(SUCCEEDED(hr)&&!h)hr=E_UNEXPECTED;
    auto* lifetime=SUCCEEDED(hr)?new(std::nothrow) OneSView(base):nullptr;
    if(SUCCEEDED(hr)&&!lifetime)hr=E_OUTOFMEMORY;
    if(SUCCEEDED(hr))hr=h->SetPrivateDataInterface(viewId,lifetime);
    if(FAILED(hr)) {
      if(h)h->Release();
      if(lifetime)lifetime->Release();
      else VirtualFree(base,0,MEM_RELEASE);
      return report("import",hr,bytes);
    }
    lifetime->Release();
    if(SUCCEEDED(hr)) {
      const auto got=h->GetDesc();
      char msg[168];
      snprintf(msg,sizeof(msg),"gpu-test: mapped heap bytes=%llu type=%u page=%u pool=%u align=%llu flags=%x",
        got.SizeInBytes,got.Properties.Type,got.Properties.CPUPageProperty,got.Properties.MemoryPoolPreference,
        got.Alignment,got.Flags);
      trt_core_log(msg);
      if(got.SizeInBytes!=bytes || (got.Flags&D3D12_HEAP_FLAG_DENY_BUFFERS) ||
          got.Properties.Type==D3D12_HEAP_TYPE_READBACK ||
          got.Properties.CPUPageProperty==D3D12_CPU_PAGE_PROPERTY_NOT_AVAILABLE)hr=E_INVALIDARG;
    }
    const char* stage="open";
    if(SUCCEEDED(hr)&&verify) {
      D3D12_RESOURCE_DESC buffer{};
      buffer.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;
      buffer.Width=bytes;
      buffer.Height=buffer.MipLevels=buffer.DepthOrArraySize=1;
      buffer.SampleDesc.Count=1;
      buffer.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
      if(h->GetDesc().Flags&D3D12_HEAP_FLAG_SHARED_CROSS_ADAPTER)
        buffer.Flags=D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;
      ID3D12Resource* r=nullptr;
      stage="place";
      hr=dev->CreatePlacedResource(h,0,&buffer,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&r));
      if(SUCCEEDED(hr)&&!r)hr=E_UNEXPECTED;
      if(SUCCEEDED(hr)) {
        void* p=nullptr;
        D3D12_RANGE empty{};
        stage="map";
        hr=r->Map(0,&empty,&p);
        if(SUCCEEDED(hr)) {
          stage="roundtrip";
          if(!p || !r->GetGPUVirtualAddress())hr=E_FAIL;
          else {
            auto* data=static_cast<volatile unsigned*>(p);
            data[0]=0x45524f43;
            data[bytes/4-1]=0x5352414d;
            const auto* read=static_cast<volatile const unsigned*>(base);
            if(read[0]!=0x45524f43||read[bytes/4-1]!=0x5352414d)hr=E_FAIL;
          }
          r->Unmap(0,nullptr);
        }
        r->Release();
      }
    }
    if(FAILED(hr)) {if(h)h->Release();}
    else *out=h;
    return report(stage,hr,bytes);
  }
  bool try_upload(ID3D12Device9* dev,const D3D12_HEAP_DESC* d,REFIID iid,void** out) {
    if(!enabled)return false;
    if(!d||!out||d->SizeInBytes!=capacity || d->Alignment!=D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT ||
       d->Properties.Type!=D3D12_HEAP_TYPE_UPLOAD || d->Flags!=D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS ||
       d->Properties.CreationNodeMask>1 || d->Properties.VisibleNodeMask>1 ||
       (iid!=__uuidof(ID3D12Heap) && iid!=__uuidof(ID3D12Heap1)))return false;
    std::lock_guard guard(mutex);
    if(!supported) {
      ID3D12Heap* probe=nullptr;
      const HRESULT test=open(dev,4ull<<20,&probe,true);
      if(probe)probe->Release();
      supported=SUCCEEDED(test)?1:-1;
    }
    if(supported<0||supplied>=2)return false;
    ID3D12Heap* heap=nullptr;
    HRESULT hr=open(dev,d->SizeInBytes,&heap,false);
    if(SUCCEEDED(hr)) {
      hr=heap->QueryInterface(iid,out);
      heap->Release();
    }
    if(FAILED(hr)){supported=-1;return false;}
    ++supplied;
    return true;
  }
};

inline HRESULT ones_retry_root(ID3D12Device9* device,UINT node,const void* source,SIZE_T size,
                               REFIID iid,void** out,HRESULT initial) {
  if(!source || !size || !out || *out || initial!=E_FAIL)return initial;
  // Inspect only the container format that the public DX API expects.
  const auto* ptr=static_cast<const unsigned char*>(source);
  const bool container=size>=32 && memcmp(ptr,"DXBC",4)==0;
  UINT total=0,parts=0;
  if(container) {
    memcpy(&total,ptr+24,4);
    memcpy(&parts,ptr+28,4);
  }
  char meta[160];
  snprintf(meta,sizeof(meta),"gpu-test: root input DXBC=%u size=%llu declared=%u parts=%u ptr=%p",
    container,(unsigned long long)size,total,parts,source);
  trt_core_log(meta);
  if(container) {
    char tags[256]; int n=0;
    n+=snprintf(tags+n,sizeof(tags)-n,"gpu-test: root chunks");
    UINT cnt=parts<8?parts:8;
    const SIZE_T avail=(size>=0x20)?(size-0x20)/4:0;
    if((SIZE_T)cnt>avail)cnt=(UINT)avail;
    for(UINT i=0;i<cnt;i++) {
      UINT off=0; memcpy(&off,ptr+0x20+4*i,4);
      if((SIZE_T)off+8>size) break;
      char t[5]={0}; memcpy(t,ptr+off,4);
      UINT sz=0; memcpy(&sz,ptr+off+4,4);
      n+=snprintf(tags+n,sizeof(tags)-n," %s@%x/%u",t,off,sz);
      if(n>(int)sizeof(tags)-1) n=(int)sizeof(tags)-1;
    }
    trt_core_log(tags);
  }
  const void* use=source; SIZE_T useSize=size;
  if(container&&total==size) {
    ID3DBlob* layout=nullptr;
    const HRESULT part=D3DGetBlobPart(use,useSize,D3D_BLOB_ROOT_SIGNATURE,0,&layout);
    HRESULT placed=initial;
    if(SUCCEEDED(part)&&layout) {
      placed=device->CreateRootSignature(node,layout->GetBufferPointer(),layout->GetBufferSize(),iid,out);
    }
    char note[156];
    snprintf(note,sizeof(note),"gpu-test: root section hr=%08lx length=%llu create=%08lx",
        (unsigned long)part,layout?(unsigned long long)layout->GetBufferSize():0ull,(unsigned long)placed);
    trt_core_log(note);
    if(layout)layout->Release();
    if(SUCCEEDED(placed))return placed;
  }
  ID3D12VersionedRootSignatureDeserializer* parser=nullptr;
  HRESULT decoded=D3D12CreateVersionedRootSignatureDeserializer(use,useSize,IID_PPV_ARGS(&parser));
  HRESULT encoded=E_FAIL, retried=initial;
  UINT ver=0,flags=0,params=0,samplers=0;
  if(SUCCEEDED(decoded)&&parser) {
    const auto* d=parser->GetUnconvertedRootSignatureDesc();
    if(d) {
      ver=(UINT)d->Version;
      if(d->Version==D3D_ROOT_SIGNATURE_VERSION_1_0) {
        flags=d->Desc_1_0.Flags;
        params=d->Desc_1_0.NumParameters;
        samplers=d->Desc_1_0.NumStaticSamplers;
      } else if(d->Version==D3D_ROOT_SIGNATURE_VERSION_1_1) {
        flags=d->Desc_1_1.Flags;
        params=d->Desc_1_1.NumParameters;
        samplers=d->Desc_1_1.NumStaticSamplers;
      }
      ID3DBlob* packed=nullptr;
      encoded=D3D12SerializeVersionedRootSignature(d,&packed,nullptr);
      if(SUCCEEDED(encoded)&&packed) {
        retried=device->CreateRootSignature(node,packed->GetBufferPointer(),packed->GetBufferSize(),iid,out);
        packed->Release();
      }
    }
    parser->Release();
  }
  char line[258];
  snprintf(line,sizeof(line),"gpu-test: root node=%u bytes=%llu version=%u flags=%x parameters=%u samplers=%u decode=%08lx encode=%08lx retry=%08lx",
    node,(unsigned long long)size,ver,flags,params,samplers,(unsigned long)decoded,(unsigned long)encoded,(unsigned long)retried);
  trt_core_log(line);
  return retried;
}
}
