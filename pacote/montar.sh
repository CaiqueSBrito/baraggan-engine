#!/usr/bin/env bash
# montar.sh PASTA : compila a engine no contêiner e grava em PASTA o pacote para Linux, que dispensa SDK e compilador.
# Usa o último commit; mudanças ainda não gravadas ficam de fora.
set -euo pipefail
here=$(dirname -- "$(realpath -- "$0")"); engine=$(dirname -- "$here")
out=$(realpath -m -- "${1:?informe a pasta de saída}")
version=$(sed -n 's/^project(Baraggan VERSION \([0-9.]*\).*/\1/p' "$engine/CMakeLists.txt")
name="Baraggan-$version-pre-alpha-linux-x86_64"; work="$out/.trabalho"; pack="$out/$name"
mkdir -p "$work/build"; rm -rf "$work/fonte" "$pack"; mkdir -p "$work/fonte" "$pack/runtime/lib"
prefix=$(git -C "$engine" rev-parse --show-prefix)
git -C "$(git -C "$engine" rev-parse --show-toplevel)" archive "HEAD:${prefix%/}" | tar -x -C "$work/fonte"

nice docker build -q -t umbra-pacote "$here" >/dev/null
nice docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$work/fonte:/src/engine:ro" -v "$work/build:/build" -v "$pack/runtime:/runtime" \
    umbra-pacote bash -euc '
cmake -S /src/engine -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release -DVIGILIA_DEVELOPMENT=ON -DPython3_EXECUTABLE=/opt/python/bin/python3 \
    -DCMAKE_SKIP_BUILD_RPATH=ON -DCMAKE_EXE_LINKER_FLAGS="-static-libstdc++ -static-libgcc" \
    -DCMAKE_SHARED_LINKER_FLAGS="-static-libstdc++ -static-libgcc" >/build/cmake.log
cmake --build /build --parallel "${JOBS:-4}" --target vigilia-engine umbra-menu daylight
cp -a /opt/python /runtime/
# O carregador do Vulkan e a libstdc++ ficam com o sistema: o driver de vídeo de quem usa pode pedir versões mais novas.
sound=$(ldconfig -p | sed -n "s#.*libsndfile.so.1 .*=> ##p" | head -1)
for lib in $(LD_LIBRARY_PATH=/usr/local/lib ldd /build/vigilia-engine /build/libdaylight.so "$sound" \
        | sed -nE "s#.*(libSDL3|libembree4|libtbb|libgomp|libFLAC|libvorbis|libvorbisenc|libogg|libopus|libmpg123|libmp3lame)\.so\S* => (\S+) .*#\2#p" | sort -u) "$sound"; do
    cp -L "$lib" /runtime/lib/
done
# As bibliotecas do Ubuntu levam o próprio aviso e os textos que ele cita.
mkdir -p /runtime/licencas
for lib in embree4-4 tbb12 gomp1 flac12t64 vorbis0a ogg0 opus0 mpg123-0t64 mp3lame0 sndfile1; do
    cp -L "/usr/share/doc/lib$lib/copyright" "/runtime/licencas/lib$lib.txt"
done
cp -L /usr/share/common-licenses/{Apache-2.0,GPL-2,GPL-3,LGPL-2,LGPL-2.1,LGPL-3} /runtime/licencas/'

cp -a "$work/fonte" "$pack/engine"
rm -rf "$pack"/engine/pacote "$pack"/engine/scene/test_*.py "$pack"/engine/tests/native
mkdir -p "$pack/engine/build"
cp -a "$work"/build/{vigilia-engine,umbra-menu,libdaylight.so,livre} "$work"/build/*.spv "$pack/engine/build/"
strip "$pack"/engine/build/{vigilia-engine,umbra-menu,libdaylight.so}
cat > "$pack/baraggan" <<'X'
#!/bin/sh
# Sem argumentos abre a tela de projetos; com eles, vale como ./engine/run.
here=$(dirname -- "$(readlink -f -- "$0")")
export PATH="$here/runtime/python/bin:$PATH" VIGILIA_SDK="$here/runtime"
export UMBRA_CACHE="${UMBRA_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/umbra}" PYTHONDONTWRITEBYTECODE=1
export LD_LIBRARY_PATH="$here/runtime/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
[ $# -gt 0 ] || set -- projects
exec "$here/engine/run" "$@"
X
chmod +x "$pack/baraggan"
mv "$pack"/engine/{README.md,GUIA.md,PADRAO.md,docs,LICENSE,TERCEIROS.md} "$pack/"
ln -s ../GUIA.md "$pack/engine/GUIA.md"; ln -s ../LICENSE "$pack/engine/LICENSE"; ln -s ../TERCEIROS.md "$pack/engine/TERCEIROS.md"
chmod -R a+rX "$pack" # Os geradores gravam só para o dono; o pacote pode ser instalado por outro usuário.
tar -C "$out" -czf "$out/$name.tar.gz" "$name"
echo "$out/$name.tar.gz"
