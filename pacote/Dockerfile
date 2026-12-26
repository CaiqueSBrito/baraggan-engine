# Ambiente de compilação do pacote: a glibc do Ubuntu 24.04 define a distribuição mais antiga em que ele abre.
FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive CC=gcc-14 CXX=g++-14
RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates curl binutils g++-14 cmake ninja-build python3 pkg-config \
        libvulkan-dev libembree-dev libglm-dev \
        libasound2-dev libpulse-dev libpipewire-0.3-dev libdbus-1-dev libudev-dev libusb-1.0-0-dev \
        libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev libxi-dev libxss-dev libxtst-dev \
        libwayland-dev libxkbcommon-dev libdecor-0-dev libegl-dev libgl-dev libgles-dev libdrm-dev libgbm-dev \
    && rm -rf /var/lib/apt/lists/*

# baixa DESTINO SHA256 URL
RUN printf '%s\n' '#!/bin/sh -e' 'mkdir -p "$1"; curl -sfL --retry 3 "$3" -o /tmp/f' 'echo "$2  /tmp/f" | sha256sum -c -' \
        'tar -xzf /tmp/f -C "$1" ${4:---strip-components=1}; rm /tmp/f' > /usr/local/bin/baixa && chmod +x /usr/local/bin/baixa
RUN baixa /tmp/sdl ef39a2e3f9a8a78296c40da701967dd1b0d0d6e267e483863ce70f8a03b4050c \
        https://github.com/libsdl-org/SDL/releases/download/release-3.4.2/SDL3-3.4.2.tar.gz \
    && cmake -S /tmp/sdl -B /tmp/sdl/b -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr/local -DSDL_STATIC=OFF -DSDL_TESTS=OFF \
    && cmake --build /tmp/sdl/b --parallel 3 && cmake --install /tmp/sdl/b && rm -rf /tmp/sdl
RUN baixa /tmp/vkh 8876aad926b2e72bdefddc34885472d5332e2d20aa3ed57313466f0bc982cf3f \
        https://codeload.github.com/KhronosGroup/Vulkan-Headers/tar.gz/refs/tags/v1.4.341 \
    && cp -r /tmp/vkh/include/* /usr/local/include/ \
    && baixa /tmp/vma c4f6bbe6b5a45c2eb610ca9d231158e313086d5b1a40c9922cb42b597419b14e \
        https://codeload.github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/tar.gz/refs/tags/v3.3.0 \
    && cp /tmp/vma/include/vk_mem_alloc.h /usr/local/include/ && rm -rf /tmp/vkh /tmp/vma
RUN baixa /opt/slang 3f44ec49175057f46ec4391d632c0ee32088e44c84b621694f744684cf39bafc \
        https://github.com/shader-slang/slang/releases/download/v2026.24.2/slang-2026.24.2-linux-x86_64.tar.gz --no-same-owner
# Python que vai dentro do pacote; não depende do sistema de quem baixa.
RUN curl -sfL --retry 3 -o /tmp/py.tgz "https://github.com/astral-sh/python-build-standalone/releases/download/20261215/cpython-3.13.18%2B20261215-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz" \
    && tar -xzf /tmp/py.tgz -C /opt && rm /tmp/py.tgz \
    && /opt/python/bin/python3 -m pip install --no-cache-dir --no-compile numpy==2.5.5 pillow==13.0.0 \
    && rm -rf /opt/python/lib/python3.13/test /opt/python/lib/python3.13/idlelib /opt/python/lib/python3.13/ensurepip /opt/python/include \
        /opt/python/lib/python3.13/site-packages/pip* /opt/python/lib/tcl* /opt/python/lib/tk* /opt/python/lib/itcl* \
        /opt/python/lib/python3.13/tkinter /opt/python/lib/python3.13/turtledemo
RUN apt-get update && apt-get install -y --no-install-recommends libsndfile1 && rm -rf /var/lib/apt/lists/*
ENV PATH=/opt/slang/bin:$PATH
