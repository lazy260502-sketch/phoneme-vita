cmake_minimum_required(VERSION 3.16)

#==============================================================================
# vita-port - J2ME/MIDP on PS Vita (clean rebuild of the platform layer)
#
# Differences from midp-vita/CMakeLists.txt:
#   * sources are this directory's src/*.c (display/input/main/pcsl)
#   * libobj_no_main.a additionally drops:
#       - lfjport_fb_export.o  (empty lfjport_refresh -> src/vita_display.c)
#       - mastermode_export.o  (empty checkForSystemSignal -> src/vita_input.c)
#   * old vita_stubs.o is NOT linked (replaced by src/vita_pcsl.c)
#   * packaged internal.config/system.config come from ./config (240x320)
#==============================================================================

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please define VITASDK to point to your SDK path!")
  endif()
endif()

project(midp_vita C CXX)

include("${VITASDK}/share/vita.cmake" REQUIRED)

#==============================================================================
# Configuration
#==============================================================================
set(VITA_APP_NAME "J2ME Player")
set(VITA_TITLEID  "J2ME00001")
# ---- version marker ---------------------------------------------------
# Every release used to append its own essay + set(VITA_VERSION) above this
# point: 180 of them, and only the last one had any effect (CMake is
# last-set-wins). Those essays are preserved in PROJECT_MEMORY.md, findable
# by version number; keeping them here buried the real configuration.
# Keep this as the LAST set(VITA_VERSION) in the file.
set(VITA_VERSION  "04.97")


find_program(Java_JAR_EXECUTABLE
    NAMES jar
    PATHS $ENV{JAVA_HOME}/bin /usr/lib/jvm/*/bin /opt/jdk*/bin
    DOC   "Path to the jar executable"
)
if(NOT Java_JAR_EXECUTABLE)
    message(FATAL_ERROR "jar executable not found. Set JAVA_HOME or add JDK bin to PATH.")
endif()

set(PORT_DIR      ${CMAKE_CURRENT_SOURCE_DIR})
set(J2ME_DIR      ${PORT_DIR}/..)
set(CLDC_DIR      ${J2ME_DIR}/phoneme-cldc)
set(MIDP_DIR      ${J2ME_DIR}/phoneme-midp)
set(MIDP_BUILD    ${MIDP_DIR}/build/vita_arm)
set(CLDC_DIST     ${CLDC_DIR}/build/vita_arm/dist)

set(MIDP_OBJ_DIR  ${MIDP_BUILD}/obj/arm)
set(PCSL_LIB_DIR  ${MIDP_BUILD}/pcsl/vita_arm/lib)

link_directories(
    ${MIDP_OBJ_DIR}
    ${PCSL_LIB_DIR}
    ${CLDC_DIST}/lib
)

set(CMAKE_C_FLAGS   "${CMAKE_C_FLAGS} -Wall -Wno-unused-parameter -fomit-frame-pointer")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=c++11 -fpermissive -Wall -Wno-unused-parameter -fomit-frame-pointer")

