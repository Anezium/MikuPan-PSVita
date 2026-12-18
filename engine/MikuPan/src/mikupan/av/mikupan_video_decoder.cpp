#include "mikupan/mikupan_region.h"
#include "mikupan_video_decoder.h"
#include "mikupan/debug/mikupan_logging.h"
#include "mikupan/io/mikupan_file.h"
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_iostream.h>
#include <cstdio>
#include <string>

#define VDBG(fmt, ...) info_log("[VIDEO] " fmt, ##__VA_ARGS__)


MIKUPAN_NAMESPACE_BEGIN

static std::string ff_err2str(int err)
{
    char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
    av_strerror(err, buf, sizeof(buf));
    return std::string(buf);
}

static double ts_to_sec(int64_t ts, AVRational tb, double fallback)
{
    if (ts == AV_NOPTS_VALUE)
    {
        return fallback;
    }

    return ts * av_q2d(tb);
}

static constexpr int kAvioBufferSize = 64 * 1024;

static int ReadStreamPacket(void* opaque, uint8_t* buffer, int size)
{
    const size_t got = SDL_ReadIO(static_cast<SDL_IOStream*>(opaque), buffer,
                                  static_cast<size_t>(size));
    return got > 0 ? static_cast<int>(got) : AVERROR_EOF;
}

static int64_t SeekStream(void* opaque, int64_t offset, int whence)
{
    auto* stream = static_cast<SDL_IOStream*>(opaque);

    switch (whence & ~AVSEEK_FORCE)
    {
        case AVSEEK_SIZE:
            return SDL_GetIOSize(stream);
        case SEEK_SET:
            return SDL_SeekIO(stream, offset, SDL_IO_SEEK_SET);
        case SEEK_CUR:
            return SDL_SeekIO(stream, offset, SDL_IO_SEEK_CUR);
        case SEEK_END:
            return SDL_SeekIO(stream, offset, SDL_IO_SEEK_END);
        default:
            return AVERROR(EINVAL);
    }
}

/// Planar 8-bit YUV 4:2:0, the only layout the GPU movie path can sample as
/// three R8 textures. AV_PIX_FMT_YUVJ420P has the same memory layout with the
/// full-range flag carried in the pixel format instead of color_range.
static bool IsYuv420Planar(int format)
{
    return format == AV_PIX_FMT_YUV420P || format == AV_PIX_FMT_YUVJ420P;
}

void VideoDecoder::clearYuvView()
{
    yuvReady = false;
    yuvPlanes[0] = nullptr;
    yuvPlanes[1] = nullptr;
    yuvPlanes[2] = nullptr;
    yuvStrides[0] = 0;
    yuvStrides[1] = 0;
    yuvStrides[2] = 0;
    yuvWidth = 0;
    yuvHeight = 0;
    yuvFullRange = 0;
    yuvBt709 = 0;
}

void VideoDecoder::updateYuvView()
{
    clearYuvView();

    if (!frame || !frame->data[0] || !frame->data[1] || !frame->data[2])
    {
        return;
    }

    if (!IsYuv420Planar(frame->format))
    {
        return;
    }

    const int frameWidth = frame->width;
    const int frameHeight = frame->height;

    /// 4:2:0 halves both directions, so an odd coded size has no chroma grid.
    if (frameWidth <= 0 || frameHeight <= 0 || (frameWidth & 1)
        || (frameHeight & 1))
    {
        return;
    }

    /// Every plane needs a forward row pitch that holds its row. A negative
    /// pitch is a vertically flipped frame: GXM cannot sample it without a
    /// copy, and the CPU conversion path is the better answer there.
    const int chromaWidth = frameWidth / 2;

    if (frame->linesize[0] <= 0 || frame->linesize[1] <= 0
        || frame->linesize[2] <= 0)
    {
        return;
    }

    if (frame->linesize[0] < frameWidth || frame->linesize[1] < chromaWidth
        || frame->linesize[2] < chromaWidth)
    {
        return;
    }

    yuvPlanes[0] = frame->data[0];
    yuvPlanes[1] = frame->data[1];
    yuvPlanes[2] = frame->data[2];
    yuvStrides[0] = frame->linesize[0];
    yuvStrides[1] = frame->linesize[1];
    yuvStrides[2] = frame->linesize[2];
    yuvWidth = frameWidth;
    yuvHeight = frameHeight;

    /// The J formats are full range by definition; plain YUV420P carries it
    /// in color_range, which MPEG-2 streams leave unspecified (limited).
    if (frame->format == AV_PIX_FMT_YUVJ420P
        || frame->color_range == AVCOL_RANGE_JPEG)
    {
        yuvFullRange = 1;
    }

    yuvBt709 = (frame->colorspace == AVCOL_SPC_BT709) ? 1 : 0;

    yuvReady = true;
}

