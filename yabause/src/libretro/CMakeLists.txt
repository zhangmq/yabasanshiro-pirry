# libretro core — independent CMake project (offline dev build).
# Build it with ./build-libretro.sh at the repository root (see its header).
cmake_minimum_required(VERSION 3.16)
project(yabasanshiro_libretro C CXX ASM)

set(CMAKE_C_STANDARD 99)
if(NOT CMAKE_BUILD_TYPE)
   set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# Link-time optimization across the whole core.  -fno-semantic-interposition
# is what makes it useful here: without it GCC keeps internal calls
# preemptible, so they go through the PLT and cannot be inlined.  The option is
# off by default so other build lanes are unchanged unless they opt in.
option(YAB_LTO "Enable link-time optimization in the libretro core" OFF)
if(YAB_LTO)
   if(NOT CMAKE_C_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
      message(FATAL_ERROR "YAB_LTO requires GCC or Clang")
   endif()
   add_compile_options(
      "$<$<COMPILE_LANGUAGE:C>:-flto>"
      "$<$<COMPILE_LANGUAGE:CXX>:-flto>"
      "$<$<COMPILE_LANGUAGE:C>:-fno-semantic-interposition>"
      "$<$<COMPILE_LANGUAGE:CXX>:-fno-semantic-interposition>")
   add_link_options(-flto)
endif()

# Dependencies: the SAME sources and pins the standalone uses, so the two builds
# can never drift apart:
#   libchdr  devmiyax/libchdr @ 074ff1614f2a685f2b5a95b0e788bff6297d5680
#            (yabause/CMake/Packages/external_libchdr.cmake GIT_TAG)
#   zlib     madler/zlib      @ 50893291621658f355bc5b4d450a8d06a563053d  (zlib 1.2.8,
#            yabause/CMake/Packages/external_zlib.cmake ZLIB_TAG)
#   musashi  generated m68kops*.c from the standalone's m68kmake run
# They are checked out into YAB_DEPS_CACHE (daily dev: reused, no network) and
# built here from source; `build-libretro.sh --release` starts from a fresh cache
# so everything is fetched online.
set(YAB_DEPS_CACHE "${CMAKE_CURRENT_SOURCE_DIR}/../../../deps" CACHE PATH "dependency source cache")
set(LIBCHDR_ROOT "${YAB_DEPS_CACHE}/libchdr")
set(LIBCHDR_SRC  "${LIBCHDR_ROOT}/src")
set(ZLIB_ROOT    "${YAB_DEPS_CACHE}/zlib")
set(MUSASHI_GEN  "${YAB_DEPS_CACHE}/musashi")

if(NOT DEFINED H700_DEPS)
  if(DEFINED DEPS)
    set(H700_DEPS ${DEPS})
  elseif(DEFINED ENV{H700_DEPS})
    set(H700_DEPS $ENV{H700_DEPS})
  endif()
endif()
set(ENGINE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/..)
# Android (bionic) builds take GLES3/EGL from the NDK; the H700 vendor sysroot
# must stay out of the include path there (toolchains/aarch64-android.cmake).
if(YAB_ANDROID)
  set(YAB_VENDOR_INCLUDES "")
else()
  set(YAB_VENDOR_INCLUDES ${H700_DEPS}/include)
endif()
# Build both dependencies from source in this tree: the core is a shared object,
# so everything it links must be PIC (the standalone's archives are not).
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT EXISTS "${LIBCHDR_ROOT}/CMakeLists.txt")
  message(FATAL_ERROR "libchdr sources missing at ${LIBCHDR_ROOT} (run ./build-libretro.sh)")
endif()
if(NOT EXISTS "${ZLIB_ROOT}/CMakeLists.txt")
  message(FATAL_ERROR "zlib sources missing at ${ZLIB_ROOT} (run ./build-libretro.sh)")
endif()
add_subdirectory(${LIBCHDR_ROOT} ${CMAKE_BINARY_DIR}/libchdr)

# zlib is built as an ExternalProject in its own tree, exactly like the
# standalone does it: the engine must link zlib 1.2.8, while libchdr brings its
# own bundled copy for the CHD codecs. Doing it in-tree would clash on the
# "zlib" target name.
include(ExternalProject)
if(CMAKE_CROSSCOMPILING)
  get_filename_component(YAB_TCHAIN "${CMAKE_TOOLCHAIN_FILE}" REALPATH BASE_DIR "${CMAKE_BINARY_DIR}")
  set(YAB_EP_TOOLCHAIN -DCMAKE_TOOLCHAIN_FILE=${YAB_TCHAIN} -DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM})
