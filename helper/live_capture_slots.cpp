// The places in Direct3D 12's interfaces (vtable slots) that live_capture.cpp watches, taken from
// the C declarations of the interfaces (their Vtbl structs) rather than counted by hand.

#if defined(_WIN64)
#define CINTERFACE
#include <d3d12.h>

#include <cstddef>

namespace live_capture::slots {

int deviceCreateRenderTargetView() { return offsetof(ID3D12DeviceVtbl, CreateRenderTargetView) / sizeof(void*); }
int listResourceBarrier() { return offsetof(ID3D12GraphicsCommandListVtbl, ResourceBarrier) / sizeof(void*); }
int queueExecuteCommandLists() { return offsetof(ID3D12CommandQueueVtbl, ExecuteCommandLists) / sizeof(void*); }
int list7Barrier() { return offsetof(ID3D12GraphicsCommandList7Vtbl, Barrier) / sizeof(void*); }

}  // namespace live_capture::slots
#endif
