# Windows host layer: guest memory, threads, SEH frames, crash reports and file
# access. Runs without the game, a display or any third-party library:
#   cmake -S tests/windows -B build/windows-tests -G Ninja --toolchain ../../platform/windows/toolchain.cmake
#   cmake --build build/windows-tests && ctest --test-dir build/windows-tests --output-on-failure
cmake_minimum_required(VERSION 3.25)
project(Dirt2WindowsTests LANGUAGES C CXX RC)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
enable_testing()

set(_root "${CMAKE_CURRENT_LIST_DIR}/../..")
if(NOT TARGET recomp_runtime)
  add_subdirectory("${_root}/runtime" runtime)
endif()
add_executable(windows_host test_host.cpp "${_root}/platform/windows/dirt2.rc"
  "${_root}/shims/core.cpp" "${_root}/shims/vfs.cpp" "${_root}/shims/host_fs_win.cpp"
  "${_root}/shims/kernel32/file.cpp" "${_root}/shims/kernel32/sync.cpp" "${_root}/shims/kernel32/memory.cpp"
  "${_root}/shims/kernel32/process.cpp" "${_root}/shims/kernel32/locale.cpp"
  "${_root}/shims/misc/misc.cpp" "${_root}/shims/ws2_32/ws2_32.cpp")
target_compile_options(windows_host PRIVATE -Wall -Wno-unused-parameter)
target_link_libraries(windows_host PRIVATE recomp_runtime)

foreach(case memory threads frames files network)
  add_test(NAME windows_${case} COMMAND windows_host ${case})
endforeach()
# These end the process: the report on stderr, with a line of the host backtrace,
# and the exit code are what is checked.
set(_trace "windows_host\\.exe\\+0x[0-9a-f]+")
foreach(case crash guest_crash overflow fatal)
  add_test(NAME windows_${case} COMMAND windows_host child ${case})
endforeach()
set_tests_properties(windows_crash PROPERTIES
  PASS_REGULAR_EXPRESSION "CRASH \\(thread 0\\): exception C0000005 writing at host.*${_trace}.*exit code C0000005")
set_tests_properties(windows_guest_crash PROPERTIES
  PASS_REGULAR_EXPRESSION "exception C0000005 reading at host [0-9a-fA-Fx]+ \\(guest 0x00000010\\).*eax=0000002A.*${_trace}.*exit code C0000005")
set_tests_properties(windows_overflow PROPERTIES
  PASS_REGULAR_EXPRESSION "CRASH \\(thread [1-9][0-9]*\\): exception C00000FD.*${_trace}.*exit code C00000FD")
# ebx points at memory that was never committed: the report must survive it.
set_tests_properties(windows_fatal PROPERTIES
  PASS_REGULAR_EXPRESSION "FATAL.*test message 7.*ebx=70000000.*stack:.*${_trace}.*exit code 00000003")
set_property(TEST windows_memory windows_threads windows_frames windows_files windows_network
  windows_crash windows_guest_crash windows_overflow windows_fatal PROPERTY TIMEOUT 30)

# LAN play: copies of the game finding and talking to each other.
add_executable(lan_link "${_root}/tests/xlive/test_lan_link.cpp" "${_root}/shims/xlive/lan_link.cpp")
target_include_directories(lan_link PRIVATE "${_root}")
target_compile_options(lan_link PRIVATE -Wall -Wextra)
target_link_libraries(lan_link PRIVATE ws2_32 iphlpapi)
add_test(NAME lan_link COMMAND lan_link)
set_tests_properties(lan_link PROPERTIES TIMEOUT 60 RUN_SERIAL ON)

# Taking over the original game's profiles.
add_executable(import_saves test_import_saves.cpp "${_root}/platform/windows/import_saves.cpp"
  "${_root}/platform/windows/dirt2.rc")
target_include_directories(import_saves PRIVATE "${_root}")
target_compile_options(import_saves PRIVATE -Wall -Wextra)
target_link_libraries(import_saves PRIVATE bcrypt)
add_test(NAME import_saves COMMAND import_saves)
set_tests_properties(import_saves PROPERTIES TIMEOUT 30)
