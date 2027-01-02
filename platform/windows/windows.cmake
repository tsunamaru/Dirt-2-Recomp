# Windows x86_64 executable (included from the top-level CMakeLists when
# DIRT2_WINDOWS). Built with platform/windows/toolchain.cmake.
if(NOT MINGW OR NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
  message(FATAL_ERROR "Windows needs LLVM Clang targeting MinGW: use the windows-x64 preset")
endif()
enable_language(RC)
add_executable(dirt2 WIN32 platform/sdl/sdl_main.cpp platform/windows/services.cpp platform/windows/import_saves.cpp
  platform/windows/dirt2.rc)
set_source_files_properties(platform/windows/dirt2.rc PROPERTIES
  OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/dirt2.manifest)
target_compile_definitions(dirt2 PRIVATE DIRT2_DEFAULT_DX11=1)
target_link_libraries(dirt2 PRIVATE dirt2_shims dirt2_shims_d3d11 dirt2_gen recomp_runtime dxvk_d3d9 SDL3::SDL3
  ole32 uuid bcrypt comctl32 dwmapi uxtheme ws2_32 iphlpapi)
# Community gamepad mappings, loaded from next to the executable at startup.
add_custom_command(TARGET dirt2 POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/SDL_GameControllerDB/gamecontrollerdb.txt $<TARGET_FILE_DIR:dirt2>)
