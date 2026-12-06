#!/usr/bin/env bash
set -euo pipefail

# Cross-builds a project-private trimmed static FFmpeg n8.1 for PS Vita
# (mpeg1video, mpeg2video, mpegvideo parser, mpegps/mpegvideo demuxers, baseline swscale).
# Never installs into the shared VitaSDK prefix.
# pthreads stay enabled: the MPEG-2 decoder uses slice threads on the spare
# Vita cores (VideoDecoder::open sets thread_count). VitaSDK's libpthread is
# already on the game's link line.

VITASDK="${VITASDK:-$HOME/vitasdk}"
export PATH="$VITASDK/bin:$PATH"

WORK_ROOT="${FFV_DEPS_DIR:-$HOME/vita-j0/fatal-frame/deps}"
SRC_DIR="$WORK_ROOT/ffmpeg-n8.1-src"
BUILD_DIR="$WORK_ROOT/ffmpeg-vita-build"
PREFIX_DIR="${1:-$WORK_ROOT/ffmpeg-vita}"

mkdir -p "$WORK_ROOT"

if [ ! -d "$SRC_DIR/.git" ]; then
  echo "[ffmpeg-vita] Cloning FFmpeg n8.1 into $SRC_DIR..."
  git clone --depth 1 --branch n8.1 https://github.com/FFmpeg/FFmpeg.git "$SRC_DIR"
fi

mkdir -p "$BUILD_DIR"
cd "$BUILD_DIR"

JOBS="$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)"

if [ ! -f "$PREFIX_DIR/lib/libavcodec.a" ] || [ "${FORCE_REBUILD:-0}" = "1" ]; then
  echo "[ffmpeg-vita] Configuring FFmpeg n8.1 for arm-vita-eabi (cortex-a9, neon, hardfp)..."
  rm -rf "$BUILD_DIR"/* "$PREFIX_DIR"
  "$SRC_DIR/configure" \
    --prefix="$PREFIX_DIR" \
    --enable-cross-compile \
    --target-os=none \
    --arch=arm \
    --cpu=cortex-a9 \
    --cross-prefix=arm-vita-eabi- \
    --extra-cflags="-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -O2 -fno-strict-aliasing -D__vita__ -DVITA" \
    --extra-ldflags="-Wl,-q" \
    --enable-neon \
    --enable-armv6 \
    --enable-armv6t2 \
    --enable-vfp \
    --disable-shared \
    --enable-static \
    --disable-programs \
    --disable-doc \
    --disable-debug \
    --disable-autodetect \
    --disable-x86asm \
    --disable-everything \
    --disable-avdevice \
    --disable-avfilter \
    --disable-swresample \
    --disable-network \
    --enable-pthreads \
    --enable-decoder=mpeg1video,mpeg2video \
    --enable-parser=mpegvideo \
    --enable-demuxer=mpegps,mpegvideo \
    --enable-protocol=file \
    --enable-avcodec \
    --enable-avformat \
    --enable-avutil \
    --enable-swscale

  echo "[ffmpeg-vita] Building with -j$JOBS..."
  make -j"$JOBS"
  make install
else
  echo "[ffmpeg-vita] Already built at $PREFIX_DIR (set FORCE_REBUILD=1 to rebuild)."
fi

echo "[ffmpeg-vita] Verifying required decoders/demuxers in $PREFIX_DIR/lib/..."
arm-vita-eabi-nm "$PREFIX_DIR/lib/libavcodec.a" | grep -E "ff_mpeg1video_decoder|ff_mpeg2video_decoder|ff_mpegvideo_parser" | head -n 10
arm-vita-eabi-nm "$PREFIX_DIR/lib/libavformat.a" | grep -E "ff_mpegps_demuxer|ff_mpegvideo_demuxer" | head -n 10
arm-vita-eabi-size -t "$PREFIX_DIR/lib/libavcodec.a" | tail -n 1
arm-vita-eabi-size -t "$PREFIX_DIR/lib/libavformat.a" | tail -n 1
arm-vita-eabi-size -t "$PREFIX_DIR/lib/libavutil.a" | tail -n 1
arm-vita-eabi-size -t "$PREFIX_DIR/lib/libswscale.a" | tail -n 1
echo "[ffmpeg-vita] DONE: $PREFIX_DIR"