set(MIDP_INCLUDE_DIRS
    ${MIDP_BUILD}
    ${MIDP_DIR}/src/ams/example/jams/include
    ${MIDP_DIR}/src/ams/ams_base/include
    ${MIDP_DIR}/src/ams/example/ams_common/include
    ${MIDP_DIR}/src/ams/nams/include
    ${MIDP_DIR}/src/ams/appmanager_ui_resources/include
    ${MIDP_DIR}/src/ams/suitestore/common_api/include
    ${MIDP_DIR}/src/ams/suitestore/recordstore_api/include
    ${MIDP_DIR}/src/ams/suitestore/internal_api/include
    ${MIDP_DIR}/src/ams/suitestore/installer_api/include
    ${MIDP_DIR}/src/ams/suitestore/secure_api/include
    ${MIDP_DIR}/src/ams/suitestore/task_manager_api/include
    ${MIDP_DIR}/src/ams/suitestore_javacall/include
    ${MIDP_DIR}/src/core/log_base/include
    ${MIDP_DIR}/src/core/string/include
    ${MIDP_DIR}/src/core/global_status/include
    ${MIDP_DIR}/src/core/storage/include
    ${MIDP_DIR}/src/core/vm_services/include
    ${MIDP_DIR}/src/configuration/properties_port/include
    ${MIDP_DIR}/src/events/eventsystem/include
    ${MIDP_DIR}/src/events/input_port/include
    ${MIDP_DIR}/src/events/eventqueue_port/include
    ${MIDP_DIR}/src/events/eventqueue/include
    ${MIDP_DIR}/src/events/slavemode_port/include
    ${MIDP_DIR}/src/events/mastermode_port/include
    ${MIDP_DIR}/src/highlevelui/keymap/include
    ${MIDP_DIR}/src/highlevelui/lcdlf/include
    ${MIDP_DIR}/src/highlevelui/lfjport/include
    ${MIDP_DIR}/src/lowlevelui/graphics/gx_putpixel/include
    ${MIDP_DIR}/src/lowlevelui/graphics/gx_putpixel/native
    ${MIDP_DIR}/src/lowlevelui/graphics/include
    ${MIDP_DIR}/src/lowlevelui/image_api/include
    ${MIDP_DIR}/src/lowlevelui/graphics_api/include
    ${MIDP_DIR}/src/core/kni_util/include
    ${MIDP_DIR}/src/security/crypto/include
    ${MIDP_DIR}/src/security/file_digest/include
    ${MIDP_DIR}/src/security/secure_random_port/include
    ${MIDP_DIR}/src/lowlevelui/putpixel_port/include
    ${MIDP_BUILD}/generated
    ${MIDP_BUILD}/pcsl/vita_arm/inc
    ${CLDC_DIST}/include
    ${CLDC_DIR}/src/vm/cpu/arm
    ${CLDC_DIR}/src/vm/share/natives
)

include_directories(
    ${PORT_DIR}/src
    ${MIDP_INCLUDE_DIRS}
)

set(LIBOBJ_NO_MAIN ${CMAKE_CURRENT_BINARY_DIR}/libobj_no_main.a)

add_custom_command(
    OUTPUT  ${LIBOBJ_NO_MAIN}
    COMMAND ${CMAKE_COMMAND} -E copy ${MIDP_OBJ_DIR}/libobj.a ${LIBOBJ_NO_MAIN}
    COMMAND arm-vita-eabi-ar d ${LIBOBJ_NO_MAIN} runMidlet_md.o
    COMMAND arm-vita-eabi-ar d ${LIBOBJ_NO_MAIN} lfjport_fb_export.o
    COMMAND arm-vita-eabi-ar d ${LIBOBJ_NO_MAIN} mastermode_export.o
    COMMAND arm-vita-eabi-ar d ${LIBOBJ_NO_MAIN} gxjport_text.o
    COMMAND arm-vita-eabi-ar d ${LIBOBJ_NO_MAIN} anc_st_vibrate.o
    COMMAND arm-vita-eabi-ar d ${LIBOBJ_NO_MAIN} generic_policy_load.o
    DEPENDS ${MIDP_OBJ_DIR}/libobj.a
    COMMENT "Preparing libobj_no_main.a (dropping runMidlet_md, lfjport_fb_export, mastermode_export, generic_policy_load)"
    VERBATIM
)

add_custom_target(libobj_target DEPENDS ${LIBOBJ_NO_MAIN})

