#include "ffmpeg_probe.h"
#include "ffmpeg_probe_data.h"
#include "vita_diag.h"

#include <stdint.h>
#include <string.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/imgutils.h>
#include <libavutil/mem.h>
}

struct MemAvioState {
    const uint8_t *data;
    size_t size;
    size_t pos;
};

static int MemRead(void *opaque, uint8_t *buf, int buf_size)
{
    auto *st = static_cast<MemAvioState *>(opaque);
    if (st->pos >= st->size)
        return AVERROR_EOF;
    size_t avail = st->size - st->pos;
    size_t take = (size_t)buf_size < avail ? (size_t)buf_size : avail;
    memcpy(buf, st->data + st->pos, take);
    st->pos += take;
    return (int)take;
}

static int64_t MemSeek(void *opaque, int64_t offset, int whence)
{
    auto *st = static_cast<MemAvioState *>(opaque);
    if (whence == AVSEEK_SIZE)
        return (int64_t)st->size;
    int64_t next = 0;
    switch (whence & ~AVSEEK_FORCE)
    {
        case SEEK_SET: next = offset; break;
        case SEEK_CUR: next = (int64_t)st->pos + offset; break;
        case SEEK_END: next = (int64_t)st->size + offset; break;
        default: return AVERROR(EINVAL);
    }
    if (next < 0 || (uint64_t)next > (uint64_t)st->size)
        return AVERROR(EINVAL);
    st->pos = (size_t)next;
    return next;
}

int MikuPan_RunFfmpegProbe(void)
{
    const AVCodec *mpeg1 = avcodec_find_decoder(AV_CODEC_ID_MPEG1VIDEO);
    const AVCodec *mpeg2 = avcodec_find_decoder(AV_CODEC_ID_MPEG2VIDEO);
    const AVInputFormat *mpegps = av_find_input_format("mpeg");
    const AVInputFormat *mpegvid = av_find_input_format("mpegvideo");

    if (!mpeg1 || !mpeg2 || !mpegps || !mpegvid)
    {
        MikuPan_DiagLog("ffmpeg_probe FAIL: mpeg1=%p mpeg2=%p mpegps=%p mpegvideo=%p",
                        (const void *)mpeg1, (const void *)mpeg2,
                        (const void *)mpegps, (const void *)mpegvid);
        return 0;
    }

    MemAvioState state = { kFfvSyntheticMpeg2Ps, sizeof(kFfvSyntheticMpeg2Ps), 0 };
    uint8_t *io_buf = static_cast<uint8_t *>(av_malloc(4096));
    AVIOContext *avio = avio_alloc_context(io_buf, 4096, 0, &state, MemRead, NULL, MemSeek);
    AVFormatContext *fmt = avformat_alloc_context();
    if (!io_buf || !avio || !fmt)
    {
        MikuPan_DiagLog("ffmpeg_probe FAIL: alloc context");
        if (!avio) av_free(io_buf);
        if (avio) avio_context_free(&avio);
        if (fmt) avformat_free_context(fmt);
        return 0;
    }
    fmt->pb = avio;

    int ok = 0;
    AVCodecContext *dec = NULL;
    AVPacket *pkt = NULL;
    AVFrame *frame = NULL;

    int rc = avformat_open_input(&fmt, "synthetic.mpg", mpegps, NULL);
    if (rc < 0)
    {
        MikuPan_DiagLog("ffmpeg_probe FAIL: avformat_open_input rc=%d", rc);
        goto cleanup;
    }
    rc = avformat_find_stream_info(fmt, NULL);
    if (rc < 0)
    {
        MikuPan_DiagLog("ffmpeg_probe FAIL: avformat_find_stream_info rc=%d", rc);
        goto cleanup;
    }

    {
        int vsi = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
        if (vsi < 0)
        {
            MikuPan_DiagLog("ffmpeg_probe FAIL: no video stream (%d)", vsi);
            goto cleanup;
        }
        const AVCodec *codec = avcodec_find_decoder(fmt->streams[vsi]->codecpar->codec_id);
        if (!codec)
        {
            MikuPan_DiagLog("ffmpeg_probe FAIL: codec not found");
            goto cleanup;
        }
        dec = avcodec_alloc_context3(codec);
        if (!dec || avcodec_parameters_to_context(dec, fmt->streams[vsi]->codecpar) < 0 ||
            avcodec_open2(dec, codec, NULL) < 0)
        {
            MikuPan_DiagLog("ffmpeg_probe FAIL: avcodec_open2");
            goto cleanup;
        }

        pkt = av_packet_alloc();
        frame = av_frame_alloc();
        int decoded = 0;
        int got_w = 0, got_h = 0, got_fmt = -1;
        unsigned y0 = 0, u0 = 0, v0 = 0;
        auto record_frame = [&]() {
            ++decoded;
            got_w = frame->width;
            got_h = frame->height;
            got_fmt = frame->format;
            if (frame->data[0]) y0 = frame->data[0][0];
            if (frame->data[1]) u0 = frame->data[1][0];
            if (frame->data[2]) v0 = frame->data[2][0];
        };
        while (av_read_frame(fmt, pkt) >= 0)
        {
            if (pkt->stream_index == vsi)
            {
                if (avcodec_send_packet(dec, pkt) >= 0)
                {
                    while (avcodec_receive_frame(dec, frame) == 0)
                        record_frame();
                }
            }
            av_packet_unref(pkt);
        }
        if (avcodec_send_packet(dec, NULL) >= 0)
        {
            while (avcodec_receive_frame(dec, frame) == 0)
                record_frame();
        }

        if (decoded >= 1 && got_w == 32 && got_h == 32)
        {
            MikuPan_DiagLog("ffmpeg_probe PASS: decoded=%d %dx%d fmt=%d Y[0]=%u U[0]=%u V[0]=%u",
                            decoded, got_w, got_h, got_fmt, y0, u0, v0);
            ok = 1;
        }
        else
        {
            MikuPan_DiagLog("ffmpeg_probe FAIL: decoded=%d %dx%d",
                            decoded, got_w, got_h);
        }
    }

cleanup:
    if (frame) av_frame_free(&frame);
    if (pkt) av_packet_free(&pkt);
    if (dec) avcodec_free_context(&dec);
    if (fmt) avformat_close_input(&fmt);
    if (avio)
    {
        av_freep(&avio->buffer);
        avio_context_free(&avio);
    }
    return ok;
}
