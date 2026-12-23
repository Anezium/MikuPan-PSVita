#include "mikupan/mikupan_region.h"
#ifndef MIKUPAN_PHOTO_CAPTURE_H
#define MIKUPAN_PHOTO_CAPTURE_H

#include "typedefs.h"

/* MikuPan compatibility hooks for the native GPU photo-capture path.
 * These keep original photo controller/draw code from knowing about renderer
 * history, capture suppression, or staged preview/save internals.
 */

MIKUPAN_NAMESPACE_BEGIN

enum { PHOTO_CAPTURE_W = 384, PHOTO_CAPTURE_H = 256 };

void MikuPan_StagePhotoCaptureForSave(void);
void MikuPan_OnHiddenFurniturePhotoStart(void);

int MikuPan_CapturePhotoForLater(void);
int MikuPan_HasPhotoCapture(void);
int MikuPan_ResolvePhotoCapture(void);
void MikuPan_TakePhotoFromResolvedScreen(void);
/* Writes the most recently captured album photo (the same pixels just
 * committed to the in-game album save data) to a PNG in the folder the
 * binary writes to (see MikuPan_ResolveUserPath), named after `slot_no`
 * (the album slot index, i.e. photo_wrk.adr_no). No-op if there is no
 * valid capture staged. */
void MikuPan_ExportAlbumPhotoPng(int slot_no);
#ifdef MIKUPAN_USE_GXM_BACKEND
/// Game thread only. Join before reusing capture memory or shutting down.
enum MikuPan_AlbumExportAction { ALBUM_EXPORT_POLL, ALBUM_EXPORT_BACKGROUND, ALBUM_EXPORT_FINISH };
void MikuPan_ServiceAlbumExport(MikuPan_AlbumExportAction action);
#endif
void MikuPan_QueueResolvedPhotoPreview(void);
void MikuPan_ActivatePhotoPreviewWithAlpha(u_char alpha);
void MikuPan_ActivatePhotoFramePreview(void);
void MikuPan_ActivatePhotoFrameOverlays(void);
void MikuPan_ClearPhotoFrameOverlay(void);
void MikuPan_ResetPhotoFrameOverlay(void);
void MikuPan_RenderPhotoPreviewInFrame(void);
void MikuPan_RenderPhotoNegativeInFrame(void);
int MikuPan_RenderPhotoFrameFade(u_char alpha);
int MikuPan_UsePhotoFrameOverlay(void);
void MikuPan_ActivatePhotoNegativeFromSetNegaFilter(int type, float y12,
                                                    float y22);


MIKUPAN_NAMESPACE_END
#endif// MIKUPAN_PHOTO_CAPTURE_H