add_executable(${PROJECT_NAME}
    src/vita_main.c
    src/vita_menu.c
    src/vita_font.c
    src/vita_icon.c
    src/vita_display.c
    src/vita_input.c
    src/vita_vkey.c
    src/vita_shot.c
    src/vita_pcsl.c
    src/vita_net.c
    src/vm_rom_stubs.c
    src/vita_storage.c
    src/vita_audio_javacall.c
    src/vita_wav.c
    src/vita_midi.c
    src/vita_pcm_dec.c
    src/vita_mp3.c
    src/vita_amr.c
    src/amr3gpp/interf_dec.c
    src/amr3gpp/sp_dec.c
    src/vita_aac.c
    src/vita_ogg.c
    src/vita_vibrate.c
    src/vita_permissions.c
    src/vita_lifecycle.c
    src/vita_motion.c
    src/vita_timezone.c
    src/vita_https.c
    src/vita_https_kni.c
    src/vita_jit.c
    src/vita_perf.c
    src/vita_splash.c
    src/vita_membw.c
    src/vita_diag.c
    src/vita_jitmem.c
    src/vita_media_notify.c
    src/vita_ime.c
    src/vita_gxm.c
    src/vita_gl3d.c
    src/vita_sw3d.c
    src/vita_3d.c
    src/vita_sms_javacall.c
    src/vita_checkevents.c
    src/vita_watchdog.c
    src/vita_crumb.c
    src/vita_thread_audit.c
    src/vita_kernel_forensics.c
    src/vita_trace.c
)

set(NATIVECALL_JAR ${PORT_DIR}/build/midlet/jar/NativeCallTest.jar)
set(MIDLET_JAR ${PORT_DIR}/build/midlet/jar/Hello.jar)
file(SIZE ${MIDLET_JAR} HELLO_JAR_SIZE_N)

set(VERSION_HEADER ${CMAKE_CURRENT_BINARY_DIR}/vita_version.h)
add_custom_target(gen_version ALL
    COMMAND ${CMAKE_COMMAND}
        -DVERSION_FILE=${VERSION_HEADER}
        -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}/..
        -DAPP_VER=${VITA_VERSION}
        -DAPP_NAME=${VITA_APP_NAME}
        -DHELLO_JAR_SIZE=${HELLO_JAR_SIZE_N}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/GenVersion.cmake
    BYPRODUCTS ${VERSION_HEADER}
    COMMENT "Generating vita_version.h")
add_dependencies(${PROJECT_NAME} gen_version)

target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_BINARY_DIR})

target_compile_definitions(${PROJECT_NAME} PRIVATE
    VITA_VM_CPU_AFFINITY_MASK=0)

add_dependencies(${PROJECT_NAME} libobj_target)

target_link_libraries(${PROJECT_NAME}
    -Wl,--whole-archive
    ${LIBOBJ_NO_MAIN}
    ${MIDP_OBJ_DIR}/runMidlet.o
    -Wl,--no-whole-archive
    -Wl,--allow-multiple-definition
    -Wl,--defsym=__sce_headroom=0x10000
    -Wl,--pic-veneer
    -Wl,--wrap=pte_osSemaphoreCreate
    -Wl,--wrap=sceKernelCreateThread
    -Wl,--wrap=sceKernelStartThread
    -Wl,--wrap=png_read_image
    -Wl,--wrap=sceIoOpen
    -Wl,--wrap=sceIoClose
    -Wl,--wrap=sceIoRead
    -Wl,--wrap=sceIoWrite
    -Wl,--wrap=sceIoPwrite
    -Wl,--wrap=sceIoLseek
    -Wl,--wrap=sceIoSync
    -Wl,--wrap=sceIoRemove
    -Wl,--wrap=sceIoMkdir
    -Wl,--wrap=sceIoDopen
    -Wl,--wrap=sceIoDread
    -Wl,--wrap=sceIoDclose
    -Wl,--wrap=sceIoGetstat
    -Wl,--wrap=sceKernelDelayThread
    -Wl,--wrap=sceDisplaySetFrameBuf
    -Wl,--wrap=sceDisplayWaitVblankStart
    -Wl,--wrap=sceCtrlPeekBufferPositive
    -Wl,--wrap=sceTouchPeek
    -Wl,--wrap=sceKernelLockMutex
    -Wl,--wrap=sceKernelUnlockMutex
    -Wl,--wrap=sceKernelTryLockMutex
    -Wl,--wrap=sceKernelLockLwMutex
    -Wl,--wrap=sceKernelUnlockLwMutex
    -Wl,--wrap=sceKernelTryLockLwMutex
    -Wl,--wrap=sceKernelWaitSema
    -Wl,--wrap=sceKernelPollSema
    -Wl,--wrap=sceKernelSignalSema
    -Wl,--wrap=sceKernelPollEventFlag
    -Wl,--wrap=sceKernelSetEventFlag
    -Wl,--wrap=sceKernelClearEventFlag
    -Wl,--wrap=sceKernelSignalCond
    -Wl,--wrap=sceKernelSendSignal
    -Wl,--wrap=sceKernelWaitThreadEndCB
    -Wl,--wrap=sceKernelSendMsgPipe
    -Wl,--wrap=sceKernelReceiveMsgPipe
    -Wl,--wrap=sceKernelDelayThreadCB
    -Wl,--wrap=sceIoSyncByFd
    -Wl,--wrap=sceIoLseek32
    -Wl,--wrap=sceIoRename
    -Wl,--wrap=sceIoRmdir
    -Wl,--wrap=sceIoChstat
    -Wl,--wrap=sceIoChstatByFd
    -Wl,--wrap=sceIoGetstatByFd
    -Wl,--wrap=sceIoDevctl
    -Wl,--wrap=sceAudioOutOutput
    -Wl,--wrap=sceNetEpollWait
    -Wl,--wrap=sceKernelExitDeleteThread
    -Wl,--wrap=sceKernelExitProcess
    -Wl,--start-group
    ${PCSL_LIB_DIR}/libpcsl_multimedia.a
    -lcldc_vm
    -lcldc_vm_ani
    -lcldc_vm_anix
    -lcldc_vmtest
    -lpthread
    -lstdc++
    -Wl,--end-group
)

