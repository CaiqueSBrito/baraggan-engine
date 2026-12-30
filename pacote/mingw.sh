#!/usr/bin/env bash
# Execute na raiz com python3 tools/monitor.py run -- bash engine/pacote/mingw.sh SDK_WINDOWS [SAIDA]
# Requer o build Linux (dados livre e cabeçalhos), slangc, MinGW-w64 POSIX e Ninja no PATH.
set -euo pipefail
engine=$(dirname "$(dirname "$(realpath "$0")")")
sdk=$(realpath "${1:?Informe a pasta que contém SDL3-3.4.0, embree e vulkan.def}")
build=$(realpath -m "${2:-$engine/build/win64}")
host=${VIGILIA_SDK:-$HOME/.local/share/vigilia-sdk}/usr/include
target=x86_64-w64-mingw32
sdl=$sdk/SDL3-3.4.0/$target
compiler=$target-g++-posix
mkdir -p "$build/include"
# Não exponha a libc do host ao compilador cruzado.
for header in glm vk_mem_alloc.h vulkan vk_video; do
    ln -sfn "$host/$header" "$build/include/$header"
done
if [[ ! -f $build/libvulkan-1.a || $sdk/vulkan.def -nt $build/libvulkan-1.a ]]; then
    "$target-dlltool" -d "$sdk/vulkan.def" -l "$build/libvulkan-1.a"
fi
options=("-DBARAGGAN_MODULO=${BARAGGAN_MODULO:-}")
targets=(vigilia-engine umbra-menu daylight baraggan-game)
if [[ -n ${BARAGGAN_MODULO:-} ]]; then targets+=(modulo); fi
for library in imgui json meshoptimizer jolt; do
    src=$engine/build/_deps/$library-src
    if [[ -d $src ]]; then options+=("-DFETCHCONTENT_SOURCE_DIR_${library^^}=$src"); fi
done
cmake -S "$engine" -B "$build" -G Ninja -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_SYSTEM_PROCESSOR=AMD64 \
    -DCMAKE_CXX_COMPILER="$compiler" -DCMAKE_RC_COMPILER="$target-windres" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_FLAGS_RELEASE='-O2 -DNDEBUG -Wa,-mbig-obj' -DVIGILIA_DEVELOPMENT=ON \
    -DSDL3_DIR="$sdl/lib/cmake/SDL3" -DVulkan_LIBRARY="$build/libvulkan-1.a" \
    -DVulkan_INCLUDE_DIR="$build/include" -DGLM_INCLUDE_DIR="$build/include" -DVMA_INCLUDE_DIR="$build/include" \
    -DEMBREE_INCLUDE_DIR="$sdk/embree/include" -DEMBREE_LIBRARY="$sdk/embree/lib/embree4.lib" \
    -DBARAGGAN_HOST_PACKAGES="$engine/build/livre" "${options[@]}"
cmake --build "$build" --parallel "${JOBS:-2}" --target "${targets[@]}"
cp "$sdl/bin/SDL3.dll" "$sdk/embree/bin/"{embree4,tbb12,tbbmalloc}.dll "$build/"
for dll in libgcc_s_seh-1.dll libstdc++-6.dll libgomp-1.dll libwinpthread-1.dll; do
    cp "$("$compiler" -print-file-name="$dll")" "$build/"
done
"$target-strip" "$build/"*.exe "$build/daylight.dll"
