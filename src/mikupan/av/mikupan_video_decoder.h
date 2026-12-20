#include "mikupan/mikupan_region.h"
#pragma once


extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libavutil/imgutils.h>
}

#include <stdint.h>

struct SDL_IOStream;

MIKUPAN_NAMESPACE_BEGIN

struct VideoDecoder
{
    /// FFmpeg reads through the file layer, which is how it gets at movies
    /// inside a disc image.
    SDL_IOStream *io = nullptr;
    AVIOContext *avio = nullptr;
    AVFormatContext *fmt = nullptr;
    AVCodecContext *dec = nullptr;
    SwsContext *sws = nullptr;

    AVPacket *pkt = nullptr;
    AVFrame *frame = nullptr;
    /// Receives the next decoded frame, then swaps with `frame` on success, so
    /// a failed receive at end of stream keeps the pending frame intact.
    AVFrame *spare = nullptr;
    AVFrame *rgba = nullptr;

    uint8_t *rgbaBuf = nullptr;

    AVStream *stream = nullptr;
    int streamIndex = -1;

    int w = 0;
    int h = 0;

    AVRational timeBase = {0, 1};
    double lastPtsSec = 0.0;

    bool sentFlush = false;

    /// The last decoded frame is still in `frame` and has not been converted
    /// into `rgba` yet. Conversion waits until the frame is shown, so frames
    /// dropped while catching up never pay for it.
    bool rgbaPending = false;

    /// Planar YUV420 view of the frame held in `frame`, for the backends that
    /// convert YUV to RGB on the GPU. Refreshed by decodeOneFrame() and valid
    /// until the next decodeOneFrame(), the unref in convertPending() or
    /// close(): the AVFrame stays referenced meanwhile, so `data[]` keeps
    /// pointing at the decoded planes and `linesize[]` may exceed the width.
    const uint8_t *yuvPlanes[3] = {nullptr, nullptr, nullptr};
    int yuvStrides[3] = {0, 0, 0};
    /// Luma size; both chroma planes are half of it in each direction.
    int yuvWidth = 0;
    int yuvHeight = 0;
    /// 1 for full range (AVCOL_RANGE_JPEG, or the YUVJ420P pixel format),
    /// which switches the shader to the 0..255 luma / 1..254 chroma scale.
    int yuvFullRange = 0;
    /// 1 when the frame is tagged BT.709; PS2 MPEG-2 .pss is BT.601.
    int yuvBt709 = 0;
    /// 1 when yuvPlanes/yuvStrides describe a frame the GPU can sample.
    bool yuvReady = false;

    bool open(const char *path, const char **outErr);
    bool decodeOneFrame(double &outPtsSec, const char **outErr);
    void convertPending();
    /// Publish (or drop) the planar view of `frame`.
    void updateYuvView();
    void clearYuvView();
    void close();
};
MIKUPAN_NAMESPACE_END
