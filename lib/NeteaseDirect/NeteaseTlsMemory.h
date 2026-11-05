#pragma once
#if CROSSPOINT_CAP_NETEASE
#include <cstddef>
#include <cstdint>
namespace neteaseTlsMemory {
// The single foreground NetEase worker owns this routing window. Other tasks
// keep the SDK's allocator. Freeing remains the SDK's heap_caps_free path.
void enter();
void leave();
uint32_t allocations();
size_t bytes();
}  // namespace neteaseTlsMemory
#endif
