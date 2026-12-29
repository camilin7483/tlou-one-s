#pragma once
// The One S host uses the original D3D12 fixed-state rules for CPU-visible
// transfer buffers. Restrict the fix to COMMON, preserve unrelated requests.
namespace trt_one_s {
inline bool fix_transfer_state(D3D12_HEAP_TYPE type,D3D12_RESOURCE_DIMENSION dim,
                               D3D12_RESOURCE_STATES& state){
  if(dim!=D3D12_RESOURCE_DIMENSION_BUFFER || state!=D3D12_RESOURCE_STATE_COMMON)return false;
  if(type==D3D12_HEAP_TYPE_READBACK)state=D3D12_RESOURCE_STATE_COPY_DEST;
  else if(type==D3D12_HEAP_TYPE_UPLOAD)state=D3D12_RESOURCE_STATE_GENERIC_READ;
  else return false;
  return true;
}
inline bool safe_transfer_flags(D3D12_HEAP_TYPE type,D3D12_RESOURCE_DIMENSION dim,
                                D3D12_HEAP_FLAGS& flags){
  if(dim!=D3D12_RESOURCE_DIMENSION_BUFFER ||
    (type!=D3D12_HEAP_TYPE_READBACK && type!=D3D12_HEAP_TYPE_UPLOAD) ||
    !(flags&D3D12_HEAP_FLAG_CREATE_NOT_ZEROED))return false;
  flags=static_cast<D3D12_HEAP_FLAGS>(static_cast<UINT>(flags)&~static_cast<UINT>(D3D12_HEAP_FLAG_CREATE_NOT_ZEROED));
  return true;
}
}
