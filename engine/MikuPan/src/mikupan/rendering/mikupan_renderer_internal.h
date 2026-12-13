#include "mikupan/mikupan_region.h"
#ifndef MIKUPAN_RENDERER_INTERNAL_H
#define MIKUPAN_RENDERER_INTERNAL_H

#include "mikupan_renderer.h"
#include "cglm/cglm.h"
#include "SDL3/SDL_video.h"
#include "mikupan_gl_compat.h"


MIKUPAN_NAMESPACE_BEGIN

typedef struct
{
    SDL_Window *window;
    int width;
    int height;
} MikuPan_RenderWindow;

extern MikuPan_RenderWindow mikupan_render;
extern MikuPan_MsaaBufferObject render_back_msaa;
#ifdef MIKUPAN_USE_GXM_BACKEND
extern "C" void MikuPan_VitaGpuPrepareRenderTarget(unsigned int texture_id);
const MikuPan_TextureInfo *MikuPan_GetPhotoFadeTarget();
void MikuPan_ReferencePhotoPreview(unsigned int id, int width, int height);
unsigned int MikuPan_PhotoReviewBlackSerial();
void MikuPan_VitaPrepareScreenCopyTarget(int width, int height);
#endif

extern mat4 WorldClipView;
extern mat4 WorldView;
extern mat4 projection;
extern mat4 ViewClip;
extern mat4 WorldClip;

void MikuPan_StreamUploadFull(GLenum target, GLuint buffer,
                              GLsizeiptr size, const void *data);

MikuPan_TextureInfo *MikuPan_GetCurrentFontTexture(void);
void MikuPan_TextureShutdown(void);
void MikuPan_DiscardPhotoPreviewQueue(void);
void MikuPan_DiscardSpriteQueues(void);

int MikuPan_IsShadowPassActive(void);
int MikuPan_IsShadowReceiverPassActive(void);
int MikuPan_IsMirrorReflectionPass(void);
void MikuPan_SetViewProjectionMatrices(float *view_matrix,
                                       float *projection_matrix);
void MikuPan_SetWorldSpaceModelTransform(void);
void MikuPan_InvalidateModelTransformCache(void);
void MikuPan_InvalidateLightView(void);
void MikuPan_ShadowDebugBeginFrame(void);
void MikuPan_ShadowDebugRecordCasterMeshType(int mesh_type);
void MikuPan_ShadowDebugRecordReceiverMeshType(int mesh_type);
void MikuPan_ShadowDebugRecordCasterDraw(int mesh_type, int index_count);
void MikuPan_ShadowDebugRecordReceiverDraw(int mesh_type, int index_count);


MIKUPAN_NAMESPACE_END
#endif // MIKUPAN_RENDERER_INTERNAL_H
