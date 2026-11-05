"""Exercise the production worker-scoped allocator with a constrained heap."""
from pathlib import Path
import unittest
from test_reading_ui_regressions import run_cpp
ROOT=Path(__file__).resolve().parents[2]
class NeteaseTlsMemoryTest(unittest.TestCase):
 def test_worker_isolation_zeroing_overflow_and_fallback(self):
  source=(ROOT/'lib/NeteaseDirect/NeteaseTlsMemory.cpp').read_text()
  source='\n'.join(line for line in source.splitlines() if not line.startswith('#include'))
  cpp=r'''
#include <atomic>
#include <limits>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cassert>
using TaskHandle_t=void*;
void* current=(void*)1;
TaskHandle_t xTaskGetCurrentTaskHandle(){return current;}
constexpr int MALLOC_CAP_SPIRAM=4,MALLOC_CAP_8BIT=2;
int internalCalls=0,externalCalls=0;bool externalFails=false;
extern "C" void* __real_esp_mbedtls_mem_calloc(size_t n,size_t s){++internalCalls;return calloc(n,s);}
void* heap_caps_calloc(size_t n,size_t s,int caps){assert(caps==(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));++externalCalls;return externalFails?nullptr:calloc(n,s);}
'''+source+r'''
void releaseZeroed(void* p,size_t n){assert(p);for(size_t i=0;i<n;++i)assert(static_cast<unsigned char*>(p)[i]==0);free(p);}
int main(){
 releaseZeroed(__wrap_esp_mbedtls_mem_calloc(1,16384),16384);assert(internalCalls==1&&externalCalls==0);
 neteaseTlsMemory::enter();releaseZeroed(__wrap_esp_mbedtls_mem_calloc(2,8192),16384);
 assert(externalCalls==1&&internalCalls==1&&neteaseTlsMemory::allocations()==1&&neteaseTlsMemory::bytes()==16384);
 releaseZeroed(__wrap_esp_mbedtls_mem_calloc(1,128),128);assert(internalCalls==2);
 current=(void*)2;releaseZeroed(__wrap_esp_mbedtls_mem_calloc(1,16384),16384);assert(internalCalls==3&&externalCalls==1);
 current=(void*)1;externalFails=true;releaseZeroed(__wrap_esp_mbedtls_mem_calloc(1,16384),16384);
 assert(internalCalls==4&&externalCalls==2&&neteaseTlsMemory::allocations()==1);
 assert(!__wrap_esp_mbedtls_mem_calloc(std::numeric_limits<size_t>::max(),2));assert(internalCalls==4&&externalCalls==2);
 neteaseTlsMemory::leave();releaseZeroed(__wrap_esp_mbedtls_mem_calloc(1,16384),16384);assert(internalCalls==5);
}
'''
  run_cpp(cpp,defines=['CROSSPOINT_CAP_NETEASE=1'])
