# syntax=docker/dockerfile:1
# Pins: keep in sync with .github/workflows/ci.yaml and src/version.hpp (same pins as the other
# MXL media functions: mxl-webrtc-monitor, mxl-srt-gateway).
# The web UI (Vue 3 + Vite) as one HTML file, embedded into the binary.
FROM node:22-bookworm AS webui
WORKDIR /web
COPY web/package.json web/package-lock.json ./
RUN npm ci --no-fund --no-audit
COPY web/ ./
RUN npm run build

FROM ubuntu:24.04 AS build
ARG MXL_REF=218ddaa0a08c12ffe75fc475ae65aa3d9eef16d7
ARG NMOS_CPP_REF=fe303849527394b03bdedc8f161f377fe458bb62
ARG FFMPEG_REF=n7.1.5
ARG NV_CODEC_HEADERS_REF=n12.2.72.0
# Compile jobs; empty = one per CPU. Less needs less memory: --build-arg BUILD_JOBS=4.
ARG BUILD_JOBS=
# The CPU level MXL is compiled for; empty = MXL's own default, x86-64-v3 (needs AVX2). A test machine whose
# CPU has no AVX2 (some virtual CPUs) needs --build-arg MXL_TARGET_ARCH=x86-64-v2, else exit code 132.
ARG MXL_TARGET_ARCH=

RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        build-essential cmake ninja-build git pkg-config curl zip unzip tar ca-certificates \
        bison flex autoconf automake libtool \
        libboost-system-dev libboost-thread-dev libboost-chrono-dev \
        libboost-date-time-dev libboost-regex-dev libboost-random-dev \
        libboost-filesystem-dev libcpprest-dev nlohmann-json3-dev \
        libssl-dev libavahi-compat-libdnssd-dev \
        libopus-dev libcurl4-openssl-dev \
        nasm libopenh264-dev \
    && rm -rf /var/lib/apt/lists/*

RUN git clone --depth 1 https://github.com/microsoft/vcpkg /opt/vcpkg \
    && /opt/vcpkg/bootstrap-vcpkg.sh -disableMetrics
ENV VCPKG_ROOT=/opt/vcpkg

RUN git init /tmp/mxl \
    && git -C /tmp/mxl remote add origin https://github.com/dmf-mxl/mxl.git \
    && git -C /tmp/mxl fetch --depth 1 origin "${MXL_REF}" \
    && git -C /tmp/mxl checkout FETCH_HEAD
COPY docker/mxl-vcpkg.json /tmp/mxl-manifest/vcpkg.json
RUN BASELINE="$(git -C /opt/vcpkg rev-parse HEAD)" \
    && sed -i "1a\\  \"builtin-baseline\": \"${BASELINE}\"," /tmp/mxl-manifest/vcpkg.json
RUN export VCPKG_MAX_CONCURRENCY="${BUILD_JOBS:-$(nproc)}" && cmake -S /tmp/mxl -B /tmp/mxl/build -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE=/opt/vcpkg/scripts/buildsystems/vcpkg.cmake \
        -DVCPKG_MANIFEST_DIR=/tmp/mxl-manifest \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_TESTS=OFF -DBUILD_TOOLS=OFF -DBUILD_UTILS=OFF -DBUILD_DOCS=OFF \
        -DMXL_ENABLE_FABRICS_OFI=OFF ${MXL_TARGET_ARCH:+-DMXL_TARGET_ARCH=${MXL_TARGET_ARCH}} \
        -DCMAKE_INSTALL_PREFIX=/opt/mxl \
    && cmake --build /tmp/mxl/build -j"${BUILD_JOBS:-$(nproc)}" \
    && cmake --install /tmp/mxl/build

RUN git init /opt/nmos-cpp \
    && git -C /opt/nmos-cpp remote add origin https://github.com/sony/nmos-cpp.git \
    && git -C /opt/nmos-cpp fetch --depth 1 origin "${NMOS_CPP_REF}" \
    && git -C /opt/nmos-cpp checkout FETCH_HEAD

# WebSocket++ 0.8.2 (used by nmos-cpp): stop_listening() closes the acceptor first and leaves the
# LISTENING state after it. In between, its I/O thread can accept on the closed acceptor, which can
# end the process at shutdown (exit 139 instead of 143). Leave the state first.
RUN f=/usr/include/websocketpp/transport/asio/endpoint.hpp \
    && sed -i '/^        m_acceptor->close();$/{N;s/^\(.*\)\n\(        m_state = READY;\)$/\2\n\1/}' "$f" \
    && grep -A1 '^        m_state = READY;$' "$f" | grep -q 'm_acceptor->close();'

# FFmpeg for feed video (F5, F13): LGPL only (no --enable-gpl, no libx264), just the two H.264 encoders
# (NVENC, loaded from the NVIDIA driver at run time; OpenH264 on the CPU), FFmpeg's own VP8 and H.264
# decoders with their parsers, and swscale.
RUN git clone --depth 1 --branch "${NV_CODEC_HEADERS_REF}" https://github.com/FFmpeg/nv-codec-headers.git /tmp/nvh \
    && make -C /tmp/nvh install PREFIX=/usr/local \
    && git clone --depth 1 --branch "${FFMPEG_REF}" https://github.com/FFmpeg/FFmpeg.git /tmp/ffmpeg \
    && cd /tmp/ffmpeg \
    && ./configure --prefix=/opt/ffmpeg --enable-shared --disable-static --disable-programs --disable-doc \
        --disable-autodetect --disable-everything --disable-avformat --disable-avdevice --disable-avfilter \
        --disable-swresample --enable-swscale --enable-ffnvcodec --enable-nvenc --enable-libopenh264 \
        --enable-encoder=h264_nvenc,libopenh264 --enable-decoder=vp8,h264 --enable-parser=vp8,h264 \
    && make -j"${BUILD_JOBS:-$(nproc)}" && make install \
    && grep -q 'FFMPEG_LICENSE "LGPL version 2.1 or later"' config.h \
    && grep -q '^#define CONFIG_VP8_DECODER 1$' config_components.h && grep -q '^#define CONFIG_H264_DECODER 1$' config_components.h \
    && cp LICENSE.md COPYING.LGPLv2.1 /opt/ffmpeg/ \
    && rm -rf /tmp/ffmpeg /tmp/nvh

COPY . /src
COPY --from=webui /web/dist /src/web/dist
RUN PKG_CONFIG_PATH=/opt/ffmpeg/lib/pkgconfig cmake -S /src -B /src/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_PREFIX_PATH="/opt/mxl;/tmp/mxl/build/vcpkg_installed/x64-linux" \
        -DTTB_WITH_NMOS=ON -DNMOS_CPP_DIR=/opt/nmos-cpp/Development -DTTB_USE_PREBUILT_WEBUI=ON \
    && cmake --build /src/build -j"${BUILD_JOBS:-$(nproc)}" \
    && /src/build/unit-tests
COPY --from=webui /web/node_modules/vue/LICENSE /web/node_modules/vue/package.json /tmp/vue/
RUN FFMPEG_REF="${FFMPEG_REF}" NV_CODEC_HEADERS_REF="${NV_CODEC_HEADERS_REF}" /src/docker/licenses.sh texts /licenses

FROM ubuntu:24.04 AS runtime
ARG VCS_REF=unknown
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        ca-certificates \
        libcpprest2.10 libboost-chrono1.83.0t64 libboost-thread1.83.0 \
        libssl3t64 libavahi-compat-libdnssd1 \
        libopus0 libcurl4t64 libopenh264-7 \
    && rm -rf /var/lib/apt/lists/*
COPY --from=build /opt/mxl/lib/ /usr/local/lib/
COPY --from=build /opt/ffmpeg/lib/ /usr/local/lib/
COPY --from=build /src/build/mxl-talktome-bridge /usr/local/bin/mxl-talktome-bridge
# Test helper for the acceptance tests (tone bursts into and out of MXL flows).
COPY --from=build /src/build/ttb-flow-tool /usr/local/bin/ttb-flow-tool
# The list of everything the image ships, and the licence texts of what is not an Ubuntu package.
COPY --from=build /licenses/ /usr/share/doc/
RUN --mount=type=bind,source=docker/licenses.sh,target=/licenses.sh \
    (cat /usr/share/doc/components.md && bash /licenses.sh packages) > /usr/share/doc/mxl-talktome-bridge/THIRD_PARTY_LICENSES.md \
    && rm /usr/share/doc/components.md
RUN ldconfig \
    && if ! getent passwd 1000 >/dev/null; then \
         useradd --uid 1000 --no-create-home --shell /usr/sbin/nologin mxl; \
       fi \
    && mkdir -p /config && chown 1000:1000 /config
USER 1000:1000
LABEL org.opencontainers.image.source="https://github.com/LeeO86/mxl-talktome-bridge" \
      org.opencontainers.image.licenses="MIT" \
      org.opencontainers.image.revision="${VCS_REF}" \
      io.dmf.mxl.revision="218ddaa0a08c12ffe75fc475ae65aa3d9eef16d7"
EXPOSE 8210 3310 3311 8930/udp 8931
ENTRYPOINT ["/usr/local/bin/mxl-talktome-bridge"]
