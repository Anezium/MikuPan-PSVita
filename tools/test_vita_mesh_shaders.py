#!/usr/bin/env python3
"""Exercise the actual GXM mesh selector, patch cache and uniform uploads on a host.

Run python3 tools/test_vita_mesh_shaders.py -v. Only the C++17 compiler and
the checked-in shaders are needed. Set MIKUPAN_SANITIZE=address,undefined
for bounds and lifetime checks. The host mocks do not render any pixels.
"""

import json
import os
from pathlib import Path
import re
import shlex
import struct
import subprocess
import tempfile
import unittest


TOOLS = Path(__file__).resolve().parent
ROOT = Path(os.environ.get("MIKUPAN_ROOT", TOOLS.parent)).resolve()
GPU = Path(os.environ.get("MIKUPAN_GPU_SOURCE", ROOT / "vita/gpu_gxm/mikupan_gpu_gxm.cpp")).resolve()
SHADERS = Path(os.environ.get("MIKUPAN_SHADER_DIR", ROOT / "vita/shaders")).resolve()


def section(text, begin, end):
    start = text.index(begin)
    return text[start:text.index(end, start)].rstrip()


def declaration(text, name):
    return section(text, name + "\n{", "\n};") + "\n};"


def shader_table(code):
    """Use the packaged GXP parameter offsets, including packed half vectors."""
    rows = []
    for stage in ("Vs", "Fs"):
        names = re.search(r"k" + stage + r"Names\[\w+\]\s*=\s*\{([^}]+)\}", code)
        for name in re.findall(r'"(\w+)"', names[1]):
            data = (SHADERS / (name + ".gxp")).read_bytes()
            if data[:4] != b"GXP\0":
                raise ValueError(f"{name} is missing the GXP signature")
            count, offset = struct.unpack_from("<II", data, 36)
            size = 0
            params = []
            for i in range(count):
                pos = 40 + offset + i * 16
                ptr, kind, layout, length, slot = struct.unpack_from("<IBBxxII", data, pos)
                field = data[pos + ptr:].split(b"\0", 1)[0].decode("ascii")
                components = layout & 15
                if kind in (1, 17):
                    if components not in (1, 4):
                        raise ValueError(f"Unknown uniform layout in {name}.{field}")
                    size = max(size, 4 * slot + length * components * (4 if kind == 1 else 2))
                elif kind not in (0, 2):
                    raise ValueError(f"Unknown parameter type in {name}.{field}")
                params.append(f"{{{json.dumps(field)}, {kind}, {components}, {length}, {slot}}}")
            aligned = (size + 15) & ~15
            rows.append(f'{{"{name}", {aligned}, {{{", ".join(params)}}}}}')
    return "static const SceGxmProgram programs[] = {\n" + ",\n".join(rows) + "\n};"


