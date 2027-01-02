# Linux x86_64 executable (included from the top-level CMakeLists when DIRT2_LINUX).
# preserve_none (RECOMP_FN) needs Clang 19.
if(NOT CMAKE_C_COMPILER_ID STREQUAL "Clang" OR CMAKE_C_COMPILER_VERSION VERSION_LESS 19)
  message(FATAL_ERROR "Linux needs Clang 19 or later: use the linux-x64 preset")
endif()
add_executable(dirt2 platform/sdl/sdl_main.cpp platform/linux/services.cpp)
target_compile_definitions(dirt2 PRIVATE DIRT2_DEFAULT_DX11=1)
target_link_libraries(dirt2 PRIVATE dirt2_shims dirt2_shims_d3d11 dirt2_gen recomp_runtime dxvk_d3d9 SDL3::SDL3)
# Much faster than GNU ld with this much debug information.
include(CheckLinkerFlag)
check_linker_flag(CXX "-fuse-ld=lld" DIRT2_HAVE_LLD)
if(DIRT2_HAVE_LLD)
  target_link_options(dirt2 PRIVATE "-fuse-ld=lld")
endif()
# Community gamepad mappings, loaded from next to the executable at startup.
add_custom_command(TARGET dirt2 POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/SDL_GameControllerDB/gamecontrollerdb.txt $<TARGET_FILE_DIR:dirt2>)