else()
  set(YAB_EP_TOOLCHAIN "")
endif()
set(ZLIB_INSTALL ${CMAKE_BINARY_DIR}/zlib/install)
# zlib 1.2.8's shared library carries a version script that lists gz_intmax,
# which this build does not define.  glibc's ld tolerates that, Android's lld
# does not; only the static archive is linked into the core, so tell the linker
# to ignore the stale entry.
if(YAB_ANDROID)
  set(YAB_EP_EXTRA_ARGS -DCMAKE_SHARED_LINKER_FLAGS=-Wl,--undefined-version)
else()
  set(YAB_EP_EXTRA_ARGS "")
endif()
ExternalProject_Add(zlib_ep
  NAME zlib   # libchdr already owns a "zlib" target
  SOURCE_DIR ${ZLIB_ROOT}
  DOWNLOAD_COMMAND ""
  UPDATE_COMMAND ""
  CMAKE_ARGS -DCMAKE_INSTALL_PREFIX=${ZLIB_INSTALL}
             -DCMAKE_BUILD_TYPE=Release
             -DCMAKE_POSITION_INDEPENDENT_CODE=ON
             ${YAB_EP_EXTRA_ARGS}
             ${YAB_EP_TOOLCHAIN}
  BUILD_BYPRODUCTS ${ZLIB_INSTALL}/lib/libz.a)

# The SH-2 dynarec needs one host helper library per architecture.  The define
# below is the switch the backend headers see: AARCH64 picks the AArch64
# numbers, DYN_BACKEND_X64 the x86-64 ones.  DYN_BACKEND_X64 is deliberately
# not the compiler's __x86_64__: a front end that compiles the dynarec but does
# not link dynalib_x64.S must fail in backend/dyn_backend.h, not link a JIT
# that is built from another host's byte counts.
#   aarch64 -> dynalib_arm64.s  (hand-written AArch64 snippets; production)
#   x86-64  -> dynalib_x64.S    (structural helpers + generated snippets;
#                                host testing only, see dyn_backend_x64.h)
if("${CMAKE_SYSTEM_PROCESSOR}" MATCHES "^(aarch64|arm64)")
   set(YAB_DYN_BACKEND_DEFS AARCH64)
   set(YAB_DYN_HELPER_ASM ${ENGINE_DIR}/sh2_dynarec_devmiyax/dynalib_arm64.s)
elseif("${CMAKE_SYSTEM_PROCESSOR}" MATCHES "^(x86_64|amd64|AMD64|x64)")
   set(YAB_DYN_BACKEND_DEFS DYN_BACKEND_X64)
   set(YAB_DYN_HELPER_ASM ${ENGINE_DIR}/sh2_dynarec_devmiyax/dynalib_x64.S)
else()
   message(FATAL_ERROR
      "no SH-2 dynarec helper library for ${CMAKE_SYSTEM_PROCESSOR}")
endif()

