#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Verifies required FFmpeg decoders/demuxers (mpeg1video, mpeg2video, mpegvideo
 * parser, mpegps demuxer) and decodes an embedded synthetic MPEG-2 PS frame.
 * Returns 1 on PASS, 0 on FAIL. */
int MikuPan_RunFfmpegProbe(void);

#ifdef __cplusplus
}
#endif