def generate(destination):
    code = GPU.read_text(encoding="utf-8")
    headers = ROOT / "src/mikupan"

    def read(name):
        return (headers / name).read_text(encoding="utf-8")

    gpu = read("rendering/mikupan_gpu.h")
    types = read("mikupan_types.h")
    declarations = [
        "#define __vita__ 1",
        "#define MIKUPAN_USE_GXM_BACKEND 1",
        "#define MIKUPAN_VITA_GPU_SKINNING 1",
        declaration(read("rendering/mikupan_shader.h"), "enum ShaderPrograms"),
        declaration(read("mikupan_basictypes.h"), "enum MikuPan_PipelineType"),
        "#undef MIKUPAN_USE_GXM_BACKEND",
        "#undef __vita__",
        "#define MIKUPAN_PACKED",
        *(re.search(r"typedef struct MIKUPAN_PACKED[^}]+} " + name + ";", types)[0]
          for name in ("MikuPan_LightData", "MikuPan_MaterialData")),
        *(re.search(r"typedef (?:enum|struct) " + name + r"[^}]+} " + name + ";", gpu)[0]
          for name in ("MikuPan_GPUBlendMode", "MikuPan_GSAlphaMode", "MikuPan_GPUTarget",
                       "MikuPan_GPUMatrixId", "MikuPan_GPUUniformBlock")),
        declaration(code, "enum GxmVsId"),
        section(code, "enum GxmFsId", "static bool LoadGxpFile("),
        declaration(code, "struct VaoEntry"),
        declaration(code, "struct RenderState"),
        re.search(r"static constexpr int kRingSlots = [^;]+;", code)[0],
        section(code, "static MikuPan_GPUUniformBlock g_uniforms", "/* MIKUPAN_SCREEN_COPY_REASON"),
        shader_table(code),
    ]
    if '#include "gxm_spot_bounds.h"' in code:
        declarations.append('#include "gxm_spot_bounds.h"')
    if "SpotClip::" in code:
        declarations.append("#define TEST_SPOT_CLIP 1")
    (destination / "gxm_types.inc").write_text("\n".join(declarations), encoding="utf-8")

    # Keep contiguous sections intact. The optional specializations, fallback
    # chains and cache invalidation paths must all run as in the actual build.
    body = [
        section(code, "MikuPan_GPUBlendMode MikuPan_GPUBlendModeFromGSAlpha(", "/* --- Point depth queries"),
        section(code, "static bool AddAttr(", "/* --- Resource tables"),
        section(code, "static constexpr unsigned int kCachedTexUnits", "static void ApplyViewportAndClip("),
        section(code, "static SceGxmDepthFunc DepthFuncFromGL(", "static SceGxmPrimitiveType PrimFromGL("),
        section(code, "template<size_t Bytes>\nstatic inline bool LightSectionChanged", "/* Classify RGBA8 alpha"),
        section(code, "void MikuPan_GPUSetRenderState3D(", "void MikuPan_GPUSetViewport("),
        section(code, "MikuPan_GPUUniformBlock *MikuPan_GPUUniforms(", "void MikuPan_GPUSetUiHdrOutput("),
        section(code, "struct UniformProbeStats\n{", "u_int MikuPan_SetCurrentShaderProgram("),
    ]
    if "static constexpr int VS_SKIN_MAX_BONES" in code:
        body.insert(0, section(code, "static constexpr int VS_SKIN_MAX_BONES", "static inline int DrawGxm("))
    elif "static inline bool IsMeshVS(" in code:
        body.insert(0, section(code, "static inline bool IsMeshVS(", "static inline int DrawGxm("))
    (destination / "gxm_renderer.inc").write_text("\n".join(body), encoding="utf-8")


class MeshShaderTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory(prefix="vita-mesh-")
        cls.addClassCleanup(temp.cleanup)
        cls.work = Path(temp.name)
        cls.exe = cls.work / "mesh"
        generate(cls.work)
        command = shlex.split(os.environ.get("CXX", "c++"))
        command += ["-std=c++17", "-O1", "-UNDEBUG", "-fno-fast-math", "-ffp-contract=off",
                    "-I", str(cls.work), "-I", str(GPU.parent)]
        if os.environ.get("MIKUPAN_SANITIZE"):
            command += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"], "-fno-sanitize-recover=all"]
        subprocess.run(command + [str(TOOLS / "test_vita_mesh_shaders.cpp"), "-o", str(cls.exe)],
                       cwd=cls.work, check=True)

    def test_draws(self):
        subprocess.run([self.exe, "draws"], cwd=self.work, check=True)

    def test_effects(self):
        subprocess.run([self.exe, "effects"], cwd=self.work, check=True)

    def test_program_failures(self):
        subprocess.run([self.exe, "programs"], cwd=self.work, check=True)

    def test_uniform_failures(self):
        subprocess.run([self.exe, "uniforms"], cwd=self.work, check=True)


if __name__ == "__main__":
    unittest.main()
