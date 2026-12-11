cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
endif()
project(SlamVision C)
include("${VITASDK}/share/vita.cmake" REQUIRED)
include(${CMAKE_SOURCE_DIR}/certs.cmake)

set(VITA_APP_NAME "SlamVision")
set(VITA_TITLEID  "SLAMV0001")
set(VITA_VERSION  "01.00")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wall -O2 -std=gnu11")

add_executable(slamvision src/main.c src/hd.c src/hd_logic.c src/bars.c src/intro.c src/mp4fix.c src/mp4index.c src/api.c src/net.c src/stream.c src/cJSON.c src/cacert_pem.c)
target_link_libraries(slamvision
  vita2d curl ssl crypto zstd freetype bz2 png jpeg z m pthread
  taihen_stub SceVideodec_stub SceAvcodec_stub SceKernelModulemgr_stub
  SceAvPlayer_stub SceAudio_stub SceGxm_stub SceDisplay_stub SceCtrl_stub SceSysmodule_stub
  SceRtc_stub SceNet_stub SceNetCtl_stub ScePower_stub SceAppMgr_stub SceCommonDialog_stub
  SceShellSvc_stub ScePgf_stub ScePvf_stub SceLibKernel_stub SceKernelThreadMgr_stub SceSysmem_stub)
vita_create_self(eboot.bin slamvision)
vita_create_vpk(SlamVision.vpk ${VITA_TITLEID} eboot.bin
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE sce_sys/icon0.png sce_sys/icon0.png
  FILE sce_sys/pic0.png sce_sys/pic0.png
  FILE sce_sys/livearea/contents/bg.png sce_sys/livearea/contents/bg.png
  FILE sce_sys/livearea/contents/startup.png sce_sys/livearea/contents/startup.png
  FILE sce_sys/livearea/contents/template.xml sce_sys/livearea/contents/template.xml
  FILE assets/intro_logo.png assets/intro_logo.png
  FILE assets/intro_tag.png assets/intro_tag.png
  FILE assets/intro_credit.png assets/intro_credit.png
  FILE assets/font_title.png assets/font_title.png
  FILE assets/font_text.png assets/font_text.png
  FILE assets/font_label.png assets/font_label.png
  FILE assets/tv_static.png assets/tv_static.png
  ${CERT_FILES})