set(ENGINE_SOURCES
   ${ENGINE_DIR}/BackupManager.cpp
   ${ENGINE_DIR}/Counter.cpp
   ${ENGINE_DIR}/PlayRecorder.cpp
   ${ENGINE_DIR}/bios.c
   ${ENGINE_DIR}/cd-linux.c
   ${ENGINE_DIR}/cd-web.cpp
   ${ENGINE_DIR}/cdbase.c
   ${ENGINE_DIR}/cheat.c
   ${ENGINE_DIR}/coffelf.c
   ${ENGINE_DIR}/cs0.c
   ${ENGINE_DIR}/cs1.c
   ${ENGINE_DIR}/cs2.c
   ${ENGINE_DIR}/debug.c
   ${ENGINE_DIR}/error.c
   ${ENGINE_DIR}/frameprofile.cpp
   ${ENGINE_DIR}/gameinfo.c
   ${ENGINE_DIR}/japmodem.c
   ${ENGINE_DIR}/jsoncpp.cpp
   ${ENGINE_DIR}/m68kcore.c
   ${ENGINE_DIR}/m68kd.c
   ${ENGINE_DIR}/m68kmusashi.c
   ${ENGINE_DIR}/memory.c
   ${ENGINE_DIR}/movie.c
   ${ENGINE_DIR}/musashi/m68kcpu.c
   ${ENGINE_DIR}/musashi/m68kdasm.c
   ${ENGINE_DIR}/nanovg/nanovg.c
   ${ENGINE_DIR}/nanovg/nanovg_osdcore.c
   ${ENGINE_DIR}/netlink.c
   ${ENGINE_DIR}/osdcore.c
   ${ENGINE_DIR}/peripheral.c
   ${ENGINE_DIR}/profile.c
   ${ENGINE_DIR}/scsp.c
   ${ENGINE_DIR}/scspdsp.c
   ${ENGINE_DIR}/scu.c
   ${ENGINE_DIR}/sh2_dynarec_devmiyax/DynarecSh2.cpp
   ${ENGINE_DIR}/sh2_dynarec_devmiyax/DynarecSh2CInterface.cpp
   ${YAB_DYN_HELPER_ASM}
   ${ENGINE_DIR}/sh2cache.c
   ${ENGINE_DIR}/sh2core.c
   ${ENGINE_DIR}/sh2d.c
   ${ENGINE_DIR}/sh2iasm.c
   ${ENGINE_DIR}/sh2idle.c
   ${ENGINE_DIR}/sh2int.c
   ${ENGINE_DIR}/sh2trace.c
   ${ENGINE_DIR}/smpc.c
   ${ENGINE_DIR}/stv/stv.c
   ${ENGINE_DIR}/stv/junzip.c
   ${ENGINE_DIR}/stv/eeprom.c
   ${ENGINE_DIR}/stv/decrypt.c
   ${ENGINE_DIR}/stv/stvcomp.c
   ${ENGINE_DIR}/stv/rax.cpp
   ${ENGINE_DIR}/adsp2100/adsp2100_port.cpp
   ${ENGINE_DIR}/snddummy.c
   ${ENGINE_DIR}/sock-linux.c
   ${ENGINE_DIR}/state_save.cpp
   ${ENGINE_DIR}/thr-linux.cpp
   ${ENGINE_DIR}/titan/titan.c
   ${ENGINE_DIR}/vdp1.cpp
   ${ENGINE_DIR}/vdp2debug.c
   ${ENGINE_DIR}/vidogl.c
   ${ENGINE_DIR}/vidshared.c
   ${ENGINE_DIR}/vidsoft.c
   ${ENGINE_DIR}/yabause.c
   ${ENGINE_DIR}/ygl_texture.cpp
   ${ENGINE_DIR}/vulkan/VkShaderTexts.cpp
   ${ENGINE_DIR}/yglcache.c
   ${ENGINE_DIR}/ygles.c
   ${ENGINE_DIR}/yglshaderes.c
   ${MUSASHI_GEN}/m68kopac.c
   ${MUSASHI_GEN}/m68kopdm.c
   ${MUSASHI_GEN}/m68kopnz.c
   ${MUSASHI_GEN}/m68kops.c

)

# Which OpenGL family the renderer is compiled for.  The shipped targets
# (Android, H700) speak GLES3.  YAB_GL_DESKTOP builds the same renderer for a
# desktop GL context: the host's system front end has no GLES3, and that build
# is the GL side of the GLES3-vs-desktop-GL-vs-Vulkan comparison.  _OGL3_ is the
# engine's own desktop switch (the standalone defines it for its desktop
# context), _OGLES3_ its ES switch; YAB_GL_DESKTOP additionally tells the
# libretro layer which context to request and which headers to use.
option(YAB_GL_DESKTOP "Build the libretro core against desktop OpenGL instead of GLES3" OFF)
if(YAB_GL_DESKTOP)
   set(YAB_GL_DEFS _OGL3_ YAB_GL_DESKTOP)
else()
   set(YAB_GL_DEFS _OGLES3_)
endif()

