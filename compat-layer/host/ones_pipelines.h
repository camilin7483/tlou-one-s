#pragma once
#include "ones_catalog.h"
#include "ones_dxil_native.h"
#include "ones_stub.h"
#include "../trt/ones_gpu.h"
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <mutex>
#include <vector>
#ifdef TIRAMISU_UWP_HOST
#include "host_log.h"
#endif

// Bounded, copy-on-success conversion. Never edit the caller's cached PSO,
// shader, root signature or descriptor stream. A guest shader outside this
// catalog is an explicit unsupported operation on the translation profile.
namespace trt_one_s {
#ifdef TIRAMISU_UWP_HOST
inline void dxil_dump_module_once(const wchar_t* name, const char* outName) {
  static std::mutex mu;
  static bool done_umd = false, done_core = false;
  bool& done = (wcscmp(name, L"umd12ddi.dll") == 0) ? done_umd : done_core;
  std::lock_guard<std::mutex> lk(mu);
  if (done) return;
  done = true;
  HMODULE mod = GetModuleHandleW(name);
  if (!mod) return;
  auto* dos = (IMAGE_DOS_HEADER*)mod;
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
  auto* nt = (IMAGE_NT_HEADERS64*)((unsigned char*)mod + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) return;
  SIZE_T size = nt->OptionalHeader.SizeOfImage;
  const std::string& ls = longan::log_local_state();
  if (ls.empty()) return;
  std::string path = ls + "\\" + outName;
  FILE* f = fopen(path.c_str(), "wb");
  if (!f) return;
  fwrite(mod, 1, size, f);
  fclose(f);
  char m[256];
  snprintf(m, sizeof(m), "one-local: dump %s -> %s (%llu bytes)", outName, path.c_str(), (unsigned long long)size);
  trt_core_log(m);
}
#endif
// skip_cs_refs/skip_gfx_refs are concatenated exact-width hex tags: 8 chars
// per compute ref, 16 chars (VS tag + PS tag) per graphics pair.
inline bool skip_cs_ref_hit(uint32_t tag) {
  if (skip_cs_refs.empty()) return false;
  char b[9];
  std::snprintf(b, sizeof(b), "%08x", (unsigned)tag);
  for (size_t i = 0; i + 8 <= skip_cs_refs.size(); i += 8)
    if (skip_cs_refs.compare(i, 8, b) == 0) return true;
  return false;
}
struct OneSPipelines {
  static HRESULT code(D3D12_SHADER_BYTECODE& input,unsigned stage,bool& changed,bool catalog_only=false) {
    const int nmode=dxil_native_effective();
    if(dxil_native || !native_refs.empty()){
#ifdef TIRAMISU_UWP_HOST
      dxil_dump_module_once(L"umd12ddi.dll", "umd12ddi.bin");
      dxil_dump_module_once(L"D3D12Core.dll", "D3D12Core.bin");
#endif
      dxil_patch_scdll();
    }
    if(!input.BytecodeLength)return S_OK;
    const auto sm=shader_model(input.pShaderBytecode,input.BytecodeLength);
    if(!sm || shader_stage(input.pShaderBytecode,input.BytecodeLength)!=stage)return E_INVALIDARG;
    if(stage==5 && input.pShaderBytecode && input.BytecodeLength>=8){
      uint32_t sk=0; std::memcpy(&sk,static_cast<const unsigned char*>(input.pShaderBytecode)+4,4);
      if(skip_cs_ref_hit(sk)){
        // Fix: applies to both CreateComputePipelineState and stream CS PSOs.
        input.pShaderBytecode=stub_cs; input.BytecodeLength=sizeof(stub_cs); changed=true;
        static std::atomic<unsigned> sl{};
        if(sl.fetch_add(1)<16){char m[128]; std::snprintf(m,sizeof(m),"one-local: skip_cs ref=%08x -> stub",(unsigned)sk); trt_core_log(m);}
        return S_OK;
      }
    }
    if(sm<=0x51)return S_OK;  // already SM5.1/DXBC: legacy path on the same device
    const unsigned char* const hdr=static_cast<const unsigned char*>(input.pShaderBytecode);
    uint32_t ntag=0; if(hdr && input.BytecodeLength>=8) memcpy(&ntag,hdr+4,4);
    if(nmode>=2){
      static std::atomic<unsigned> mode_logged{};
      if(mode_logged.fetch_add(1)==0){
        char mm[208];
        snprintf(mm,sizeof(mm),
                 "one-local: native-first mode=2 cap_ok=%d sm66=%d max_sm=%02x wave_bl=%d fallback=%d stub_missing=%d parallel=%d",
                 dxil_cap_ok?1:0,dxil_device_sm66.load()?1:0,native_max_sm,
                 native_wave_blacklist?1:0,native_fallback?1:0,stub_missing?1:0,native_parallel);
        trt_core_log(mm);
      }
      // 0a03a696/ea3d7dad fault newbe even through the SM5.1 catalog on an
      // SM6.6 device (.389b repeated SEH every create). With stubs on, skip
      // both paths instead of paying a fault per PSO.
      if(stub_missing && (stage==0||stage==1||stage==5) && native_tag_force_stub(ntag)){
        const unsigned char* sb=nullptr; size_t sl=0;
        if(stage==1){sb=stub_vs;sl=sizeof(stub_vs);}
        else if(stage==0){sb=stub_ps;sl=sizeof(stub_ps);}
        else {sb=stub_cs;sl=sizeof(stub_cs);}
        if(sb){
          static std::atomic<unsigned> fl{};
          if(fl.fetch_add(1)<16){
            char m[160];
            snprintf(m,sizeof(m),"one-local: native poison stub stage=%u ref=%08x",stage,unsigned(ntag));
            trt_core_log(m);
          }
          input.pShaderBytecode=sb; input.BytecodeLength=sl;
          changed=true;
          return S_OK;
        }
      }
    }
    // Dynamic/catalog-failure fallback: a tag that failed legacy compile or
    // SEH/timeout earlier is replaced by the safe stub on every later request.
    if(!catalog_only && stub_missing && (stage==0||stage==1||stage==5) && stub_tag_blocked(ntag)){
      const unsigned char* sb=nullptr; size_t sl=0;
      if(stage==1){sb=stub_vs;sl=sizeof(stub_vs);}
      else if(stage==0){sb=stub_ps;sl=sizeof(stub_ps);}
      else if(stage==5){sb=stub_cs;sl=sizeof(stub_cs);}
      if(sb){
        if(input.pShaderBytecode!=sb){
          input.pShaderBytecode=sb; input.BytecodeLength=sl;
          static std::atomic<unsigned> sn{};
          if(sn.fetch_add(1)<64){
            char m[160];
            snprintf(m,sizeof(m),"one-local: stub_blacklist stage=%u ref=%08x -> stub",stage,(unsigned)ntag);
            trt_core_log(m);
          }
        }
        changed=true;
        return S_OK;
      }
    }
    const char* block_why=nullptr;
    NativeBlock blk=NativeBlock::Allow;
    const bool native_allowed=!catalog_only && nmode>=1;
    if(native_allowed){
      if(native_abort.load(std::memory_order_relaxed)){
        blk=NativeBlock::Hard; block_why="abort";
      }else{
        blk=native_tag_block(ntag,sm,&block_why);
      }
    }
    if(nmode>=2 && !catalog_only){
      if(blk==NativeBlock::Allow){
        native_log_pick(stage,ntag,sm,input.BytecodeLength);
        return S_OK;  // native-first: leave DXIL for the SM6.6 runtime
      }
      // poison, known crash, Wave intrinsics scdxil mishandles,
      // SM>native_max_sm, timeout-abort or a soft persisted tag:
      // prefer the SM5.1 catalog.
      native_log_routed(stage,ntag,sm,input.BytecodeLength,block_why);
    }
    const void* orig_ptr=input.pShaderBytecode; const SIZE_T orig_len=input.BytecodeLength;
    // Huge unoptimized SM5.1 translations are slower for the legacy UMD
    // compiler than compiling the original DXIL natively (via the device
    // SM toggle), so leave those to the native fallback.
    auto reject_giant=[&](){
      if(changed && input.BytecodeLength>1500000){
        input.pShaderBytecode=orig_ptr; input.BytecodeLength=orig_len; changed=false;
        return true;
      }
      return false;
    };
    if(nmode<2 && !catalog_only && stage==5 && !native_refs.empty()){
      char tb[16]; snprintf(tb,sizeof(tb),"%08x",(unsigned)ntag);
      if(strstr(native_refs.c_str(),tb))return S_OK; // leave DXIL for native SM6 toggle
    }
#ifdef TRT_PRIVATE_MULTI
    if(stage==5 && lowTable.lookup(input,stage,changed)){ if(!reject_giant())return S_OK; }
#endif
    if(stage==5){
      if(cohort_shaders.lookup(input,stage,changed)){++gpu.cohort_hits;if(!reject_giant())return S_OK;}
      if(mask_shaders.lookup(input,stage,changed)){++gpu.mask_hits;if(!reject_giant())return S_OK;}
      if(startup_shaders.lookup(input,stage,changed) || tested_shaders.lookup(input,stage,changed)){ if(!reject_giant())return S_OK; }
    }else if(intro_shaders.lookup(input,stage,changed) || graphics_shaders.lookup(input,stage,changed)){ if(!reject_giant())return S_OK; }
#ifdef TRT_PRIVATE_MULTI
    if((stage==0 || stage==1) && pixelsTable.lookup(input,stage,changed)){ if(!reject_giant())return S_OK; }
#endif
    // Hybrid catalog-first (dxil_native=1): the catalog was tried first, so a
    // miss goes native only for an unblocked tag. Soft/runtime failures stay
    // on catalog/stub and are never retried native (mode 2 already returned
    // above for Allow; blocked tags fall through to catalog/stub only).
    const bool hybrid_native=nmode==1 && trt_one_s::dxil_native_device_ready() &&
                             blk==NativeBlock::Allow;
    if(native_allowed && hybrid_native){
      native_log_pick(stage,ntag,sm,input.BytecodeLength);
      return S_OK;  // leave DXIL for the SM6.6 device/newbe
    }
    // A diagnostic tag identifies the candidate in the private local index.
    // It is never used as proof of equivalence or to select a replacement.
    uint32_t tag=0;
    std::memcpy(&tag,static_cast<const unsigned char*>(input.pShaderBytecode)+4,sizeof(tag));
    gpu.missing(stage,sm,input.BytecodeLength,tag);
#ifdef TRT_PRIVATE_MULTI
    static std::atomic<unsigned> reports{};
    if(harvest_missing){
#ifdef TIRAMISU_UWP_HOST
      const std::string& ls=longan::log_local_state();
      if(!ls.empty()){
        const std::string dir=ls+"\\miss";
        CreateDirectoryA(dir.c_str(),nullptr);
        char nb[32];
        snprintf(nb,sizeof(nb),"%08x",unsigned(tag));
        const std::string fp=dir+"\\"+nb+".dxil";
        FILE* chk=fopen(fp.c_str(),"rb");
        if(chk){fclose(chk);}
        else if(FILE* w=fopen(fp.c_str(),"wb")){
          fwrite(input.pShaderBytecode,1,static_cast<size_t>(input.BytecodeLength),w);
          fclose(w);
        }
      }
#endif
    }
    if(reports.fetch_add(1)<(harvest_missing?1000000u:256u)){
      char msg[144];
      snprintf(msg,sizeof(msg),"one-local: untranslated stage=%u sm=%02x bytes=%llu ref=%08x",stage,unsigned(sm),(unsigned long long)input.BytecodeLength,unsigned(tag));
      trt_core_log(msg);
#ifdef TIRAMISU_UWP_HOST
      {
        const std::string& ls=longan::log_local_state();
        if(!ls.empty()){
          const std::string mp=ls+"\\missing-shaders.txt";
          if(FILE* fp=fopen(mp.c_str(),"a")){
            fprintf(fp,"%u %02x %llu %08x\n",stage,unsigned(sm),(unsigned long long)input.BytecodeLength,unsigned(tag));
            fclose(fp);
          }
        }
      }
#endif
    }

#endif
    if(stub_missing){
      const unsigned char* sb=nullptr; size_t sl=0;
      if(stage==1){sb=stub_vs;sl=sizeof(stub_vs);}
      else if(stage==0){sb=stub_ps;sl=sizeof(stub_ps);}
      else if(stage==5){sb=stub_cs;sl=sizeof(stub_cs);}
      if(sb){
        static std::atomic<unsigned> stn{};
        if(stn.fetch_add(1)<96){char m[176];snprintf(m,sizeof(m),"one-local: stub_missing stage=%u ref=%08x",stage,(unsigned)tag);trt_core_log(m);}
        input.pShaderBytecode=sb; input.BytecodeLength=sl; changed=true;
        return S_OK;
      }
    }
    return DXGI_ERROR_UNSUPPORTED;
  }
  static bool gfx_pair_skip_hit(uint32_t vt,uint32_t pt){
    if(skip_gfx_refs.empty()) return false;
    char key[17]; std::snprintf(key,sizeof(key),"%08x%08x",unsigned(vt),unsigned(pt));
    for(size_t i=0;i+16<=skip_gfx_refs.size();i+=16)
      if(skip_gfx_refs.compare(i,16,key)==0) return true;
    return false;
  }
  static void log_gfx_skip(uint32_t vt,uint32_t pt){
    static std::atomic<unsigned> sn{};
    if(sn.fetch_add(1)<64){
      char m[176]; std::snprintf(m,sizeof(m),"one-local: skip_gfx -> stub vs=%08x ps=%08x",unsigned(vt),unsigned(pt));
      trt_core_log(m);
    }
  }
  static bool gfx_ref_selected(const D3D12_SHADER_BYTECODE& vs,const D3D12_SHADER_BYTECODE& ps){
    if(skip_gfx_refs.empty() || !vs.pShaderBytecode || vs.BytecodeLength<8 || !ps.pShaderBytecode || ps.BytecodeLength<8) return false;
    uint32_t vt=0,pt=0;
    std::memcpy(&vt,static_cast<const unsigned char*>(vs.pShaderBytecode)+4,4);
    std::memcpy(&pt,static_cast<const unsigned char*>(ps.pShaderBytecode)+4,4);
    return gfx_pair_skip_hit(vt,pt);
  }
  static HRESULT convert(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& in,
                         D3D12_GRAPHICS_PIPELINE_STATE_DESC& out,bool& changed,bool catalog_only=false) {
    if(gfx_ref_selected(in.VS,in.PS)){
      uint32_t vt=0,pt=0;
      if(in.VS.pShaderBytecode && in.VS.BytecodeLength>=8) std::memcpy(&vt,static_cast<const unsigned char*>(in.VS.pShaderBytecode)+4,4);
      if(in.PS.pShaderBytecode && in.PS.BytecodeLength>=8) std::memcpy(&pt,static_cast<const unsigned char*>(in.PS.pShaderBytecode)+4,4);
      log_gfx_skip(vt,pt);
      D3D12_GRAPHICS_PIPELINE_STATE_DESC st=in;
      st.VS.pShaderBytecode=stub_vs;st.VS.BytecodeLength=sizeof(stub_vs);
      st.PS.pShaderBytecode=stub_ps;st.PS.BytecodeLength=sizeof(stub_ps);
      st.GS={};st.HS={};st.DS={};
      st.StreamOutput={};st.StreamOutput.RasterizedStream=D3D12_SO_NO_RASTERIZED_STREAM;
      st.InputLayout.pInputElementDescs=nullptr;st.InputLayout.NumElements=0;
      st.CachedPSO={};
      out=st;changed=true;return S_OK;
    }
    return convert_orig(in,out,changed,catalog_only);
  }
  // Mezclar SM5.1 (catálogo/stub) con DXIL nativo en un mismo PSO revienta en
  // el device SM6.6: newbe devuelve E_INVALIDARG (80070057) tras 7 ms..36 s y
  // el fallo blacklisteaba al partner inocente. .540: nunca crear mixtos.
  static bool mixed_models(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) {
    bool low=false,high=false;
    auto one=[&](const D3D12_SHADER_BYTECODE& s){
      if(!s.pShaderBytecode || s.BytecodeLength<8)return;
      const unsigned m=shader_model(s.pShaderBytecode,s.BytecodeLength);
      if(!m)return;
      if(m>0x51)high=true; else low=true;
    };
    one(d.VS);one(d.PS);one(d.GS);one(d.HS);one(d.DS);
    return low && high;
  }
  static HRESULT convert_orig(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& in,
                         D3D12_GRAPHICS_PIPELINE_STATE_DESC& out,bool& changed,bool catalog_only=false) {
    auto tmp=in;
    bool hit=false;
    HRESULT r=S_OK;
    auto check=[&](auto& c,unsigned st){
      bool stage=false;
      const auto hr=code(c,st,stage,catalog_only);
      if(stage)hit=true;
      if(FAILED(hr) && SUCCEEDED(r))r=hr;
    };
    check(tmp.VS,1);check(tmp.PS,0);check(tmp.GS,2);check(tmp.HS,3);check(tmp.DS,4);
    if(FAILED(r)){
      // GS/HS/DS have no catalog and no per-stage stub: a blocked middle stage
      // used to fail the whole PSO and HALT the guest (0x887a0004). With
      // stub_missing, degrade to the VS/PS stub pair and drop those stages,
      // exactly like the stub branch below. catalog_only keeps the hard fail
      // so d3d12_trace's own gfx_try_stub still runs for fallbacks.
      if(stub_missing && !catalog_only){
        static std::atomic<unsigned> mid_log{};
        if(mid_log.fetch_add(1)<32){
          uint32_t vt=0,pt=0;
          if(in.VS.pShaderBytecode && in.VS.BytecodeLength>=8)std::memcpy(&vt,static_cast<const unsigned char*>(in.VS.pShaderBytecode)+4,4);
          if(in.PS.pShaderBytecode && in.PS.BytecodeLength>=8)std::memcpy(&pt,static_cast<const unsigned char*>(in.PS.pShaderBytecode)+4,4);
          char mm[176];
          snprintf(mm,sizeof(mm),"one-local: middle-stage blocked -> stub pso vs=%08x ps=%08x",unsigned(vt),unsigned(pt));
          trt_core_log(mm);
        }
        out=in;
        out.VS.pShaderBytecode=stub_vs;out.VS.BytecodeLength=sizeof(stub_vs);
        out.PS.pShaderBytecode=stub_ps;out.PS.BytecodeLength=sizeof(stub_ps);
        out.GS={};out.HS={};out.DS={};
        out.StreamOutput={};out.StreamOutput.RasterizedStream=D3D12_SO_NO_RASTERIZED_STREAM;
        out.InputLayout.pInputElementDescs=nullptr;out.InputLayout.NumElements=0;
        out.CachedPSO={};
        changed=true;
        return S_OK;
      }
      return r;
    }
    if(tmp.VS.pShaderBytecode==stub_vs || tmp.PS.pShaderBytecode==stub_ps){
      // Stub VS only writes SV_Position (no inputs); stub PS only writes
      // SV_Target. Leftover geometry/tessellation stages or stream-output
      // would carry signatures that cannot match the stubs, so drop them:
      // an inconsistent diagnostic PSO can stall the UMD compiler.
      tmp.VS.pShaderBytecode=stub_vs;tmp.VS.BytecodeLength=sizeof(stub_vs);
      tmp.PS.pShaderBytecode=stub_ps;tmp.PS.BytecodeLength=sizeof(stub_ps);
      tmp.GS={};tmp.HS={};tmp.DS={};
      tmp.StreamOutput={};tmp.StreamOutput.RasterizedStream=D3D12_SO_NO_RASTERIZED_STREAM;
      tmp.InputLayout.pInputElementDescs=nullptr;tmp.InputLayout.NumElements=0;
      hit=true;
    }
    if(!catalog_only && mixed_models(tmp))
      return convert_orig(in,out,changed,true);
    if(hit)tmp.CachedPSO={};
    out=tmp;changed=hit;
    return S_OK;
  }
  static HRESULT convert(const D3D12_COMPUTE_PIPELINE_STATE_DESC& in,
                         D3D12_COMPUTE_PIPELINE_STATE_DESC& out,bool& changed,bool catalog_only=false) {
    auto tmp=in;
    bool hit=false;
    const auto hr=code(tmp.CS,5,hit,catalog_only);
    if(FAILED(hr))return hr;
    if(hit)tmp.CachedPSO={};
    out=tmp;changed=hit;
    return S_OK;
  }
  static HRESULT blocked(HRESULT hr,void** out){
    if(out)*out=nullptr;
    ++gpu.unsupported;
    return hr;
  }
};

// Compact descriptor snapshot (two short lines) for PSO hang/failure
// diagnosis. Always fed the ORIGINAL guest descriptor, so stub clearing and
// translation are visible by comparison with the gfx begin line.
struct PsoDescLog {
  uint32_t vs=0,ps=0;          // original guest shader refs
  unsigned tid=0,wtid=0;       // calling host thread / big-stack worker
  unsigned long long ms=0;
  int local=0,indexed=0,parallel=0;
  const char* why="?";
};
inline void pso_desc_log(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d,const PsoDescLog& c){
  auto ref=[&](const D3D12_SHADER_BYTECODE& s,uint32_t& out){
    out=0;
    if(s.BytecodeLength>=8 && s.pShaderBytecode)
      memcpy(&out,static_cast<const unsigned char*>(s.pShaderBytecode)+4,4);
  };
  uint32_t vr=0,pr=0,gr=0,hr=0,dr=0;
  ref(d.VS,vr);ref(d.PS,pr);ref(d.GS,gr);ref(d.HS,hr);ref(d.DS,dr);
  char rt[48];size_t rn=0;rt[0]=0;
  const unsigned rts=d.NumRenderTargets<D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT
      ? d.NumRenderTargets : D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT;
  for(unsigned i=0;i<rts;i++){
    const int w=snprintf(rt+rn,sizeof(rt)-rn,"%s%x",i?",":"",(unsigned)d.RTVFormats[i]);
    if(w<0 || (size_t)w>=sizeof(rt)-rn)break;
    rn+=(size_t)w;
  }
  const bool cached=d.CachedPSO.pCachedBlob!=nullptr || d.CachedPSO.CachedBlobSizeInBytes!=0;
  char m1[512];
  snprintf(m1,sizeof(m1),
    "one-local: pso desc %s vs=%08x/%llu ps=%08x/%llu gs=%08x/%llu hs=%08x/%llu ds=%08x/%llu "
    "il=%u rtv=%u:%s dsv=%x smp=%u/%u smask=%x flags=%x rs=%d cached=%d/%llu topo=%u ib=%x node=%x",
    c.why,(unsigned)vr,(unsigned long long)d.VS.BytecodeLength,
    (unsigned)pr,(unsigned long long)d.PS.BytecodeLength,
    (unsigned)gr,(unsigned long long)d.GS.BytecodeLength,
    (unsigned)hr,(unsigned long long)d.HS.BytecodeLength,
    (unsigned)dr,(unsigned long long)d.DS.BytecodeLength,
    (unsigned)d.InputLayout.NumElements,(unsigned)d.NumRenderTargets,rt[0]?rt:"-",
    (unsigned)d.DSVFormat,(unsigned)d.SampleDesc.Count,(unsigned)d.SampleDesc.Quality,
    (unsigned)d.SampleMask,(unsigned)d.Flags,d.pRootSignature?1:0,cached?1:0,
    (unsigned long long)d.CachedPSO.CachedBlobSizeInBytes,
    (unsigned)d.PrimitiveTopologyType,(unsigned)d.IBStripCutValue,(unsigned)d.NodeMask);
  trt_core_log(m1);
  char rtb[64];size_t bn=0;rtb[0]=0;
  for(unsigned i=0;i<rts;i++){
    const auto& b=d.BlendState.RenderTarget[i];
    const int w=snprintf(rtb+bn,sizeof(rtb)-bn,"%s%d/%x",i?",":"",
                         b.BlendEnable?1:0,(unsigned)b.RenderTargetWriteMask);
    if(w<0 || (size_t)w>=sizeof(rtb)-bn)break;
    bn+=(size_t)w;
  }
  const D3D12_RENDER_TARGET_BLEND_DESC& b0=d.BlendState.RenderTarget[0];
  const D3D12_DEPTH_STENCIL_DESC& ds=d.DepthStencilState;
  char m2[512];
  snprintf(m2,sizeof(m2),
    "one-local: pso state %s vs=%08x ps=%08x so=%u/%u/%d a2c=%d ib=%d b0=%d/%x,%x,%x,%x,%x,%x,%x/%x rtb=%s "
    "rast=%u/%u/dc%d/fs%u ds=%d/%d/%x st=%d/%x/%x local=%d idx=%d par=%d tid=%u wtid=%u ms=%llu",
    c.why,(unsigned)vr,(unsigned)pr,
    (unsigned)d.StreamOutput.NumEntries,(unsigned)d.StreamOutput.NumStrides,(int)d.StreamOutput.RasterizedStream,
    (int)d.BlendState.AlphaToCoverageEnable,(int)d.BlendState.IndependentBlendEnable,
    (int)b0.BlendEnable,(unsigned)b0.SrcBlend,(unsigned)b0.DestBlend,(unsigned)b0.BlendOp,
    (unsigned)b0.SrcBlendAlpha,(unsigned)b0.DestBlendAlpha,(unsigned)b0.BlendOpAlpha,
    (unsigned)b0.LogicOp,(unsigned)b0.RenderTargetWriteMask,rtb[0]?rtb:"-",
    (unsigned)d.RasterizerState.FillMode,(unsigned)d.RasterizerState.CullMode,
    (int)d.RasterizerState.DepthClipEnable,(unsigned)d.RasterizerState.ForcedSampleCount,
    (int)ds.DepthEnable,(int)ds.DepthWriteMask,(unsigned)ds.DepthFunc,
    (int)ds.StencilEnable,(unsigned)ds.StencilReadMask,(unsigned)ds.StencilWriteMask,
    c.local,c.indexed,c.parallel,c.tid,c.wtid,c.ms);
  trt_core_log(m2);
}
// Once per unique guest vs/ps tag pair (bounded table).
inline void pso_desc_once(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d,const PsoDescLog& c){
  static std::mutex mu;
  static uint64_t seen[128]{};
  static unsigned count=0;
  const uint64_t key=(uint64_t(c.vs)<<32)|c.ps;
  {
    std::lock_guard<std::mutex> lk(mu);
    for(unsigned i=0;i<count;i++) if(seen[i]==key)return;
    if(count>=sizeof(seen)/sizeof(seen[0]))return;
    seen[count++]=key;
  }
  pso_desc_log(d,c);
}
// Bounded fallback log for failed/blocked creates; force skips the cap.
inline void pso_desc_fail(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d,const PsoDescLog& c,
                          bool force=false){
  static std::atomic<unsigned> n{0};
  if(force || n.fetch_add(1,std::memory_order_relaxed)<32)pso_desc_log(d,c);
}

template<class T> struct alignas(void*) OneSSubobject {
  D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type;
  T value;
};
struct OneSStream {
  // At most one entry of each known kind is legal. Even with all rasterizer
  // and depth variants the size stays well below this limit.
  alignas(void*) unsigned char data[4096];
  D3D12_PIPELINE_STATE_STREAM_DESC desc{};
  D3D12_CACHED_PIPELINE_STATE supplied{};
  template<class T> static constexpr size_t bytes(){return sizeof(OneSSubobject<T>);}
  static constexpr size_t size(unsigned type){
    switch(type){
#define TRT_ONE_STREAM(K,T) case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_##K:return bytes<T>();
      TRT_ONE_STREAM(ROOT_SIGNATURE,ID3D12RootSignature*)
      TRT_ONE_STREAM(VS,D3D12_SHADER_BYTECODE)
      TRT_ONE_STREAM(PS,D3D12_SHADER_BYTECODE)
      TRT_ONE_STREAM(GS,D3D12_SHADER_BYTECODE)
      TRT_ONE_STREAM(HS,D3D12_SHADER_BYTECODE)
      TRT_ONE_STREAM(DS,D3D12_SHADER_BYTECODE)
      TRT_ONE_STREAM(CS,D3D12_SHADER_BYTECODE)
      TRT_ONE_STREAM(STREAM_OUTPUT,D3D12_STREAM_OUTPUT_DESC)
      TRT_ONE_STREAM(BLEND,D3D12_BLEND_DESC)
      TRT_ONE_STREAM(SAMPLE_MASK,UINT)
      TRT_ONE_STREAM(RASTERIZER,D3D12_RASTERIZER_DESC)
      TRT_ONE_STREAM(DEPTH_STENCIL,D3D12_DEPTH_STENCIL_DESC)
      TRT_ONE_STREAM(INPUT_LAYOUT,D3D12_INPUT_LAYOUT_DESC)
      TRT_ONE_STREAM(IB_STRIP_CUT_VALUE,D3D12_INDEX_BUFFER_STRIP_CUT_VALUE)
      TRT_ONE_STREAM(PRIMITIVE_TOPOLOGY,D3D12_PRIMITIVE_TOPOLOGY_TYPE)
      TRT_ONE_STREAM(RENDER_TARGET_FORMATS,D3D12_RT_FORMAT_ARRAY)
      TRT_ONE_STREAM(DEPTH_STENCIL_FORMAT,DXGI_FORMAT)
      TRT_ONE_STREAM(SAMPLE_DESC,DXGI_SAMPLE_DESC)
      TRT_ONE_STREAM(NODE_MASK,UINT)
      TRT_ONE_STREAM(CACHED_PSO,D3D12_CACHED_PIPELINE_STATE)
      TRT_ONE_STREAM(FLAGS,D3D12_PIPELINE_STATE_FLAGS)
      TRT_ONE_STREAM(DEPTH_STENCIL1,D3D12_DEPTH_STENCIL_DESC1)
      TRT_ONE_STREAM(VIEW_INSTANCING,D3D12_VIEW_INSTANCING_DESC)
      TRT_ONE_STREAM(DEPTH_STENCIL2,D3D12_DEPTH_STENCIL_DESC2)
      TRT_ONE_STREAM(RASTERIZER1,D3D12_RASTERIZER_DESC1)
      TRT_ONE_STREAM(RASTERIZER2,D3D12_RASTERIZER_DESC2)
#undef TRT_ONE_STREAM
      default:return 0;
    }
  }
  static unsigned native_tags(const D3D12_PIPELINE_STATE_STREAM_DESC& d,uint32_t* out,unsigned max){
    unsigned n=0;
    if(!d.pPipelineStateSubobjectStream)return 0;
    const auto* p=static_cast<const unsigned char*>(d.pPipelineStateSubobjectStream);
    for(size_t i=0;i<d.SizeInBytes;){
      if(i+4>d.SizeInBytes)break;
      unsigned type=0; std::memcpy(&type,p+i,4);
      const auto sz=size(type);
      if(!sz||type>=32||i+sz>d.SizeInBytes)break;
      if(type>=D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS&&type<=D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS){
        D3D12_SHADER_BYTECODE c{};
        std::memcpy(&c,p+i+offsetof(OneSSubobject<D3D12_SHADER_BYTECODE>,value),sizeof(c));
        if(c.pShaderBytecode&&c.BytecodeLength>=8&&shader_model(c.pShaderBytecode,c.BytecodeLength)>0x51){
          uint32_t t=0; std::memcpy(&t,static_cast<const unsigned char*>(c.pShaderBytecode)+4,4);
          if(out&&n<max)out[n]=t;
          ++n;
        }
      }
      i+=sz;
    }
    return n;
  }
  HRESULT translate(const D3D12_PIPELINE_STATE_STREAM_DESC& input,bool& changed,bool detachCache=false,bool catalog_only=false){
    desc={};changed=false;
    const size_t total=input.SizeInBytes;
    if(total<sizeof(void*) || total>sizeof(data) || total%sizeof(void*) ||
       !input.pPipelineStateSubobjectStream ||
       (uintptr_t)input.pPipelineStateSubobjectStream%alignof(void*))return E_INVALIDARG;
    std::memcpy(data,input.pPipelineStateSubobjectStream,total);
    uint32_t seen=0;
    unsigned char* cache=nullptr;
    bool hit=false;
    size_t total2=total;
    // Fix: stream PSOs (CreatePipelineState) bypassed skip_gfx_refs. Rewrite a
    // matching VS/PS pair to the stub pair and drop stages the stubs cannot carry.
    if(!skip_gfx_refs.empty() && !catalog_only){
      D3D12_SHADER_BYTECODE vs{},ps{};
      for(size_t i=0;i<total;){
        unsigned type=0; std::memcpy(&type,data+i,sizeof(type));
        const auto n=size(type);
        if(!n || type>=32 || n>total-i)break;
        if(type==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS || type==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS){
          D3D12_SHADER_BYTECODE c{};
          std::memcpy(&c,data+i+offsetof(OneSSubobject<D3D12_SHADER_BYTECODE>,value),sizeof(c));
          if(type==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS)vs=c; else ps=c;
        }
        i+=n;
      }
      if(OneSPipelines::gfx_ref_selected(vs,ps)){
        uint32_t vt=0,pt=0;
        if(vs.pShaderBytecode && vs.BytecodeLength>=8)std::memcpy(&vt,static_cast<const unsigned char*>(vs.pShaderBytecode)+4,4);
        if(ps.pShaderBytecode && ps.BytecodeLength>=8)std::memcpy(&pt,static_cast<const unsigned char*>(ps.pShaderBytecode)+4,4);
        OneSPipelines::log_gfx_skip(vt,pt);
        size_t w=0;
        for(size_t i=0;i<total;){
          unsigned type=0; std::memcpy(&type,data+i,sizeof(type));
          const auto n=size(type);
          const bool drop=(type==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS ||
                           type==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS ||
                           type==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS ||
                           type==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT ||
                           type==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT ||
                           type==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO);
          if(!drop){
            if(w!=i)std::memmove(data+w,data+i,n);
            if(type==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS || type==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS){
              D3D12_SHADER_BYTECODE c{};
              c.pShaderBytecode=(type==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS)?stub_vs:stub_ps;
              c.BytecodeLength=(type==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS)?sizeof(stub_vs):sizeof(stub_ps);
              std::memcpy(data+w+offsetof(OneSSubobject<D3D12_SHADER_BYTECODE>,value),&c,sizeof(c));
            }
            w+=n;
          }
          i+=n;
        }
        if(w<total)std::memset(data+w,0,total-w);
        total2=w;
        hit=true;
      }
    }
    for(size_t i=0;i<total2;){
      unsigned type=0;
      std::memcpy(&type,data+i,sizeof(type));
      const auto n=size(type);
      if(!n || type>=32)return DXGI_ERROR_UNSUPPORTED;
      if(n>total2-i || (seen&(1u<<type)))return E_INVALIDARG;
      seen|=1u<<type;
      if(type>=D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS && type<=D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS){
        constexpr unsigned stages[]={1,0,4,3,2,5};
        static_assert(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS-D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS==5);
        auto p=data+i+offsetof(OneSSubobject<D3D12_SHADER_BYTECODE>,value);
        D3D12_SHADER_BYTECODE code{};
        std::memcpy(&code,p,sizeof(code));
        const auto hr=OneSPipelines::code(code,stages[type-D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS],hit,catalog_only);
        if(FAILED(hr))return hr;
#ifdef TRT_PRIVATE_MULTI
        for(const auto& pair:lowItems)if(code.pShaderBytecode==pair.converted)return DXGI_ERROR_UNSUPPORTED;
#endif
        std::memcpy(p,&code,sizeof(code));
      } else if(type==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO)
        cache=data+i+offsetof(OneSSubobject<D3D12_CACHED_PIPELINE_STATE>,value);
      i+=n;
    }
    if(!catalog_only){
      bool low=false,high=false;
      for(size_t i=0;i<total2;){
        unsigned type=0; std::memcpy(&type,data+i,sizeof(type));
        const auto n=size(type);
        if(!n || type>=32 || n>total2-i)break;
        if(type>=D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS && type<=D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS){
          D3D12_SHADER_BYTECODE c{};
          std::memcpy(&c,data+i+offsetof(OneSSubobject<D3D12_SHADER_BYTECODE>,value),sizeof(c));
          if(c.pShaderBytecode && c.BytecodeLength>=8){
            const unsigned m=shader_model(c.pShaderBytecode,c.BytecodeLength);
            if(m>0x51)high=true; else if(m)low=true;
          }
        }
        i+=n;
      }
      if(low && high) return translate(input,changed,detachCache,true);
    }
    supplied={};
    if(cache)std::memcpy(&supplied,cache,sizeof(supplied));
    if(cache && (hit || detachCache))std::memset(cache,0,sizeof(D3D12_CACHED_PIPELINE_STATE));
    desc={total2,data};changed=hit;
    return S_OK;
  }
  // Put the bridge's cached driver blob into the CACHED_PSO subobject, adding
  // the subobject at the end of the copied stream when the guest omitted it.
  bool set_cache(const void* blob,SIZE_T bytes){
    if(!blob || !bytes || !desc.pPipelineStateSubobjectStream)return false;
    D3D12_CACHED_PIPELINE_STATE value{};
    value.pCachedBlob=blob;value.CachedBlobSizeInBytes=bytes;
    for(size_t pos=0;pos<desc.SizeInBytes;){
      unsigned tag=0;std::memcpy(&tag,data+pos,sizeof(tag));
      const auto n=size(tag);
      if(!n || n>desc.SizeInBytes-pos)return false;
      if(tag==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO){
        std::memcpy(data+pos+offsetof(OneSSubobject<D3D12_CACHED_PIPELINE_STATE>,value),&value,sizeof(value));
        return true;
      }
      pos+=n;
    }
    const size_t add=sizeof(OneSSubobject<D3D12_CACHED_PIPELINE_STATE>);
    if(desc.SizeInBytes+add>sizeof(data))return false;
    auto* p=data+desc.SizeInBytes;
    std::memset(p,0,add);
    const unsigned tag=D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO;
    std::memcpy(p,&tag,sizeof(tag));
    std::memcpy(p+offsetof(OneSSubobject<D3D12_CACHED_PIPELINE_STATE>,value),&value,sizeof(value));
    desc.SizeInBytes+=add;
    return true;
  }
  void clear_cache(){
    if(!desc.pPipelineStateSubobjectStream)return;
    for(size_t pos=0;pos<desc.SizeInBytes;){
      unsigned tag=0;std::memcpy(&tag,data+pos,sizeof(tag));
      const auto n=size(tag);
      if(!n || n>desc.SizeInBytes-pos)return;
      if(tag==D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO){
        D3D12_CACHED_PIPELINE_STATE value{};
        std::memcpy(data+pos+offsetof(OneSSubobject<D3D12_CACHED_PIPELINE_STATE>,value),&value,sizeof(value));
        return;
      }
      pos+=n;
    }
  }
};

// Local GPU libraries are opaque to the guest. Keep a distinct namespace
// for the SM5.1 profile. Never hand an old WARP or imported PC library to
// this driver. Native D3D12 still verifies the inner blob and driver version.
// Strip in place so the caller's storage (valid for the lifetime of the
// library per D3D12) stays alive. No temporary vector and no copy of the PSOs.
struct OneSCache {
  static constexpr size_t prefix=32;
  static constexpr unsigned char marker[16]={
    'T','R','T','-','O','N','E','-','P','S','O',1,0x51,0,0xd0,0};
  static_assert(sizeof(LUID)==8 && sizeof(uint64_t)==8);
  static void stamp(void* data,size_t bytes,LUID id) {
    auto* p=static_cast<unsigned char*>(data);
    const uint64_t payload=bytes;
    std::memcpy(p,marker,sizeof(marker));
    std::memcpy(p+16,&id,sizeof(id));
    std::memcpy(p+24,&payload,sizeof(payload));
  }
  static bool unwrap(const void*& data,SIZE_T& bytes,LUID id) {
    if(!data || bytes<=prefix)return false;
    unsigned char expected[prefix];
    stamp(expected,bytes-prefix,id);
    if(std::memcmp(data,expected,prefix))return false;
    data=static_cast<const unsigned char*>(data)+prefix;
    bytes-=prefix;
    return true;
  }
  static void error(HRESULT hr) {
    uint32_t empty=0;
    if(FAILED(hr))gpu.cache_error.compare_exchange_strong(empty,static_cast<uint32_t>(hr));
  }
};

// Cache misses use the driver's original HRESULT. Do not confuse them with
// a failed device-level PSO creation: the normal next step is Create*PSO.
class OneSLibrary final: public ID3D12PipelineLibrary1 {
  std::atomic<ULONG> refs_{1};
  ID3D12PipelineLibrary* native_;
  ID3D12PipelineLibrary1* ext_{};
  ID3D12Device* owner_;
  const bool guarded_;
  template<class D,class F> HRESULT load(const D* desc,void** out,F call){
    if(!desc)return E_INVALIDARG;
    D local{};bool changed=false;
    auto hr=OneSPipelines::convert(*desc,local,changed);
    if(FAILED(hr))return OneSPipelines::blocked(hr,out);
    hr=call(changed?&local:desc);
    if(changed && SUCCEEDED(hr))++gpu.library_hits;
    return hr;
  }
public:
  OneSLibrary(ID3D12PipelineLibrary* lib,ID3D12Device* owner,bool guarded=false)
    :native_(lib),owner_(owner),guarded_(guarded){
    owner_->AddRef();
    native_->QueryInterface(__uuidof(ID3D12PipelineLibrary1),reinterpret_cast<void**>(&ext_));
  }
  ~OneSLibrary(){if(ext_)ext_->Release();native_->Release();owner_->Release();}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** result) override {
    if(!result)return E_POINTER;
    *result=nullptr;
    if(id!=__uuidof(IUnknown)&&id!=__uuidof(ID3D12Object)&&id!=__uuidof(ID3D12DeviceChild)&&
       id!=__uuidof(ID3D12PipelineLibrary)&&!(ext_&&id==__uuidof(ID3D12PipelineLibrary1)))return E_NOINTERFACE;
    *result=static_cast<ID3D12PipelineLibrary1*>(this);AddRef();return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override {return ++refs_;}
  ULONG STDMETHODCALLTYPE Release() override {const auto n=--refs_;if(!n)delete this;return n;}
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID g,UINT* n,void* data) override{return native_->GetPrivateData(g,n,data);}
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID g,UINT n,const void* data) override{return native_->SetPrivateData(g,n,data);}
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID g,const IUnknown* p) override{return native_->SetPrivateDataInterface(g,p);}
  HRESULT STDMETHODCALLTYPE SetName(LPCWSTR name) override{return native_->SetName(name);}
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID id,void** out) override{return owner_->QueryInterface(id,out);}
  HRESULT STDMETHODCALLTYPE StorePipeline(LPCWSTR name,ID3D12PipelineState* pso) override{return native_->StorePipeline(name,pso);}
  HRESULT STDMETHODCALLTYPE LoadGraphicsPipeline(LPCWSTR name,const D3D12_GRAPHICS_PIPELINE_STATE_DESC* d,REFIID id,void** out) override {
    return load(d,out,[&](auto p){return native_->LoadGraphicsPipeline(name,p,id,out);});
  }
  HRESULT STDMETHODCALLTYPE LoadComputePipeline(LPCWSTR name,const D3D12_COMPUTE_PIPELINE_STATE_DESC* d,REFIID id,void** out) override {
    return load(d,out,[&](auto p){return native_->LoadComputePipeline(name,p,id,out);});
  }
  SIZE_T STDMETHODCALLTYPE GetSerializedSize() override {
    const auto size=native_->GetSerializedSize();
    if(!guarded_ || !size)return size;
    return size>SIZE_MAX-OneSCache::prefix ? 0 : size+OneSCache::prefix;
  }
  HRESULT STDMETHODCALLTYPE Serialize(void* data,SIZE_T n) override {
    if(!guarded_)return native_->Serialize(data,n);
    const auto need=GetSerializedSize();
    if(!data || !need || n<need)return E_INVALIDARG;
    const auto bytes=need-OneSCache::prefix;
    auto* p=static_cast<unsigned char*>(data);
    const HRESULT hr=native_->Serialize(p+OneSCache::prefix,bytes);
    if(SUCCEEDED(hr)){
      OneSCache::stamp(p,bytes,owner_->GetAdapterLuid());
      ++gpu.cache_writes;
    }else OneSCache::error(hr);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE LoadPipeline(LPCWSTR name,const D3D12_PIPELINE_STATE_STREAM_DESC* d,REFIID id,void** out) override {
    if(!ext_ || !d)return E_INVALIDARG;
    OneSStream stream;bool changed=false;
    auto hr=stream.translate(*d,changed);
    if(FAILED(hr))return OneSPipelines::blocked(hr,out);
    hr=ext_->LoadPipeline(name,changed?&stream.desc:d,id,out);
    if(changed && SUCCEEDED(hr))++gpu.library_hits;
    return hr;
  }
};
}
