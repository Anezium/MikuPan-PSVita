#include "mikupan/mikupan_region.h"
#ifndef GRAPHICS_GRAPH3D_SGSU_H
#define GRAPHICS_GRAPH3D_SGSU_H

#include "typedefs.h"

#include "ee/eestruct.h"

#include "graphics/graph3d/sg_dat.h"

#if defined(__vita__) && (defined(__arm__) || defined(__ARM_NEON) || defined(__ARM_NEON__))
#define MIKUPAN_VITA_HARDWARE 1
#else
#define MIKUPAN_VITA_HARDWARE 0
#endif

MIKUPAN_NAMESPACE_BEGIN

extern SgCOORDUNIT *lcp;
extern PHEAD *lphead;
extern u_int nextprim;
extern u_int *vuvnprim;
extern int blocksm;
extern int write_coord;

void _AddColor(float *v);
void SgSuDebugOn();
void SgSuDebugOff();
void SetDebugSign(int num);
void PutDebugSign();
void SgSetVNBuffer(sceVu0FVECTOR *vnarray, int size);
int CheckCoordCache(int cn);
void SetVU1Header();
void MikuPan_SgInvalidateVnBuffer(void);
void MikuPan_SgEnsureVnMaterialized(void);
unsigned int MikuPan_SgGetVnSkinGeneration(const void *sgd_top);
int MikuPan_SgPostVtypeCanBatchCpu(int vtype, int mesh_type);
int MikuPan_SgPostVtypeUsesWeightedCopy(int vtype, int mesh_type);
int MikuPan_SgPostPassActive(void);
unsigned int MikuPan_SgGetRigidPoseEpoch(void);
void MikuPan_SgBumpRigidPoseEpoch(void);
void MikuPan_SgBeginAsyncWeightedSkin(void *sgd_top);
void MikuPan_SgFinishAsyncWeightedSkin(void);
void MikuPan_SgResetAsyncEnemyWeightedSkin(void);
void MikuPan_SgPrepAsyncEnemyWeightedSkin(void *sgd_top, SgCOORDUNIT *coord, int frame);
void CalcVertexBuffer(u_int *prim);
u_int* SetVUVNData(u_int *prim, float *staged = nullptr, bool *same = nullptr);
#ifdef MIKUPAN_VITA_INDEX_ACTORS
u_int* SetVUVNDataPost(u_int *prim, int allow_gpu_skin, float *staged = nullptr, bool grouped_copy = false);
#else
u_int* SetVUVNDataPost(u_int *prim, int allow_gpu_skin, float *staged = nullptr);
#endif
void printTEX0(sceGsTex0 *tex0);
int SgShouldPrepareMesh(void);
void SetVUMeshData(u_int *prim, int prepare_mesh, float *staged = nullptr, bool *same = nullptr, bool force_pose_reuse = false);
#ifdef MIKUPAN_VITA_INDEX_ACTORS
void SetVUMeshDataPost(u_int *prim, int prepare_mesh, float *staged = nullptr, bool grouped_copy = false);
#else
void SetVUMeshDataPost(u_int *prim, int prepare_mesh, float *staged = nullptr);
#endif
void SetCoordData(u_int *prim);
void SgSortUnitPrim(u_int *prim);
void SgSortUnitPrimPost(u_int *prim);
void SgSortPreProcess(u_int *prim);
void AppendVUProgTag(u_int *prog);
void LoadSgProg(int load_prog);
void SetUpSortUnit();
void SgSortUnit(void *sgd_top, int pnum);
void SgSortUnitKind(void *sgd_top, int num);
void _SetLWMatrix0(sceVu0FMATRIX m0);
void _SetLWMatrix1(sceVu0FMATRIX m0);
void _SetRotTransPersMatrix(sceVu0FMATRIX m0);
void _CalcVertex(sceVu0FVECTOR *dp, float *v, float *n);
void _vfito0(int *v0);

int  MikuPan_GpuSkinningEnabled(void);
void MikuPan_SetGpuSkinningEnabled(int enabled);
int  MikuPan_GpuWeightedSkinningEnabled(void);
void MikuPan_SetGpuWeightedSkinningEnabled(int enabled);
/// Upper bound on the bone count a backend can skin in one draw, 0 = no limit.
/// A backend that indexes a fixed palette (GXM: the vertex default uniform
/// buffer) sets this to its program's bone-array length. SkinPrepare* then
/// refuses GPU skinning for any model with more bones and the packet falls back
/// to the CPU loops with a MIKUPAN_PERF_SKIN_REJECT_BONE_LIMIT counter instead
/// of reading past the palette.
void MikuPan_SetGpuSkinMaxBones(int bones);
int  MikuPan_GpuSkinMaxBones(void);
int  MikuPan_SkinMode(void);
void MikuPan_ClearSkinMode(void);
int          MikuPan_SkinVertexCount(void);
const void  *MikuPan_SkinBindData(void);
const void  *MikuPan_SkinPalette(int *out_bones);
unsigned long long MikuPan_SkinPaletteHash(void);
void MikuPan_SkinFrameReset(void);


MIKUPAN_NAMESPACE_END
#endif // GRAPHICS_GRAPH3D_SGSU_H
