#!/usr/bin/env python3
"""Exercise Vita character staging and upload retries, with no game data or SDK."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile


def between(text, begin, end):
    start = text.index(begin)
    return text[start:text.index(end, start)]


def function(text, begin):
    start = text.index(begin)
    return text[start:text.index(b"\n}", start) + 2] + b"\n"


def check(root):
    src = root / "src"
    graph = src / "graphics/graph3d"
    inline = (graph / "sg_skin_inline.h").read_bytes()
    sgsu = (graph / "sgsu.cpp").read_bytes()
    draw = (src / "mikupan/rendering/mikupan_mesh_render.cpp").read_bytes()
    cache = (root / "tools/test_vita_meshcache.cpp").read_bytes()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        # Reuse the port's in-memory GPU, checked uploads and real mesh cache.
        (tmp / "cache.inc").write_bytes(cache[:cache.index(b"static void draw(")])
        (tmp / "skin.inc").write_bytes(
            between(inline, b"static inline void *SgSkinHostPtr(", b"#if SG_SKIN_USE_NEON")
            + between(sgsu, b"static __attribute__((noinline, cold)) void SkinResolveTaggedPair(",
                      b"// Keeping the two visible kernels")
            + between(sgsu, b"static void SkinCopyLoop(", b"static void SkinCalcLoopType2(")
            + function(sgsu, b"u_int *SetVUVNData("))
        # The input has already passed the packet checks and uses the 0x2 pre-pass.
        mesh = sgsu[sgsu.index(b"void SetVUMeshData("):]
        (tmp / "packet.inc").write_bytes(between(
            mesh, b"case VUPROG_SG_PRESET2:", b"case 0x80:"))
        (tmp / "stage.inc").write_bytes(between(
            draw, b"static constexpr int kCharacterRunLimit", b"u_int *MikuPan_TryCharacterRun("))
        (tmp / "submit.inc").write_bytes(between(
            draw, b"float *uvs = fixed ? g_mesh_buffers_0x82.uvs", b"return (u_int *)nodes[count - 1].mesh;"))
        (tmp / "overlap.inc").write_bytes(between(
            draw, b"if (((size_t)vertex_offset + vertex_count)", b"#endif"))
        flags = ["-std=c++17", "-O2", "-g", "-UNDEBUG", "-fno-strict-aliasing", "-fwrapv",
                 "-ffp-contract=off", "-fno-fast-math", "-I", str(tmp), "-I", str(src)]
        if os.environ.get("MIKUPAN_SANITIZE"):
            flags += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"], "-fno-sanitize-recover=all",
                      "-fno-omit-frame-pointer"]
        (tmp / "fast.inc").write_bytes(between(
            draw.replace(b"\r\n", b"\n"), b"#define MIKUPAN_PRESET_FAST_CACHE_SIZE",
            b"\n#endif\n\nstatic int MikuPan_ShouldSkipFullyTransparentMaterialMesh"))
        flags += ["-DTEST_PRESET_FAST_CACHE"]
        sources = [Path(__file__).with_suffix(".cpp"), Path(__file__).with_name("test_vita_meshcache.cpp")]
        if b"MIKUPAN_VITA_INDEX_ACTORS" in draw:
            utils = (src / "mikupan/mikupan_utils.cpp").read_bytes()
            (tmp / "pose.inc").write_bytes(
                between(draw, b"static inline void MikuPan_ClearPoseReuse", b"bool MikuPan_MeshPoseReuseQuery("))
            (tmp / "strips.inc").write_bytes(
                function(utils, b"void MikuPan_FixUV(")
                + function(utils, b"int MikuPan_SetTriangleIndex(")
                + between(draw, b"static int CharacterVertexCount(", b"static constexpr int kCharacterRunLimit"))
            sources.append(Path(__file__).with_name("test_vita_actor_index.cpp"))
        command = shlex.split(os.environ.get("CXX", "c++"))
        for source in sources:
            exe = tmp / source.stem
            subprocess.run(command + flags + [str(source), "-o", str(exe)], check=True)
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    check(Path(__file__).resolve().parents[1])
