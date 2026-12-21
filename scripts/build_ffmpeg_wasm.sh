#!/usr/bin/env bash

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

BUILD_DIR="${ROOT}/build/wasm-deps"
SOURCE_DIR="${BUILD_DIR}/sources"
INSTALL_DIR="${BUILD_DIR}/install"

FFMPEG_DIR="${SOURCE_DIR}/ffmpeg"
X264_DIR="${SOURCE_DIR}/x264"
X264_INSTALL="${INSTALL_DIR}/x264"

FFMPEG_COMMIT="b08d7969c550a804a59511c7b83f2dd8cc0499b8"
X264_COMMIT="c24e06c2e184345ceb33eb20a15d1024d9fd3497"

JOBS="$(nproc)"

if ! command -v emcc >/dev/null 2>&1; then
	echo "Error: Emscripten is not active."
	echo "Run: source ~/emsdk/emsdk_env.sh"
	exit 1
fi

for tool in emconfigure emmake emar emranlib llvm-nm llvm-ranlib; do
	if ! command -v "${tool}" >/dev/null 2>&1; then
		echo "Error: missing tool: ${tool}"
		exit 1
	fi
done

mkdir -p "${SOURCE_DIR}" "${INSTALL_DIR}"

echo "========== CLONE X264 =========="

if [ ! -d "${X264_DIR}/.git" ]; then
	git clone https://github.com/mirror/x264.git "${X264_DIR}"
fi

cd "${X264_DIR}"
git fetch origin "${X264_COMMIT}"
git checkout --detach "${X264_COMMIT}"

echo "========== APPLY X264 PATCH =========="

if grep -q '#if defined(__EMSCRIPTEN__)' common/cpu.c; then
	echo "Emscripten patch already applied."
else
	git apply "${ROOT}/third_party/patches/x264-emscripten.patch"
fi

echo "========== BUILD X264 =========="

./configure \
	--host=x86_32-unknown-linux \
	--cross-prefix= \
	--cc=emcc \
	--ar=emar \
	--ranlib=emranlib \
	--enable-static \
	--disable-cli \
	--disable-opencl \
	--disable-asm \
	--bit-depth=8 \
	--chroma-format=420 \
	--prefix="${X264_INSTALL}"

emmake make -j"${JOBS}"
emmake make install

echo "========== CREATE PKG-CONFIG WRAPPER =========="

PKG_CONFIG_WRAPPER="${BUILD_DIR}/pkg-config-x264"

cat > "${PKG_CONFIG_WRAPPER}" <<EOF_WRAPPER
#!/usr/bin/env sh
export PKG_CONFIG_PATH="${X264_INSTALL}/lib/pkgconfig"
exec pkg-config "\$@"
EOF_WRAPPER

chmod +x "${PKG_CONFIG_WRAPPER}"

echo "========== CLONE FFMPEG =========="

if [ ! -d "${FFMPEG_DIR}/.git" ]; then
	git clone https://git.ffmpeg.org/ffmpeg.git "${FFMPEG_DIR}"
fi

cd "${FFMPEG_DIR}"
git fetch origin "${FFMPEG_COMMIT}"
git checkout --detach "${FFMPEG_COMMIT}"

echo "========== CONFIGURE FFMPEG =========="

export PKG_CONFIG_PATH="${X264_INSTALL}/lib/pkgconfig"

emconfigure ./configure \
	--cc=emcc \
	--cxx=em++ \
	--ar=emar \
	--pkg-config="${PKG_CONFIG_WRAPPER}" \
	--target-os=none \
	--arch=x86_32 \
	--cpu=generic \
	--enable-cross-compile \
	--disable-x86asm \
	--disable-asm \
	--disable-inline-asm \
	--disable-programs \
	--disable-doc \
	--disable-network \
	--disable-autodetect \
	--disable-debug \
	--enable-avcodec \
	--enable-avformat \
	--enable-avutil \
	--enable-swresample \
	--enable-decoder=h264,aac \
	--enable-encoder=libx264,aac \
	--enable-demuxer=mov \
	--enable-muxer=mp4 \
	--enable-gpl \
	--enable-libx264 \
	--pkg-config-flags=--static \
	--extra-cflags="-I${X264_INSTALL}/include" \
	--extra-ldflags="-L${X264_INSTALL}/lib" \
	--nm=llvm-nm \
	--ranlib=llvm-ranlib

echo "========== BUILD FFMPEG =========="

emmake make -j"${JOBS}"

echo
echo "========== WASM DEPENDENCIES READY =========="
echo "FFmpeg: ${FFMPEG_DIR}"
echo "x264:   ${X264_INSTALL}"
echo
echo "Libraries:"
find "${FFMPEG_DIR}" "${X264_INSTALL}/lib" \
	-maxdepth 2 -name '*.a' -printf '%p\n'
