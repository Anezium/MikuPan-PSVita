#include "mikupan/mikupan_region.h"
#include "mikupan_video_decoder_c.h"
#include "mikupan_video_decoder.h"


MIKUPAN_NAMESPACE_BEGIN

struct MovVidHandle_s
{
    VideoDecoder dec;
};

MovVidHandle movvid_open(const char* path, const char** err)
{
    MovVidHandle movie_handle = new MovVidHandle_s();

    if (!movie_handle->dec.open(path, err))
    {
        movie_handle->dec.close();
        delete movie_handle;
        return nullptr;
    }

    return movie_handle;
}

void movvid_close(MovVidHandle h)
{
    if (!h)
    {
        return;
    }

    h->dec.close();
    delete h;
}

int movvid_decode_frame(MovVidHandle h, void*, int, double* pts,
                        const char** err)
{
    if (!h)
    {
        return -1;
    }

    double p = 0.0;

    if (!h->dec.decodeOneFrame(p, err))
    {
        return 2;// EOF
    }

    if (pts)
    {
        *pts = p;
    }

    return 1;
}

const unsigned char* movvid_rgba_ptr(MovVidHandle h, int* strideBytes)
{
    if (!h)
    {
        return nullptr;
    }

    AVFrame* f = h->dec.rgba;

    if (!f)
    {
        return nullptr;
    }

    h->dec.convertPending();

    if (strideBytes)
    {
        *strideBytes = f->linesize[0];
    }

    return f->data[0];
}

int movvid_yuv_frame(MovVidHandle h, MovVidYuvFrame* out)
{
    if (!h || !out || !h->dec.yuvReady)
    {
        return 0;
    }

    const VideoDecoder& dec = h->dec;

    out->plane[0] = dec.yuvPlanes[0];
    out->plane[1] = dec.yuvPlanes[1];
    out->plane[2] = dec.yuvPlanes[2];
    out->stride[0] = dec.yuvStrides[0];
    out->stride[1] = dec.yuvStrides[1];
    out->stride[2] = dec.yuvStrides[2];
    out->width = dec.yuvWidth;
    out->height = dec.yuvHeight;
    out->full_range = dec.yuvFullRange;
    out->bt709 = dec.yuvBt709;

    return 1;
}

void movvid_yuv_consumed(MovVidHandle h)
{
    if (!h)
    {
        return;
    }

    /// No sws_scale for this frame: the planes are already on the GPU.
    h->dec.rgbaPending = false;
    h->dec.yuvReady = false;
}

int movvid_w(MovVidHandle h)
{
    if (!h)
    {
        return 0;
    }

    return h->dec.w;
}

int movvid_h(MovVidHandle h)
{
    if (!h)
    {
        return 0;
    }

    return h->dec.h;
}

double movvid_fps(MovVidHandle h)
{
    if (!h)
    {
        return 30.0;
    }

    AVStream* st = h->dec.stream;

    if (!st)
    {
        return 30.0;
    }

    if (st->avg_frame_rate.den && st->avg_frame_rate.num)
    {
        return (double) st->avg_frame_rate.num
               / (double) st->avg_frame_rate.den;
    }

    return 30.0;
}
MIKUPAN_NAMESPACE_END