bool VideoDecoder::open(const char* path, const char** outErr)
{
    if (outErr)
    {
        *outErr = nullptr;
    }

    VDBG("Opening file: %s", path);

    io = MikuPan_OpenStream(path);
    if (!io)
    {
        VDBG("Cannot open stream: %s", SDL_GetError());
        return false;
    }

    auto* avio_buffer = static_cast<uint8_t*>(av_malloc(kAvioBufferSize));
    avio = avio_alloc_context(avio_buffer, kAvioBufferSize, 0, io,
                              ReadStreamPacket, nullptr, SeekStream);
    fmt = avformat_alloc_context();
    if (!avio_buffer || !avio || !fmt)
    {
        VDBG("Cannot allocate the FFmpeg input");
        if (!avio)
        {
            av_free(avio_buffer);
        }
        return false;
    }
    fmt->pb = avio;

    int ret = avformat_open_input(&fmt, path, nullptr, nullptr);
    if (ret < 0)
    {
        VDBG("avformat_open_input failed");
        return false;
    }

    avformat_find_stream_info(fmt, nullptr);

    VDBG("Stream dump:");

    for (unsigned i = 0; i < fmt->nb_streams; i++)
    {
        AVCodecParameters* cp = fmt->streams[i]->codecpar;

        VDBG("stream %u type=%d codec=%d", i, cp->codec_type, cp->codec_id);
    }

    streamIndex =
        av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);

    if (streamIndex < 0)
    {
        VDBG("No video stream found");
        return false;
    }

    stream = fmt->streams[streamIndex];
    timeBase = stream->time_base;

    VDBG("Video stream index: %d", streamIndex);

    const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);

    dec = avcodec_alloc_context3(codec);

    avcodec_parameters_to_context(dec, stream->codecpar);

#ifdef __vita__
    // One MPEG-2 frame takes about as long as a movie frame on a single
    // Cortex-A9 core, so playback fell behind and decoded two or three frames
    // per presented one. Slice threads put the two spare user cores to work
    // (the calling thread runs slices too). FLAG2_FAST skips the IDCT
    // mismatch control, which only changes rounding in the last bit.
    dec->thread_count = 3;
    dec->thread_type = FF_THREAD_SLICE;
    dec->flags2 |= AV_CODEC_FLAG2_FAST;
#endif

    if (avcodec_open2(dec, codec, nullptr) < 0)
    {
        VDBG("Failed to open video decoder");
        return false;
    }

    w = dec->width;
    h = dec->height;

    VDBG("Video size: %dx%d", w, h);

    sws = sws_getContext(w, h, dec->pix_fmt, w, h, AV_PIX_FMT_RGBA,
#ifdef __vita__
                         // The movie frames are converted at their native size,
                         // so the cheaper filter costs nothing in quality and
                         // keeps the YUV to RGBA pass off the critical path.
                         SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
#else
                         SWS_BILINEAR, nullptr, nullptr, nullptr);
#endif

    pkt = av_packet_alloc();
    frame = av_frame_alloc();
    spare = av_frame_alloc();
    rgba = av_frame_alloc();

    int bufSize = av_image_get_buffer_size(AV_PIX_FMT_RGBA, w, h, 1);

    rgbaBuf = (bufSize > 0) ? (uint8_t*) av_malloc(bufSize) : nullptr;
    if (!pkt || !frame || !spare || !rgba || !rgbaBuf)
    {
        if (outErr)
        {
            *outErr = "Failed to allocate video decoder frames";
        }
        return false;
    }

    av_image_fill_arrays(rgba->data, rgba->linesize, rgbaBuf, AV_PIX_FMT_RGBA,
                         w, h, 1);

    return true;
}

bool VideoDecoder::decodeOneFrame(double& outPtsSec, const char** outErr)
{
    if (outErr)
    {
        *outErr = nullptr;
    }

    for (;;)
    {
        // Receive into the spare frame: avcodec_receive_frame() unrefs its
        // output first, and a pending `frame` must survive a failed receive.
        int r = avcodec_receive_frame(dec, spare);

        if (r == 0)
        {
            AVFrame *shown = spare;
            spare = frame;
            frame = shown;
            av_frame_unref(spare);

            outPtsSec =
                ts_to_sec(frame->best_effort_timestamp, timeBase, lastPtsSec);

            lastPtsSec = outPtsSec;

            rgbaPending = true;

            updateYuvView();

            return true;
        }

        if (r != AVERROR(EAGAIN))
        {
            VDBG("Decoder finished or error");
            return false;
        }

        int ret = av_read_frame(fmt, pkt);

        if (ret < 0)
        {
            if (!sentFlush)
            {
                // Drain the frames the decoder still holds back (MPEG-2
                // delays the last reference frame).
                avcodec_send_packet(dec, nullptr);
                sentFlush = true;
                continue;
            }

            VDBG("End of stream");
            return false;
        }

        if (pkt->stream_index == streamIndex)
        {
            avcodec_send_packet(dec, pkt);
        }

        av_packet_unref(pkt);
    }
}

void VideoDecoder::convertPending()
{
    if (!rgbaPending || !sws || !frame || !rgba)
    {
        rgbaPending = false;
        return;
    }

    sws_scale(sws, frame->data, frame->linesize, 0, h, rgba->data,
              rgba->linesize);

    av_frame_unref(frame);
    clearYuvView();
    rgbaPending = false;
}

void VideoDecoder::close()
{
    VDBG("Closing decoder");

    if (pkt)
    {
        av_packet_free(&pkt);
    }

    if (frame)
    {
        av_frame_free(&frame);
    }

    if (spare)
    {
        av_frame_free(&spare);
    }

    if (rgba)
    {
        av_frame_free(&rgba);
    }

    if (rgbaBuf)
    {
        av_free(rgbaBuf);
    }

    if (sws)
    {
        sws_freeContext(sws);
    }

    if (dec)
    {
        avcodec_free_context(&dec);
    }

    if (fmt)
    {
        avformat_close_input(&fmt);
    }

    /// avformat_close_input() leaves a caller's AVIO context alone, and FFmpeg
    /// may have swapped the buffer for its own by now.
    if (avio)
    {
        av_freep(&avio->buffer);
        avio_context_free(&avio);
    }

    if (io)
    {
        SDL_CloseIO(io);
        io = nullptr;
    }

    fmt = nullptr;
    dec = nullptr;
    sws = nullptr;
    rgbaPending = false;
    clearYuvView();
    sentFlush = false;
}
MIKUPAN_NAMESPACE_END
