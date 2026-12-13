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

    bool open(const char *path, const char **outErr);
    bool decodeOneFrame(double &outPtsSec, const char **outErr);
    void convertPending();
    void close();
};
MIKUPAN_NAMESPACE_END
