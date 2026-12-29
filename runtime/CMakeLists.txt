add_library(recomp_runtime STATIC
  src/memory.cpp
  src/heap.cpp
  src/loader.cpp
  src/dispatch.cpp
  src/thread.cpp
  src/cpu.cpp
  src/seh.cpp)
if(NOT DIRT2_SWITCH_RELEASE)
  target_sources(recomp_runtime PRIVATE src/watch.cpp src/profiler.cpp src/profiler_switch.cpp)
endif()
if(WIN32)
  target_sources(recomp_runtime PRIVATE src/win_backtrace.cpp src/host_lock_win.cpp)
  # 64-bit file offsets and the POSIX *_r time functions, for the shims as well.
  target_compile_definitions(recomp_runtime PUBLIC _FILE_OFFSET_BITS=64 _POSIX_THREAD_SAFE_FUNCTIONS=200112L
    NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
target_include_directories(recomp_runtime PUBLIC include)
target_compile_options(recomp_runtime PRIVATE -Wall -Wno-unused-parameter)
find_package(Threads REQUIRED)
target_link_libraries(recomp_runtime PUBLIC Threads::Threads)
