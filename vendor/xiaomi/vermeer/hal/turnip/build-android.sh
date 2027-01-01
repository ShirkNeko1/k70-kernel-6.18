#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Build the arm64 HAL and its direct, process-local tests, entirely offline.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
native="$here/../../scripts/native"
mesa=$(realpath "${MESA_ARCHIVE:?}")
drm=$(realpath "${LIBDRM_ARCHIVE:?}")
bin=$(realpath "${ANDROID_NDK_ROOT:?}/toolchains/llvm/prebuilt/linux-x86_64/bin")
headers=$(realpath "${GPU_HEADERS:-/usr/include}")
test -f "$headers/CL/cl_ext.h"
test -x "$bin/aarch64-linux-android35-clang"
printf '%s  %s\n' \
    4e4e438eac7b840a9383988cbb7c08dad8041da544b9319fc26d319fa7348961 "$mesa" \
    ac5e74d157830eb8bee44c6a6bf3ad49774ef0dd2a72bdad74a8f20308b52a95 "$drm" | sha256sum -c -
mkdir -p "$(dirname "${1:?provide a new output directory}")"
mkdir "$1"
cd "$1"
mkdir mesa libdrm
tar -xf "$mesa" --strip-components=1 -C mesa
tar -xf "$drm" --strip-components=1 -C libdrm
patch -d mesa -p1 --fuzz=0 < "$here/0001-protected-memory-types.patch"
patch -d mesa -p1 --fuzz=0 < "$here/0002-a740-soft-fp64.patch"
patch -d mesa -p1 --fuzz=0 < "$here/0003-vermeer-android-drm-gralloc.patch"
unset PKG_CONFIG_PATH CFLAGS CXXFLAGS LDFLAGS CPPFLAGS
export PKG_CONFIG_LIBDIR="$PWD/target/lib/pkgconfig"
cat >android.ini <<END
[binaries]
c = '$bin/aarch64-linux-android35-clang'
cpp = '$bin/aarch64-linux-android35-clang++'
ar = '$bin/llvm-ar'
strip = '$bin/llvm-strip'
pkg-config = '/usr/bin/pkg-config'
[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'armv8-a'
endian = 'little'
[properties]
needs_exe_wrapper = true
[built-in options]
c_link_args = ['-Wl,-z,max-page-size=16384']
cpp_link_args = ['-static-libstdc++', '-Wl,-z,max-page-size=16384']
END
meson setup drm libdrm --cross-file android.ini --prefix="$PWD/target" --libdir=lib \
    -Dauto_features=disabled -Ddefault_library=static -Dtests=false -Dbuildtype=release
ninja -C drm install
meson setup m mesa --cross-file android.ini --wrap-mode=nodownload -Dbuildtype=release \
    -Dplatforms=android -Dandroid-stub=true -Dandroid-libbacktrace=disabled \
    -Dplatform-sdk-version=35 -Dgallium-drivers=[] -Dvulkan-drivers=freedreno \
    -Dfreedreno-kmds=msm -Dglx=disabled -Dllvm=disabled -Degl=disabled -Dopengl=false \
    -Dgles1=disabled -Dgles2=disabled -Dglvnd=disabled -Dvideo-codecs=[] -Dlibunwind=disabled \
    -Dvalgrind=disabled -Dbuild-tests=false -Dzstd=disabled
ninja -C m -j"${JOBS:-12}" src/freedreno/vulkan/libvulkan_freedreno.so \
    src/freedreno/vulkan/freedreno_icd.armv8-a.json
# Meson install removes the build-only Android stub RUNPATH.
meson install -C m --no-rebuild --tags runtime --destdir "$PWD/dist" --strip
cp dist/usr/local/lib/libvulkan_freedreno.so vulkan.freedreno.so
for kind in render probe; do
    "$bin/aarch64-linux-android35-clang" -include "$native/gpu_hal.h" \
        -Imesa/include/android_stub -idirafter "$headers" -nostartfiles -ffreestanding \
        -Wall -Wextra -Werror -O2 -Wl,-z,now,-z,relro,-z,max-page-size=16384 \
        -o "hal_$kind" "$native/gpu_$kind.c" "$native/gpu_hal.c" \
        -ldl m/src/android_stub/libnativewindow.so -lc
done
glslangValidator -V --vn fp64_spv -o fp64_spv.h "$native/gpu_fp64.comp"
"$bin/aarch64-linux-android35-clang" -include "$native/gpu_hal.h" \
    -Imesa/include/android_stub -I. -Wall -Wextra -Werror -O2 \
    -Wl,-z,now,-z,relro,-z,max-page-size=16384 \
    -o hal_fp64 "$native/gpu_fp64.c" "$native/gpu_hal.c" -ldl -lm
{
    printf '%s\n' 'Mesa 26.3.1, Freedreno Vulkan (modified for Vermeer)'
    sed -n '1,/^\*\//p' mesa/src/compiler/glsl/float64.glsl
    cat mesa/docs/license.rst mesa/licenses/{MIT,Apache-2.0,BSL-1.0}
    LC_ALL=C grep -rhIE '^[[:space:]*/]*(Copyright |SPDX-FileCopyrightText:)' \
        --include='*.c' --include='*.cpp' --include='*.cc' --include='*.h' \
        mesa/src/{freedreno,compiler,vulkan,util,android_stub} mesa/include | LC_ALL=C sort -u
    printf '\n%s\n' 'libdrm 2.4.134'
    for file in libdrm/xf86drm*.c; do
        sed -n '1,/^#/{ /^#/!p; }' "$file"
    done
    cat "$bin/../NOTICE"
} >turnip-NOTICE
sha256sum vulkan.freedreno.so hal_probe hal_render hal_fp64 turnip-NOTICE > SHA256SUMS