# ---------------------------------------------------------------------------
# The old Vulkan renderer (yabause/src/vulkan: devMiyax's standalone backend).
# Stage 1: compile it into this build as its own object library, so the port can
# grow its libretro pieces (front-end device, no swapchain) without touching the
# default build lines.  Nothing here is linked into the core yet.
#
# The renderer assumes a window it owns (GLFW/XCB + swapchain); that layer is
# what the port replaces.  Until it is replaced, this only proves the sources
# compile against the host's headers.
option(YAB_LIBRETRO_VULKAN "Compile the Vulkan video backend (yabause/src/vulkan)" OFF)
# Every shader the renderer draws with is prebuilt into the core
# (vulkan/VkShaderBlobs.h).  Building with this ON drops shaderc at run time: a
# text the table does not cover is reported instead of compiled, and the core no
# longer pulls libshaderc + SPIRV-Tools + glslang (about 8.5 MB of libraries) in
# at load.  ON is the default because the table covers every shader the renderer
# and the RBG generator can ask for (both cross products are enumerated, see
# VkShaderAot.h).  Configure with -DYAB_LIBRETRO_VULKAN_AOT_ONLY=OFF to get the
# fallback back: that is the build that can compile a shader added since the
# table was generated, and it is the one to use while editing GLSL.
option(YAB_LIBRETRO_VULKAN_AOT_ONLY
   "Vulkan renderer without the shaderc fallback (prebuilt shaders only)" ON)
