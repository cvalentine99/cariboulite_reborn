# Check if 64-bit std::atomic requires linking -latomic (needed on 32-bit ARMv6/ARMv7)
include(CheckCXXSourceCompiles)
include(CheckLibraryExists)

function(check_working_cxx_atomics64 varname)
  set(OLD_CMAKE_REQUIRED_FLAGS ${CMAKE_REQUIRED_FLAGS})
  set(CMAKE_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS} -std=c++11")
  check_cxx_source_compiles("
#include <atomic>
#include <cstdint>
std::atomic<uint64_t> x{0};
int main() {
    uint64_t i = x.load(std::memory_order_relaxed);
    x.fetch_add(1, std::memory_order_relaxed);
    return (int)i;
}
" ${varname})
  set(CMAKE_REQUIRED_FLAGS ${OLD_CMAKE_REQUIRED_FLAGS})
endfunction()

set(CARIBOULITE_ATOMIC_LIB "")
check_working_cxx_atomics64(HAVE_CXX_ATOMICS64_WITHOUT_LIB)
if(NOT HAVE_CXX_ATOMICS64_WITHOUT_LIB)
  check_library_exists(atomic __atomic_load_8 "" HAVE_LIBATOMIC)
  if(HAVE_LIBATOMIC)
    set(CARIBOULITE_ATOMIC_LIB atomic)
  endif()
endif()