set_property(TARGET ${PROJECT_NAME} APPEND PROPERTY LINK_DEPENDS
    ${CLDC_DIST}/lib/libcldc_vm.a
    ${CLDC_DIST}/lib/libcldc_vm_ani.a
    ${CLDC_DIST}/lib/libcldc_vm_anix.a
    ${CLDC_DIST}/lib/libcldc_vmtest.a
    ${PCSL_LIB_DIR}/libpcsl_multimedia.a
)

target_link_libraries(${PROJECT_NAME}
    pcsl_string
    pcsl_file
    pcsl_memory
    pcsl_network
    pcsl_print
    pcsl_escfilenames
    png
    z
    SceDisplay_stub
    SceCtrl_stub
    SceTouch_stub
    SceMotion_stub
    SceNet_stub
    SceNetCtl_stub
    SceLibKernel_stub
    SceSysmodule_stub
    SceAppMgr_stub
    SceGxm_stub
    SceAudio_stub
    SceHttp_stub
    SceAudiodec_stub
    ScePower_stub
    SceCommonDialog_stub
    SceAppUtil_stub
    SceSysmem_stub
    SceRtc_stub
    SceMotion_stub
    SceLibMonoBridge_stub_weak
    SceKernelThreadMgr_stub
    SceKernelModulemgr_stub
    kubridge_stub
    vitaGL
    vitashark
    SceShaccCgExt
    mathneon
    taihen_stub
    SceShaccCg_stub
    SceKernelDmacMgr_stub
    SceGxm_stub
    SceDisplay_stub
    SceAppMgr_stub
    SceSysmem_stub
    stdc++
    m
)

vita_create_self(${PROJECT_NAME}.self ${PROJECT_NAME} UNSAFE)

set(MIDP_SYSTEM_JAR ${MIDP_BUILD}/midp_system.jar)