if(YAB_LIBRETRO_VULKAN)
   # The prebuilt SPIR-V table is generated here, not committed, and so is the
   # GLSL corpus it is built from.  Two host tools run in order:
   #
   #   collect_vk_shader_texts -- walks VkShaderTexts.cpp (the module the
   #     renderer itself takes every shader from) and writes the corpus into the
   #     build tree; it includes no Vulkan and no GL header, so it runs on a
   #     build host with no GPU and no driver.
   #   gen_vk_shader_blobs -- compiles that corpus with the *host* shaderc into
   #     the table.
   #
   # Tools always run on the host, so this works for cross builds too.  A build
   # host without libshaderc cannot generate the table.
   set(YAB_VK_AOT_DIR   ${CMAKE_BINARY_DIR}/aot)
   set(YAB_VK_AOT_DUMPS ${YAB_VK_AOT_DIR}/dumps)
   set(YAB_VK_AOT_GEN   ${ENGINE_DIR}/vulkan/aotgen/gen_vk_shader_blobs.cpp)
   set(YAB_VK_AOT_COLLECT ${ENGINE_DIR}/vulkan/aotgen/collect_vk_shader_texts.cpp)
   set(YAB_VK_AOT_TEXTS ${ENGINE_DIR}/vulkan/VkShaderTexts.cpp)
   set(YAB_VK_AOT_TEXTS_H ${ENGINE_DIR}/vulkan/VkShaderTexts.h)
   set(YAB_VK_AOT_OUT   ${YAB_VK_AOT_DIR}/VkShaderBlobs.h)
   set(YAB_HOST_CXX     "c++" CACHE STRING "host C++ compiler for build-time tools")
   set(YAB_VK_AOT_GL_FLAGS "")
   foreach(_def ${YAB_GL_DEFS})
      list(APPEND YAB_VK_AOT_GL_FLAGS "-D${_def}")
   endforeach()
   # The generator links host shaderc.  Ask the host compiler to resolve the
   # name: find_library() would search the target sysroot of a cross build, and
   # distributions ship the library under different names (the shared library on
   # Arch, the combined static archive on Ubuntu 22.04).
   set(YAB_VK_HOST_SHADERC "")
   foreach(_lib libshaderc_shared.so libshaderc_combined.a libshaderc.so libshaderc.a)
      execute_process(COMMAND ${YAB_HOST_CXX} -print-file-name=${_lib}
                      OUTPUT_VARIABLE _path OUTPUT_STRIP_TRAILING_WHITESPACE
                      ERROR_QUIET)
      if(NOT _path STREQUAL _lib AND EXISTS "${_path}")
         set(YAB_VK_HOST_SHADERC "${_path}")
         break()
      endif()
   endforeach()
   if(NOT YAB_VK_HOST_SHADERC)
      message(FATAL_ERROR "YAB_LIBRETRO_VULKAN=ON but the host shaderc library is missing "
                          "(install libshaderc-dev, or shaderc, for the build host)")
   endif()
   add_custom_command(
      OUTPUT ${YAB_VK_AOT_OUT}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${YAB_VK_AOT_DIR}
      COMMAND ${YAB_HOST_CXX} -O2 -std=c++17 -o ${YAB_VK_AOT_DIR}/gen_vk_shader_blobs
              ${YAB_VK_AOT_GEN} ${YAB_VK_HOST_SHADERC}
      # The table is keyed by a hash of the exact shader text, and the
      # "#version" prelude depends on the GL switch the core is built with:
      # compile the collector with the same one, or the keys of every shader
      # with a prelude would miss in the table at run time.
      COMMAND ${YAB_HOST_CXX} -O2 -std=c++17 ${YAB_VK_AOT_GL_FLAGS} -I ${ENGINE_DIR}/vulkan
              -o ${YAB_VK_AOT_DIR}/collect_vk_shader_texts
              ${YAB_VK_AOT_COLLECT} ${YAB_VK_AOT_TEXTS}
      # Regenerated from scratch: a text removed from the module must not stay
      # in the table through a stale file.
      COMMAND ${CMAKE_COMMAND} -E rm -rf ${YAB_VK_AOT_DUMPS}
      COMMAND ${YAB_VK_AOT_DIR}/collect_vk_shader_texts ${YAB_VK_AOT_DUMPS}
      COMMAND ${YAB_VK_AOT_DIR}/gen_vk_shader_blobs ${YAB_VK_AOT_DUMPS} ${YAB_VK_AOT_OUT}
      DEPENDS ${YAB_VK_AOT_GEN} ${YAB_VK_AOT_COLLECT} ${YAB_VK_AOT_TEXTS} ${YAB_VK_AOT_TEXTS_H}
      COMMENT "Collecting the Vulkan shader corpus and building the prebuilt table (host shaderc)")
   add_custom_target(yab_vk_aot_table DEPENDS ${YAB_VK_AOT_OUT})
   find_path(YAB_VK_HPP      vulkan/vulkan.hpp)
   find_path(YAB_VK_GLM      glm/glm.hpp)
   if(NOT YAB_LIBRETRO_VULKAN_AOT_ONLY)
      find_path(YAB_VK_SHADERC  shaderc/shaderc.hpp)
      find_library(YAB_VK_SHADERC_LIB NAMES shaderc_shared shaderc)
   endif()
   foreach(_inc ${YAB_VK_HPP} ${YAB_VK_GLM} ${YAB_VK_SHADERC})
      if(NOT _inc)
         message(FATAL_ERROR "YAB_LIBRETRO_VULKAN=ON but a header is missing "
                             "(vulkan/vulkan.hpp, glm/glm.hpp, shaderc/shaderc.hpp)")
      endif()
   endforeach()
   if(NOT YAB_LIBRETRO_VULKAN_AOT_ONLY AND NOT YAB_VK_SHADERC_LIB)
      message(FATAL_ERROR "YAB_LIBRETRO_VULKAN=ON but shaderc is missing "
                          "(or configure with YAB_LIBRETRO_VULKAN_AOT_ONLY=ON)")
   endif()
   if(YAB_LIBRETRO_VULKAN_AOT_ONLY)
      set(YAB_VK_COMPILE_SOURCE ${ENGINE_DIR}/vulkan/VkShaderCompileNone.cpp)
   else()
      set(YAB_VK_COMPILE_SOURCE ${ENGINE_DIR}/vulkan/VkShaderCompileShaderc.cpp)
   endif()
   set(YAB_VK_OLD_SOURCES
      ${ENGINE_DIR}/vulkan/FramebufferRenderer.cpp
      ${ENGINE_DIR}/vulkan/Renderer.cpp
      ${ENGINE_DIR}/vulkan/Shared.cpp
      ${ENGINE_DIR}/vulkan/TextureManager.cpp
      ${ENGINE_DIR}/vulkan/Vdp1Renderer.cpp
      ${ENGINE_DIR}/vulkan/VdpPipeline.cpp
      ${ENGINE_DIR}/vulkan/VdpPipelineFactory.cpp
      ${ENGINE_DIR}/vulkan/VertexManager.cpp
      ${ENGINE_DIR}/vulkan/VkShaderAot.cpp
      ${ENGINE_DIR}/vulkan/VkShaderCompile.h
      ${YAB_VK_COMPILE_SOURCE}
      ${ENGINE_DIR}/vulkan/VIDVulkan.cpp
      ${ENGINE_DIR}/vulkan/VulkanScene.cpp
      ${ENGINE_DIR}/vulkan/VulkanTools.cpp
      ${ENGINE_DIR}/vulkan/Window_libretro.cpp
      ${ENGINE_DIR}/vulkan/volk/volk.c
      ${ENGINE_DIR}/vulkan/WindowRenderer.cpp
      ${ENGINE_DIR}/nanovg/nanovg_vulkan_osdcore.cpp)
   add_library(yab_vk_old OBJECT ${YAB_VK_OLD_SOURCES})
   add_dependencies(yab_vk_old yab_vk_aot_table)
   target_include_directories(yab_vk_old PRIVATE
      ${CMAKE_BINARY_DIR}/aot ${YAB_VK_HPP} ${YAB_VK_GLM} ${YAB_VK_SHADERC}
      ${ENGINE_DIR}/vulkan ${ENGINE_DIR}/vulkan/include ${ENGINE_DIR}/vulkan/volk
      ${ENGINE_DIR} ${ENGINE_DIR}/nanovg ${CMAKE_CURRENT_SOURCE_DIR})
   # _OGLES3_ is required: ygl.h declares the GL entry points behind it and the
   # renderer reuses those headers.  It also makes the shader sources say
   # "#version 310 es", which is what the renderer's shaderc calls have to be
   # told to target (Vulkan) -- without a target environment glslang rejects
   # them with "not supported with this profile: none".
   # VK_NO_PROTOTYPES: the Vulkan entry points come from volk (volk.h declares
   # every one of them as a function pointer), and volk fills them from the
   # front end's get_instance_proc_addr / get_device_proc_addr.  The core must
   # not link a loader of its own: the front end owns the instance, and a core
   # that links libvulkan also gets its globals interposed by it.
   target_compile_definitions(yab_vk_old PRIVATE
      HAVE_VULKAN=1 BUILD_USE_GLFW=1 __LIBRETRO__ _OGLES3_
      HAVE_LIBGL=1 HAVE_STDINT_H=1 ARCH_IS_LINUX=1 VK_NO_PROTOTYPES=1
      YAB_VK_AOT_TABLE=1
      # The renderer logs through the port's log layer too (log.h).  Without this
      # every LOG_INFO/LOG_WARN in the Vulkan sources compiled away, so its
      # diagnostics never reached the front end.
      LOG_ENABLED=1
      $<$<BOOL:${YAB_LIBRETRO_VULKAN_AOT_ONLY}>:YAB_VK_AOT_ONLY=1>)
   # Every TU of this target gets volk's entry points declared up front: the
   # renderer is third-party code that includes vulkan.h wherever it likes, and
   # VK_NO_PROTOTYPES alone would leave those calls undeclared.  volk.h defines
   # VK_NO_PROTOTYPES itself, so a later #include "vulkan/vulkan.h" is a no-op.
   target_compile_options(yab_vk_old PRIVATE -include YabVkPreinclude.h)
   if(YAB_ANDROID)
      # Same reason as the core target: ANDROID (defined by CMake's NDK
      # toolchain) selects the standalone app's GLSL prelude ("#version 310
      # es ..."), and the prebuilt table is generated with the pipeline's
      # Vulkan prelude ("#version 450").  A mismatching prelude makes every
      # shader lookup miss.
      target_compile_options(yab_vk_old PRIVATE -UANDROID)
   endif()
   # Hidden visibility: the renderer defines globals that share their names with
   # Vulkan entry points (volk's dispatch table above all), and a preemptible
   # global of that name is resolved to the front end's loader instead of ours.
   set_target_properties(yab_vk_old PROPERTIES
      C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden)
