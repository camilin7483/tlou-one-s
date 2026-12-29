#pragma once
#include "ones_dxil.h"
#include "ones_vertex_probe.h"
#include "ones_startup_probe.h"
#include "ones_intro_probe.h"
#include <chrono>
#include <memory>

// Test the platform independently of the guest's adapter selection. Use public
// D3D12 calls and small, original compute shaders. A capability bit or a
// successful pipeline creation is not sufficient proof that execution worked.
namespace {
struct OneSDispatch {
  winrt::com_ptr<ID3D12Device> dev;
  winrt::com_ptr<ID3D12CommandQueue> queue;
  winrt::com_ptr<ID3D12RootSignature> root;
  winrt::com_ptr<ID3D12CommandAllocator> alloc;
  winrt::com_ptr<ID3D12GraphicsCommandList> list;
  winrt::com_ptr<ID3D12PipelineState> pso;
  winrt::com_ptr<ID3D12Resource> result, readback;
  winrt::com_ptr<ID3D12Fence> fence;

  HRESULT execute(const D3D12_SHADER_BYTECODE& code, const char** stage,
                  bool* submitted, unsigned* word) {
    *stage="root";
    D3D12_ROOT_PARAMETER p{};
    p.ParameterType=D3D12_ROOT_PARAMETER_TYPE_UAV;
    p.ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters=1;
    desc.pParameters=&p;
    winrt::com_ptr<ID3DBlob> blob;
    HRESULT hr=::D3D12SerializeRootSignature(&desc,D3D_ROOT_SIGNATURE_VERSION_1,blob.put(),nullptr);
    if (FAILED(hr)) return hr;
    hr=dev->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),
                              __uuidof(ID3D12RootSignature),root.put_void());
    if (FAILED(hr)) return hr;
    *stage="pipeline";
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
    pipeline.pRootSignature=root.get();
    pipeline.CS=code;
    hr=dev->CreateComputePipelineState(&pipeline,__uuidof(ID3D12PipelineState),pso.put_void());
    if(FAILED(hr)) return hr;
    *stage="memory";
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    buffer.Width=256;
    buffer.Height=1;
    buffer.DepthOrArraySize=1;
    buffer.MipLevels=1;
    buffer.SampleDesc.Count=1;
    buffer.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type=D3D12_HEAP_TYPE_DEFAULT;
    heap.CreationNodeMask=heap.VisibleNodeMask=1;
    hr=dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,
           D3D12_RESOURCE_STATE_UNORDERED_ACCESS,nullptr,__uuidof(ID3D12Resource),result.put_void());
    if (FAILED(hr)) return hr;
    heap.Type=D3D12_HEAP_TYPE_READBACK;
    buffer.Flags=D3D12_RESOURCE_FLAG_NONE;
    hr=dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,
           D3D12_RESOURCE_STATE_COPY_DEST,nullptr,__uuidof(ID3D12Resource),readback.put_void());
    if (FAILED(hr)) return hr;
    *stage="queue";
    D3D12_COMMAND_QUEUE_DESC q{};
    q.Type=D3D12_COMMAND_LIST_TYPE_DIRECT;
    hr=dev->CreateCommandQueue(&q,__uuidof(ID3D12CommandQueue),queue.put_void());
    if (FAILED(hr)) return hr;
    hr=dev->CreateCommandAllocator(q.Type,__uuidof(ID3D12CommandAllocator),alloc.put_void());
    if (FAILED(hr)) return hr;
    hr=dev->CreateCommandList(0,q.Type,alloc.get(),pso.get(),__uuidof(ID3D12GraphicsCommandList),list.put_void());
    if (FAILED(hr)) return hr;
    hr=dev->CreateFence(0,D3D12_FENCE_FLAG_NONE,__uuidof(ID3D12Fence),fence.put_void());
    if (FAILED(hr)) return hr;
    *stage="dispatch";
    list->SetComputeRootSignature(root.get());
    list->SetComputeRootUnorderedAccessView(0,result->GetGPUVirtualAddress());
    list->Dispatch(1,1,1);
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource=result.get();
    barrier.Transition.Subresource=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    barrier.Transition.StateAfter=D3D12_RESOURCE_STATE_COPY_SOURCE;
    list->ResourceBarrier(1,&barrier);
    list->CopyBufferRegion(readback.get(),0,result.get(),0,4);
    hr=list->Close();
    if (FAILED(hr)) return hr;
    ID3D12CommandList* lists[]={list.get()};
    queue->ExecuteCommandLists(1,lists);
    *submitted=true;
    hr=queue->Signal(fence.get(),1);
    if (FAILED(hr)) return hr;
    *stage="fence";
    const ULONGLONG limit=GetTickCount64()+3000;
    while (fence->GetCompletedValue()<1 && GetTickCount64()<limit) Sleep(1);
    const auto value=fence->GetCompletedValue();
    if (!value) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    *submitted=false;
    if (value==UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
    *stage="readback";
    void* mapped=nullptr;
    D3D12_RANGE r{0,4}, empty{0,0};
    hr=readback->Map(0,&r,&mapped);
    if (FAILED(hr)) return hr;
    memcpy(word,mapped,4);
    readback->Unmap(0,&empty);
    if (*word!=0x4f4e4553u) return E_FAIL;
    *stage="PASS";
    return S_OK;
  }
};

