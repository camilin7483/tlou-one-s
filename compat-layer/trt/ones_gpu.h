#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

namespace trt_one_s {
// A virtual DXGI description is visible to the guest only. Do not pass it
// to D3D12CreateDevice, or alter the native adapter or its memory report.
enum class DisplayPath { none, gpu, warp };
template<class D>
DisplayPath describe_soc(D* d,bool enabled,bool local,bool cpu) {
  if (!d || !enabled || local==cpu || d->VendorId!=0x1414 || d->DeviceId!=0xd000)
    return DisplayPath::none;
  if constexpr (requires{ d->Flags; })
    if (static_cast<unsigned>(d->Flags)&2u) return DisplayPath::none;
  constexpr wchar_t gpu_name[]=L"Tiramisu / Xbox One S AMD SoC";
  constexpr wchar_t cpu_name[]=L"Tiramisu / Xbox One S AMD display + WARP";
  static_assert(sizeof(gpu_name)<=sizeof(d->Description) && sizeof(cpu_name)<=sizeof(d->Description));
  d->VendorId=0x1002;
  std::memset(d->Description,0,sizeof(d->Description));
  if (local) std::memcpy(d->Description,gpu_name,sizeof(gpu_name));
  else std::memcpy(d->Description,cpu_name,sizeof(cpu_name));
  return local?DisplayPath::gpu:DisplayPath::warp;
}

// Numeric allowlist. No arbitrary log text, user data, names, paths, game
// bytes, native addresses or remote credentials can be serialized here.
// Device discovery and the independent probes never count as game PSOs.
#define TRT_ONE_GPU_FIELDS(F) \
 F(display_soc) F(display_other) F(hardware) F(software_skipped) F(adapter_error) \
 F(vram_mib) F(shared_mib) F(budget_mib) F(budget_used_mib) \
 F(attempts) F(attempt_mask) F(devices) F(wrapped) F(device_level) F(device_iid) F(device_hr) \
 F(features) F(rejected_features) F(first_feature) F(feature_hr) F(feature_level) \
 F(shader_request) F(shader_model) F(root_version) F(binding_tier) F(heap_tier) F(wave) F(int64_ops) F(native16) \
 F(queues) F(root_signatures) F(heaps) F(resources) F(libraries) F(streams) F(graphics) F(computes) \
 F(startup_count) F(startup_pass) F(startup_hr) F(startup_step) F(root_hits) \
 F(intro_count) F(intro_pass) F(intro_hr) F(intro_step) F(intro_errors) \
 F(translator) F(guest_sm) F(guest_queries) F(unsupported) F(missing_tag) F(removed_hr) \
 F(last_heap_mib) F(deferred_heaps) F(mapped_heaps) F(heap_error) F(stream_hits) F(library_hits) \
 F(boot_last) F(boot_bits) F(boot_ok) F(boot_reads) F(boot_short) F(boot_failed) F(boot_error) \
 F(upload_stage) F(upload_count) F(upload_bound) F(upload_views) F(upload_hr) F(upload_mib) \
 F(state_readback) F(state_upload) F(zeroed) F(cache_native) F(cache_off) F(cache_skips) F(cache_visible) F(cache_writes) F(cache_reopens) F(cache_error) F(cohort_hits) F(cache_index) F(cache_store) F(cache_hot) F(cache_rebuild) F(cache_miss) F(cache_tag_fail) F(cache_native_calls) \
 F(blob_export) F(blob_fail) F(blob_hits) F(blob_rebuild) F(blob_reject) F(wrapped_pso) F(wrapped_list) F(wrapped_queue) F(submit_batches) F(submit_lists) F(submit_failed) F(blob_bind) F(gpu_dispatch) F(gpu_draw) \
 F(psocache_hits) F(psocache_misses) F(psocache_stores) F(psocache_fallback) F(psocache_drops) F(psocache_fail) F(psocache_entries) F(psocache_mib) \
 F(placed_virtual) F(placed_virtual_mib) F(place_pool_mib) \
 F(deferred_committed_mib) F(deferred_pool_mib) \
 F(lazy_pso_count) F(lazy_pso_mb) \
 F(health_checks) F(healthy_api) F(lost_api) F(lost_edge) F(lost_index) F(queries) F(priorities) \
 F(list_count) F(allocator_count) F(srv_count) F(mask_hits) \
 F(graphics_hits) F(compute_hits) F(psos_ok) F(psos_failed) F(api_error) F(api_hr) \
 F(missing_stage) F(missing_sm) F(missing_size) F(missing_count) \
 F(message_mask) F(reason) F(probe_device_hr) F(probe_sm) F(control_pass) F(control_hr) \
 F(translation_count) F(translation_pass) F(translation_hr) F(vertex_count) F(vertex_pass) \
 F(vertex_index) F(vertex_step) F(vertex_hr) F(probe_time_ms) F(probe_removed) F(probe_finished) \
 F(audit_pso_live) F(audit_pso_lazy) F(audit_pso_stub) F(audit_pso_stub_real) F(audit_pso_ph) \
 F(audit_pso_real) F(audit_pso_fail) F(audit_pso_evict) F(audit_comm_live) F(audit_comm_mib) \
 F(audit_comm_waste_mib) F(audit_comm_cands) F(audit_comm_drops) F(audit_comm_freed_mib)
struct GpuStats {
  using Cell=std::atomic<uint32_t>;
  static_assert(Cell::is_always_lock_free);
  bool native_dxil=false; // dxil_native knob: accept SM6.6 probe as ready
  Cell generation{},boot_owner{}; // owner stays private to the app
#define TRT_ONE_DECL(k) Cell k{};
  TRT_ONE_GPU_FIELDS(TRT_ONE_DECL)
#undef TRT_ONE_DECL
  void reset(){
#define TRT_ONE_CLEAR(k) k=0;
    TRT_ONE_GPU_FIELDS(TRT_ONE_CLEAR)
#undef TRT_ONE_CLEAR
    boot_owner=0;
    ++generation;
  }
  std::string json() const {
    std::string out="{\"schema\":7,\"generation\":"+std::to_string(generation.load());
    out.reserve(2200);
#define TRT_ONE_EMIT(k) out+=",\"" #k "\":";out+=std::to_string(k.load(std::memory_order_relaxed));
    TRT_ONE_GPU_FIELDS(TRT_ONE_EMIT)
#undef TRT_ONE_EMIT
    out+='}';
    return out;
  }
  enum Api:unsigned { queue=1, root=2, graphics_pso=3, compute_pso=4, stream=5,
                     library=6, heap=7, committed=8, placed=9, descriptors=10,
                     create_list=11, allocator=12, create_fence=13, query_heap=14, priority=15,
                     allocation=16, srv=17, uav=18, cbv=19, copy=20, device_check=21 };
  // Capture the first observation of a lost device. A before-call failure
  // must not be attributed to that API; errors can surface asynchronously.
  void health(Api site,unsigned edge,unsigned index,uint32_t hr){
    ++health_checks;
    if(hr&0x80000000u){
      uint32_t empty=0;
      if(removed_hr.compare_exchange_strong(empty,hr)){
        lost_api=site;lost_edge=edge;lost_index=index;
      }
    }else if(!removed_hr && edge==2)healthy_api=site;
  }
  void result(Api api,uint32_t hr){
    if (api==graphics_pso || api==compute_pso || api==stream) {
      if (api==graphics_pso) ++graphics;
      if (api==compute_pso) ++computes;
      if (api==stream) ++streams;
      ++((hr&0x80000000u)?psos_failed:psos_ok);
    }
    if (hr&0x80000000u) {
      uint32_t empty=0;
      if (api_error.compare_exchange_strong(empty,api)) api_hr=hr;
      return;
    }
    if (api==queue) ++queues;
    if (api==root) ++root_signatures;
    if (api==heap) ++heaps;
    if (api==committed || api==placed) ++resources;
    if (api==library) ++libraries;
    if (api==query_heap) ++queries;
    if (api==priority) ++priorities;
    if (api==create_list) ++list_count;
    if (api==allocator) ++allocator_count;
  }
  void fail_feature(uint32_t id,uint32_t hr){
    if(rejected_features.fetch_add(1)==0){first_feature=id;feature_hr=hr;}
  }
  // This is a partial, offline conversion profile. It is independent of
  // shader_model, which always records the response of the real device.
  bool translator_ready(bool compiled,bool local,bool physical) const {
    return compiled && local && physical && hardware==0xd000 && probe_finished==1 &&
           !probe_removed && !probe_device_hr &&
           (probe_sm==0x51 || (native_dxil && probe_sm==0x66)) && control_pass==1 &&
           !control_hr && translation_count==4 && translation_pass==4 && !translation_hr &&
           vertex_count==32 && vertex_pass==32 && !vertex_hr &&
           startup_count==3 && startup_pass==3 && !startup_hr &&
           intro_count==2 && intro_pass==2 && !intro_hr && !intro_errors && !removed_hr;
  }
  unsigned guest_model(unsigned requested,unsigned native,bool enabled) const {
    if(!enabled || native!=0x51 || requested<0x60 || requested>0x68 ||
       removed_hr || probe_removed)return native;
    return requested>0x66?0x66:requested;
  }
  void missing(unsigned stage,unsigned sm,size_t size,uint32_t tag=0){
    if(missing_count.fetch_add(1)==0){missing_tag=tag;missing_stage=stage;missing_sm=sm;missing_size=static_cast<uint32_t>(size);}
  }
  void message(const char* cap,const char* text){
    if(!cap)return;
    if(!std::strcmp(cap,"Incompatible GPU")){
      message_mask.fetch_or(1u);
      reason=text && std::strstr(text,"D3D_FEATURE_LEVEL_12_0")?1:
             text && (std::strstr(text,"Shader Model")||std::strstr(text,"shader model"))?2:3;
    } else if(!std::strcmp(cap,"Insufficient Memory"))message_mask.fetch_or(2u);
    else if(!std::strcmp(cap,"GPU Driver Version"))message_mask.fetch_or(4u);
    else if(!std::strcmp(cap,"GPU Crash Detected"))message_mask.fetch_or(8u);
    else if(!std::strcmp(cap,"Run In Safe Mode?"))message_mask.fetch_or(16u);
    else message_mask.fetch_or(32u);
  }
};
#undef TRT_ONE_GPU_FIELDS
inline GpuStats gpu;
}
