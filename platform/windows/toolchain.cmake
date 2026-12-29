# Windows x86_64: LLVM Clang with the headers and libraries of a MinGW-w64
# install (UCRT, posix threads, SEH). Set LLVM_ROOT or MINGW_ROOT in the
# environment when they are not in the default places below, and MSYS2_ROOT for
# its pkgconf (CMake rejects the pkg-config that comes with Strawberry Perl).
#
# Not GCC: GCC for MinGW (seen with 13.2 and 16.2) points several weak functions
# of one file at the first of them, so the lifter's import stubs in imports.c
# would report the wrong import.
if(NOT DEFINED DIRT2_MINGW_ROOT)
  foreach(_root "$ENV{MINGW_ROOT}" "C:/ProgramData/mingw64/mingw64")
    if(_root AND EXISTS "${_root}/x86_64-w64-mingw32/include/_mingw.h")
      file(TO_CMAKE_PATH "${_root}" _root)
      set(DIRT2_MINGW_ROOT "${_root}" CACHE PATH "MinGW-w64 install")
      break()
    endif()
  endforeach()
endif()
if(NOT DIRT2_MINGW_ROOT)
  message(FATAL_ERROR "MinGW-w64 not found: set MINGW_ROOT to the folder with x86_64-w64-mingw32 in it")
endif()
set(CMAKE_TRY_COMPILE_PLATFORM_VARIABLES DIRT2_MINGW_ROOT)

find_program(DIRT2_CLANG clang HINTS "$ENV{LLVM_ROOT}/bin" "$ENV{ProgramFiles}/LLVM/bin" REQUIRED)
find_program(PKG_CONFIG_EXECUTABLE pkgconf
  HINTS "$ENV{MSYS2_ROOT}/ucrt64/bin" C:/tools/msys64/ucrt64/bin C:/msys64/ucrt64/bin)
get_filename_component(_llvm_bin "${DIRT2_CLANG}" DIRECTORY)
set(CMAKE_C_COMPILER "${DIRT2_CLANG}")
set(CMAKE_CXX_COMPILER "${_llvm_bin}/clang++.exe")
set(CMAKE_RC_COMPILER "${DIRT2_MINGW_ROOT}/bin/windres.exe")
set(CMAKE_C_COMPILER_TARGET x86_64-w64-mingw32)
set(CMAKE_CXX_COMPILER_TARGET x86_64-w64-mingw32)
set(CMAKE_SYSROOT "${DIRT2_MINGW_ROOT}")
# Static: the executable needs no MinGW DLLs next to it. libstdc++ needs
# winpthreads, which GCC links by itself but Clang does not.
set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld -static -lpthread")
