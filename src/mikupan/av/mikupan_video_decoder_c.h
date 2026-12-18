#include "mikupan/mikupan_region.h"
#pragma once


MIKUPAN_NAMESPACE_BEGIN

#ifdef __cplusplus
MIKUPAN_EXTERN_C {
#endif

typedef struct MovVidHandle_s* MovVidHandle;

MovVidHandle movvid_open(const char* path, const char** err);
void movvid_close(MovVidHandle h);

int movvid_decode_frame(
    MovVidHandle h,
    void* unused,
    int unused_size,
    double* pts,
    const char** err
);

const unsigned char* movvid_rgba_ptr(
    MovVidHandle h,
    int* strideBytes
);

typedef struct MovVidYuvFrame
{
    const unsigned char* plane[3];
    int stride[3];
    /// Luma size; plane 1 and 2 are halved in both directions.
    int width;
    int height;
    /// 1 = full range (JPEG), 0 = MPEG limited range.
    int full_range;
    /// 1 = BT.709 coefficients, 0 = BT.601.
    int bt709;
} MovVidYuvFrame;

/// 1 when `out` describes a planar 8-bit YUV420 frame that can be uploaded as
/// three R8 textures, 0 when the caller must use movvid_rgba_ptr() and pay for
/// sws_scale. Pure query: it consumes nothing, and the planes stay valid until
/// the next movvid_decode_frame() or movvid_close().
int movvid_yuv_frame(MovVidHandle h, MovVidYuvFrame* out);

/// Marks the pending frame as shown so the RGBA conversion is never run for
/// it. Call after the planes were uploaded.
void movvid_yuv_consumed(MovVidHandle h);

int movvid_w(MovVidHandle h);
int movvid_h(MovVidHandle h);
double movvid_fps(MovVidHandle h);

#ifdef __cplusplus
}
#endif
MIKUPAN_NAMESPACE_END
