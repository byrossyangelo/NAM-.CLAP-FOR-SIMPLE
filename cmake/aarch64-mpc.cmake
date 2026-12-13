# Cross toolchain for the MPC Sample (RK3566, aarch64 glibc).
# Requires (on an Ubuntu build host): gcc-aarch64-linux-gnu + arm64 multiarch dev
# libs (libdrm-dev:arm64 libinput-dev:arm64 libudev-dev:arm64 libasound2-dev:arm64).
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER   aarch64-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER aarch64-linux-gnu-g++)
set(CMAKE_LIBRARY_ARCHITECTURE aarch64-linux-gnu)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
# make pkg-config resolve the arm64 .pc files. LIBDIR only (it replaces the
# default search path): JUCE unsets it, but not PKG_CONFIG_PATH, when it
# builds its juceaide helper for the build machine - with PATH set too, that
# host build picked up the arm64 freetype and failed to link.
set(ENV{PKG_CONFIG_LIBDIR} /usr/lib/aarch64-linux-gnu/pkgconfig:/usr/share/pkgconfig)