endif()

add_library(yabasanshiro_libretro SHARED
   libretro.c
   engine/vdp2.cpp
   yui_libretro.c
   sndlibretro.c
   log.c
   port_stubs.c
   ygl_glproc.c
   ${ENGINE_SOURCES}
)

target_include_directories(yabasanshiro_libretro PRIVATE
   ${CMAKE_CURRENT_SOURCE_DIR}
   ${ENGINE_DIR}
   ${ENGINE_DIR}/stv
   ${ENGINE_DIR}/adsp2100
   ${ENGINE_DIR}/nanovg
   ${ENGINE_DIR}/musashi
   ${MUSASHI_GEN}
   ${LIBCHDR_SRC}
   ${ZLIB_ROOT}
   ${ZLIB_INSTALL}/include
   ${YAB_VENDOR_INCLUDES}
)

target_compile_definitions(yabasanshiro_libretro PRIVATE
   ${YAB_DYN_BACKEND_DEFS} ARCH_IS_LINUX=1 DYNAREC_DEVMIYAX=1 GCC_VERSION=12
   HAVE_BUILTIN_BSWAP16=1 HAVE_BUILTIN_BSWAP32=1 HAVE_C99_VARIADIC_MACROS=1
   HAVE_FLOORF=1 HAVE_GETTIMEOFDAY=1 HAVE_LIBGL=1 HAVE_MUSASHI=1
   HAVE_STDINT_H=1 HAVE_STRCASECMP=1 HAVE_SYS_TIME_H=1 IMPROVED_SAVESTATES
   SH2_TRACE=1 YAB_ASYNC_RENDERING YAB_PORT_OSD ${YAB_GL_DEFS}
   PACKAGE="yabause" VERSION="1.6.2"
   __LIBRETRO__ LOG_ENABLED
)