file(GLOB_RECURSE MIDP_SYSTEM_JAR_CLASSES ${MIDP_BUILD}/classes/*.class)
file(GLOB_RECURSE MIDP_SYSTEM_JAR_RESOURCES
    ${MIDP_DIR}/src/highlevelui/lcdlf/lfjava/resource/*)

add_custom_command(
    OUTPUT  ${MIDP_SYSTEM_JAR}
    COMMAND ${Java_JAR_EXECUTABLE} cf ${MIDP_SYSTEM_JAR} -C ${MIDP_BUILD}/classes .
            -C ${MIDP_DIR}/src/highlevelui/lcdlf/lfjava/resource .
    DEPENDS ${MIDP_SYSTEM_JAR_CLASSES} ${MIDP_SYSTEM_JAR_RESOURCES}
            ${MIDP_BUILD}/classes
    COMMENT "Repackaging midp_system.jar with cldc + midp classes + chameleon skin resources"
    VERBATIM
)
add_custom_target(midp_system_jar ALL DEPENDS ${MIDP_SYSTEM_JAR})

if(NOT EXISTS ${MIDLET_JAR})
    message(STATUS "Hello.jar missing at ${MIDLET_JAR}, will try build_jar.sh")
    execute_process(
        COMMAND bash ${PORT_DIR}/build_jar.sh
        WORKING_DIRECTORY ${PORT_DIR}
        RESULT_VARIABLE JAR_BUILD_RES
    )
    if(NOT EXISTS ${MIDLET_JAR})
        message(FATAL_ERROR "Hello.jar could not be built (see build_jar.sh output).")
    endif()
endif()

file(GLOB VITA_SKIN_PNGS
    ${MIDP_DIR}/src/highlevelui/lcdlf/lfjava/resource/skin/*.png)

set(VITA_SKIN_FILE_ARGS "")
foreach(_png ${VITA_SKIN_PNGS})
    get_filename_component(_name ${_png} NAME)
    list(APPEND VITA_SKIN_FILE_ARGS FILE ${_png} data/J2ME00001/lib/${_name})
endforeach()

vita_create_vpk(${PROJECT_NAME}.vpk ${VITA_TITLEID} ${PROJECT_NAME}.self
    VERSION  ${VITA_VERSION}
    NAME     ${VITA_APP_NAME}
    FILE     ${PORT_DIR}/assets/sce_sys/icon0.png                         sce_sys/icon0.png
    FILE     ${PORT_DIR}/assets/sce_sys/livearea/contents/bg.png          sce_sys/livearea/contents/bg.png
    FILE     ${PORT_DIR}/assets/sce_sys/livearea/contents/startup.png     sce_sys/livearea/contents/startup.png
    FILE     ${PORT_DIR}/assets/sce_sys/livearea/contents/template.xml    sce_sys/livearea/contents/template.xml
    FILE     ${PORT_DIR}/config/internal.config          data/J2ME00001/lib/internal.config
    FILE     ${PORT_DIR}/config/internal.landscape.config data/J2ME00001/lib/internal.landscape.config
    FILE     ${PORT_DIR}/config/system.config            data/J2ME00001/lib/system.config
    FILE     ${MIDP_SYSTEM_JAR}                  data/J2ME00001/midp_system.jar
    FILE     ${PORT_DIR}/config/fontbitmap.bin    data/J2ME00001/fontbitmap.bin
    FILE     ${MIDLET_JAR}                       data/J2ME00001/Hello.jar
    FILE     ${NATIVECALL_JAR}                   data/J2ME00001/NativeCallTest.jar
    FILE     ${PORT_DIR}/assets/TimGM6mb.sf2     data/J2ME00001/TimGM6mb.sf2
    FILE     ${PORT_DIR}/kernel/kubridge.skprx   kubridge.skprx
    ${VITA_SKIN_FILE_ARGS}
)

add_custom_target(vpk_out_copy ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${PORT_DIR}/out/vpk
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}.vpk
            ${PORT_DIR}/out/vpk/midp_vita.vpk
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}.vpk
            ${PORT_DIR}/out/vpk/midp_vita_v${VITA_VERSION}.vpk
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}
            ${PORT_DIR}/out/vpk/midp_vita_v${VITA_VERSION}.sym
    DEPENDS ${PROJECT_NAME}.vpk-vpk
    COMMENT "Copying VPK to out/vpk/ (midp_vita.vpk + midp_vita_v${VITA_VERSION}.vpk + .sym)"
)

install(FILES ${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}.vpk
        DESTINATION .
        RENAME ${VITA_TITLEID}.vpk)

