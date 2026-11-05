#include "NeteaseTlsMemory.h"
#if CROSSPOINT_CAP_NETEASE
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>
#include <limits>

namespace {
std::atomic<TaskHandle_t> owner{nullptr};
std::atomic<uint32_t> externalAllocations{0};
std::atomic<size_t> externalBytes{0};
}  // namespace
namespace neteaseTlsMemory {
void enter() {
  externalAllocations = 0;
  externalBytes = 0;
  owner = xTaskGetCurrentTaskHandle();
}
void leave() { owner = nullptr; }
uint32_t allocations() { return externalAllocations.load(); }
size_t bytes() { return externalBytes.load(); }
}  // namespace neteaseTlsMemory

extern "C" void* __real_esp_mbedtls_mem_calloc(size_t n, size_t size);
extern "C" void* __wrap_esp_mbedtls_mem_calloc(size_t n, size_t size) {
  if (size && n > std::numeric_limits<size_t>::max() / size) return nullptr;
  const auto task = owner.load();
  // A TLS record is 16 KiB in this prebuilt SDK. Prefer PSRAM for large
  // ordinary TLS allocations, leaving small objects and every other task on
  // the unchanged SDK path. No global allocator pointers are modified.
  if (task && task == xTaskGetCurrentTaskHandle() && n * size >= 1024) {
    if (void* memory = heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) {
      externalAllocations.fetch_add(1);
      externalBytes.fetch_add(n * size);
      return memory;
    }
  }
  return __real_esp_mbedtls_mem_calloc(n, size);
}
#endif