if(RAX_PROF_DIAG)
   target_compile_definitions(yabasanshiro_libretro PRIVATE RAX_PROF)
endif()
target_compile_options(yabasanshiro_libretro PRIVATE -O3 -fomit-frame-pointer -fno-strict-aliasing -Wno-format-truncation -Wno-format-overflow -Wno-stringop-overflow)
if(YAB_ANDROID)
  # clang 16+ made these errors; the code was written for compilers that only
  # warned (a thread helper declared void(void*) is handed to pthread_create,
  # and a few calls omit prototypes).
  target_compile_options(yabasanshiro_libretro PRIVATE
     -Wno-incompatible-function-pointer-types
     -Wno-implicit-function-declaration
     -Wno-int-conversion
     -Wno-implicit-int)
  # CMake's Android toolchain defines ANDROID for the standalone app's benefit.
  # The engine's "#if defined(ANDROID)" branches are that app's (its own GL
  # entry-point table, its own logging): a libretro core on Android must compile
  # the same paths as the Linux core, so drop the macro.
  target_compile_options(yabasanshiro_libretro PRIVATE -UANDROID)
endif()
set_target_properties(yabasanshiro_libretro PROPERTIES POSITION_INDEPENDENT_CODE ON)
add_dependencies(yabasanshiro_libretro zlib_ep)

# bionic keeps pthread/dl/m in libc (and has no libpthread at all); the
# Android log library is what the platform logging macros need.
if(YAB_ANDROID)
  set(YAB_SYSTEM_LIBS log)
else()
  set(YAB_SYSTEM_LIBS pthread dl m)
endif()
target_link_libraries(yabasanshiro_libretro PRIVATE
   chdr-static flac-static lzma-static crypto-static ${ZLIB_INSTALL}/lib/libz.a
   ${YAB_SYSTEM_LIBS})

if(YAB_LIBRETRO_VULKAN)
   # Link the Vulkan renderer into this build only: the default lines stay as
   # they are (no Vulkan headers, no shaderc).  The loader is deliberately not
   # linked -- volk resolves through the front end's proc-addr callbacks.
   target_sources(yabasanshiro_libretro PRIVATE $<TARGET_OBJECTS:yab_vk_old>)
   target_include_directories(yabasanshiro_libretro PRIVATE
      ${YAB_VK_HPP} ${YAB_VK_GLM} ${YAB_VK_SHADERC} ${ENGINE_DIR}/vulkan/include)
   target_compile_definitions(yabasanshiro_libretro PRIVATE HAVE_VULKAN=1)
   # The core target also compiles the RBG generator the Vulkan renderer uses
   # (ygl_texture.cpp implements RBGGeneratorVulkan).  That is the one file
   # outside yab_vk_old that calls Vulkan entry points, so it needs the same
   # VK_NO_PROTOTYPES + volk treatment: without it the linker resolves its
   # vkCreateImage() and friends to volk's *data* symbols of the same name and
   # the first call jumps into .bss.
   target_include_directories(yabasanshiro_libretro PRIVATE ${ENGINE_DIR}/vulkan/volk)
   set_source_files_properties(${ENGINE_DIR}/ygl_texture.cpp PROPERTIES
      COMPILE_DEFINITIONS "VK_NO_PROTOTYPES=1"
      COMPILE_OPTIONS "-include;volk.h")
   if(NOT YAB_LIBRETRO_VULKAN_AOT_ONLY)
      target_link_libraries(yabasanshiro_libretro PRIVATE ${YAB_VK_SHADERC_LIB})
   endif()
endif()

set_target_properties(yabasanshiro_libretro PROPERTIES PREFIX "" OUTPUT_NAME "yabasanshiro_libretro")
