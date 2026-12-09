# Cross toolchain for the Android (bionic, arm64-v8a) libretro core.
#
#   ANDROID_NDK_HOME=$HOME/projects/android-ndk/android-ndk-r27c \
#     ./build-libretro.sh \
#       --toolchain yabause/src/libretro/toolchains/aarch64-android.cmake \
#       --build build-libretro-android -DYAB_LIBRETRO_VULKAN=ON
#
# bionic is not glibc: the H700 vendor sysroot must not appear on the include
# path (its EGL/GLES headers and its glibc-flavoured <pthread.h> would be picked
# up), so this file sets YAB_ANDROID and CMakeLists.txt then leaves
# ${H700_DEPS}/include out.  The NDK supplies GLES3/EGL; Vulkan, glm and shaderc
# are header-only build dependencies, so YAB_VK_HPP / YAB_VK_GLM / YAB_VK_SHADERC
# have to point at a directory that holds them (they are compiled for the target
# but only include-able code, no libraries from there are linked).
#
# ANDROID_PLATFORM is 30: Vulkan, GLES3 and everything else this core uses is
# available from there, and a lower level means fewer devices are excluded.  It
# was 33 while the crash backtrace used <execinfo.h> (a bionic 33 addition); the
# core leaves crash reporting to the platform on Android, so nothing here needs
# 33 any more.

if(NOT DEFINED ENV{ANDROID_NDK_HOME})
  message(FATAL_ERROR "aarch64-android.cmake: set ANDROID_NDK_HOME to the NDK root")
endif()
set(_yab_ndk "$ENV{ANDROID_NDK_HOME}")
if(NOT EXISTS "${_yab_ndk}/build/cmake/android.toolchain.cmake")
  message(FATAL_ERROR "aarch64-android.cmake: no NDK at ${_yab_ndk}")
endif()

set(YAB_ANDROID ON CACHE BOOL "Building the core for Android (bionic)" FORCE)
set(ANDROID_ABI "arm64-v8a" CACHE STRING "" FORCE)
set(ANDROID_PLATFORM "android-30" CACHE STRING "" FORCE)
# Static libc++: the core is one .so and must not depend on an extra shared
# library the front end has to ship.
set(ANDROID_STL "c++_static" CACHE STRING "" FORCE)
set(ANDROID_ARM_NEON TRUE CACHE BOOL "" FORCE)

include("${_yab_ndk}/build/cmake/android.toolchain.cmake")

# AArch64 dynarec backend, same choice the H700 build makes (CMakeLists.txt
# keys it off CMAKE_SYSTEM_PROCESSOR; keep the arch flags explicit because the
# NDK toolchain does not set them for the engine's own -march use).
set(YAB_MARCH "armv8-a+crc" CACHE STRING "" FORCE)
set(YAB_MTUNE "generic" CACHE STRING "" FORCE)
