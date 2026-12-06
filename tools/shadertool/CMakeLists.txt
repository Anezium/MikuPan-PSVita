cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain")
endif()

project(ffv_shadertool C)

include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

add_executable(ffv_shadertool main.c)
target_link_libraries(ffv_shadertool
  SceGxm_stub vitashark SceShaccCgExt taihen_stub SceShaccCg_stub
  SceLibKernel_stub SceIofilemgr_stub m)

vita_create_self(eboot.bin ffv_shadertool UNSAFE)

set(SHADER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../vita/shaders")
set(SHADER_FILES
  clear_v clear_f
  sprite_v sprite_fast_f sprite_f sprite_alpha_f heat_haze_f finder_blur_f
  untex_v untex_f
  bbox_v
  mesh_0x2_v mesh_0xA_v mesh_0x12_v
  mesh_opaque_fast_f mesh_opaque_spot1_f mesh_opaque_spot_f mesh_opaque_f
  mesh_cutout_fast_f mesh_cutout_spot1_f mesh_cutout_spot_f mesh_cutout_f
  mesh_shadow_caster_f mesh_mirror_f
  shadow_sil_v shadow_sil_f
  shadow_recv_v shadow_recv_f
  postprocess_fast_f postprocess_f
)

set(VPK_FILE_ARGS "")
foreach(S IN LISTS SHADER_FILES)
  list(APPEND VPK_FILE_ARGS FILE "${SHADER_DIR}/${S}.cg" "shaders/${S}.cg")
endforeach()

vita_create_vpk(ffv_shadertool.vpk FFVSSH001 eboot.bin
  VERSION 01.00
  NAME "FFV Shader Tool"
  ${VPK_FILE_ARGS}
)