static void probe_one_s_compute(IDXGIAdapter1* adapter) {
  DXGI_ADAPTER_DESC1 info{};
  if (!adapter || FAILED(adapter->GetDesc1(&info))) return;
  char m[220]{};
  winrt::com_ptr<ID3D12Device> device;
  HRESULT hr=::D3D12CreateDevice(adapter,D3D_FEATURE_LEVEL_12_0,
                                 __uuidof(ID3D12Device),device.put_void());
  auto& diag=trt_one_s::gpu;
  const bool local=trt_one_s::local_gpu.load() &&
    trt_one_s::physical(info.VendorId,info.DeviceId,info.Flags);
  if(local)diag.probe_device_hr=hr;
  if (FAILED(hr)) {
    snprintf(m,sizeof(m),"gpu-test: compute adapter=%04x device hr=%08lx",info.DeviceId,(unsigned long)hr);
    trt_core_log(m);
    return;
  }
  // Preserve resources of a submission that times out, until the process
  // shuts down. A pending GPU command must not access released memory.
  static std::unique_ptr<OneSDispatch> unfinished;
  if (unfinished) return;
  static constexpr char hlsl[]=
    "RWByteAddressBuffer result:register(u0);[numthreads(1,1,1)]void main(){result.Store(0,0x4F4E4553u);}";
  winrt::com_ptr<ID3DBlob> dxbc;
  hr=D3DCompile(hlsl,sizeof(hlsl)-1,nullptr,nullptr,nullptr,"main","cs_5_1",
                D3DCOMPILE_OPTIMIZATION_LEVEL3,0,dxbc.put(),nullptr);
  if (FAILED(hr)) {
    snprintf(m,sizeof(m),"gpu-test: cs_5_1 compile hr=%08lx",(unsigned long)hr);
    trt_core_log(m);
  }
  if (local) {
    // The driver rejected raw SM6 in the physical baseline. Submit the
    // translated controls only, and actually check each GPU readback.
    const auto start=std::chrono::steady_clock::now();
    D3D12_FEATURE_DATA_SHADER_MODEL query{(D3D_SHADER_MODEL)0x68};
    if(SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL,&query,sizeof(query))))
      diag.probe_sm=query.HighestShaderModel;
    auto run=[&](const D3D12_SHADER_BYTECODE& cs){
      auto dispatch=std::make_unique<OneSDispatch>();
      dispatch->dev=device;
      const char* stage="";
      bool submitted=false;
      unsigned word=0;
      const auto result=dispatch->execute(cs,&stage,&submitted,&word);
      if(submitted)unfinished=std::move(dispatch);
      const auto reason=device->GetDeviceRemovedReason();
      if(FAILED(reason))diag.probe_removed=reason;
      return result;
    };
    if(dxbc)hr=run({dxbc->GetBufferPointer(),dxbc->GetBufferSize()});
    diag.control_hr=hr;
    if(FAILED(hr) || unfinished || diag.probe_removed)return;
    diag.control_pass=1;
    for(auto& item:trt_one_s::tested_pairs){
      D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
      d.CS={item.original,item.size};
      ++diag.translation_count;
      hr=trt_one_s::tested_shaders.compute(d)?run(d.CS):E_INVALIDARG;
      if(SUCCEEDED(hr)) ++diag.translation_pass;
      else if(!diag.translation_hr)diag.translation_hr=hr;
      if(unfinished || diag.probe_removed)return;
    }
    if(trt_one_s::startup_shaders.count==1){
      static std::unique_ptr<OneSStartupCheck> pending_startup;
      if(pending_startup)return;
      const auto& item=trt_one_s::startup_shaders.pairs[0];
      D3D12_COMPUTE_PIPELINE_STATE_DESC cs{};
      cs.CS={item.original,item.size};
      if(!trt_one_s::startup_shaders.compute(cs)){diag.startup_hr=E_INVALIDARG;return;}
      for(unsigned groups:{1u,3u,5u}){
        auto job=std::make_unique<OneSStartupCheck>();
        ++diag.startup_count;
        const auto hr=job->run(device.get(),cs.CS,cs.CS,groups,75*groups);
        if(SUCCEEDED(hr))++diag.startup_pass;
        else {diag.startup_hr=hr;diag.startup_step=job->step;}
        if(job->pending){pending_startup=std::move(job);return;}
        if(FAILED(hr))break;
      }
    }
    if(trt_one_s::intro_shaders.count==2){
      static std::unique_ptr<OneSIntroCheck> pending_intro;
      if(pending_intro)return;
      const auto* pair=trt_one_s::intro_shaders.pairs;
      D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
      d.VS={pair[0].original,pair[0].size};d.PS={pair[1].original,pair[1].size};
      if(!trt_one_s::intro_shaders.graphics(d)){diag.intro_hr=E_INVALIDARG;return;}
      for(unsigned seed:{0u,7u}){
        auto job=std::make_unique<OneSIntroCheck>();
        ++diag.intro_count;
        const auto r=job->run(device.get(),d.VS,d.PS,d.PS,seed);
        if(SUCCEEDED(r))++diag.intro_pass;
        else {diag.intro_hr=r;diag.intro_step=job->step;diag.intro_errors=job->mismatches;}
        if(job->pending){pending_intro=std::move(job);return;}
        if(FAILED(r))break;
      }
    }
    probe_one_s_vertices(device.get());
    const auto removed=device->GetDeviceRemovedReason();
    if(FAILED(removed))diag.probe_removed=removed;
    diag.probe_time_ms=static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now()-start).count());
    diag.probe_finished=1;
    snprintf(m,sizeof(m),"one-local: probe summary sm=%02x control=%u trans=%u/%u vertex=%u/%u startup=%u/%u intro=%u/%u removed=%08lx",
      (unsigned)diag.probe_sm,(unsigned)diag.control_pass,(unsigned)diag.translation_pass,(unsigned)diag.translation_count,
      (unsigned)diag.vertex_pass,(unsigned)diag.vertex_count,(unsigned)diag.startup_pass,(unsigned)diag.startup_count,
      (unsigned)diag.intro_pass,(unsigned)diag.intro_count,(unsigned long)diag.probe_removed);
    trt_core_log(m);
    trt_core_log("one-local: physical shader probes finished");
    return;
  }
  const struct Job {UINT sm; D3D12_SHADER_BYTECODE shader;} jobs[]={
    {0x51,{dxbc?dxbc->GetBufferPointer():nullptr,dxbc?dxbc->GetBufferSize():0}},
    {0x60,{ones_cs60,sizeof(ones_cs60)}},{0x64,{ones_cs64,sizeof(ones_cs64)}},
    {0x66,{ones_cs66,sizeof(ones_cs66)}},{0x68,{ones_cs68,sizeof(ones_cs68)}}};
  for (auto& job:jobs) {
    D3D12_FEATURE_DATA_SHADER_MODEL query{(D3D_SHADER_MODEL)job.sm};
    const auto check=device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL,&query,sizeof(query));
    if (!job.shader.pShaderBytecode) continue;
    auto dispatch=std::make_unique<OneSDispatch>();
    dispatch->dev=device;
    const char* stage="";
    bool in_flight=false;
    unsigned word=0;
    hr=dispatch->execute(job.shader,&stage,&in_flight,&word);
    snprintf(m,sizeof(m),"gpu-test: compute adapter=%04x cs=%02x reported=%02x query=%08lx stage=%s hr=%08lx data=%08x",
        info.DeviceId,job.sm,query.HighestShaderModel,(unsigned long)check,stage,(unsigned long)hr,word);
    trt_core_log(m);
    if (in_flight) {unfinished=std::move(dispatch);return;}
    if (FAILED(device->GetDeviceRemovedReason())) break;
  }
}
} // anonymous namespace
