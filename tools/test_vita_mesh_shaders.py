#!/usr/bin/env python3
"""Exercise the actual GXM mesh selector, patch cache and uniform uploads on a host.

Run python3 tools/test_vita_mesh_shaders.py -v with Bash, a C++17 compiler and
the checked-in shaders. Set MIKUPAN_SANITIZE=address,undefined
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

from test_vita_photo_fade import function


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


def screen_copy_fixture(destination, code):
    """Compile the real GS packet writers through to the GXM patcher mock."""
    def read(path):
        return (ROOT / path).read_text(encoding="utf-8")

    ee = read("sdk/ee/eestruct.h")
    header = read("src/graphics/graph2d/effect_sub.h")
    sub = read("src/graphics/graph2d/effect_sub.cpp")
    scr = read("src/graphics/graph2d/effect_scr.cpp")
    ene = read("src/graphics/graph2d/effect_ene.cpp")
    obj = read("src/graphics/graph2d/effect_obj.cpp")
    utils = read("src/mikupan/mikupan_utils.cpp")
    sprite = read("src/mikupan/rendering/mikupan_sprite.cpp")
    render = read("src/mikupan/rendering/mikupan_renderer.cpp")
    types = [
        section(ee, "#define SCR_WIDTH", "MIKUPAN_NAMESPACE_BEGIN"),
        section(ee, "typedef struct {\n  /// TBP0", "} sceGsTex0;") + "} sceGsTex0;",
        section(header, "typedef struct {\n\tsceGsTex0 g_GsTex0;", "} DRAW_ENV;") + "} DRAW_ENV;",
        section(render, "struct BlurFrame", "static int g_photo_capture_suppress"),
        section(render, "static unsigned int g_enemy_out_capture_texture_id", "/// Pixel size to allocate"),
        section(scr, "#define INIT_TBP", "#define EFFECT_SCR_SCREEN_COPY_W"),
    ]
    (destination / "screen_types.inc").write_text("\n".join(types), encoding="utf-8")
    # Keep the production viewport and backing-page math. The separate grid
    # fixture tests the copy planner, serial invalidation and tile transfers.
    update = function(sprite, "MikuPan_UpdateScreenCopyTextureIndexed")
    body = [
        function(code, "MikuPan_GPUSetVec2"), function(code, "MikuPan_SetCurrentShaderProgram"),
        *(function(utils, f"MikuPan_{fn}") for fn in (
            "GetPS2Viewport", "ConvertPs2HalfScreenCoordToNDCMaintainAspectRatio",
            "ConvertGsDepthToNDC", "ConvertScaleColor", "ConvertColorFloat")),
        function(ene, "EneWriteTexturedNdcVertex"), function(obj, "PrepareGhostGrid"),
        *(function(render, fn) for fn in (
            "MikuPan_GetFullScreenHalfExtent", "MikuPan_GetSceneCopyAllocSize",
            "MikuPan_CopyCurrentSceneToTexture", "CurrentBlurCamera", "SameBlurCamera",
            "MikuPan_RequestPreviousBlurFrame", "MikuPan_RequestGhostFrame",
            "MikuPan_IsValidEnemyOutCaptureSlot", "MikuPan_ReleaseEnemyOutCaptureSlot",
            "MikuPan_EnsureEnemyOutCaptureTexture", "MikuPan_CaptureEnemyOutScreen",
            "MikuPan_GetEnemyOutScreenCaptureTexture")),
        section(update, "static int MikuPan_UpdateScreenCopyTextureIndexed(", "    if (out_alpha_scale")
        + "\n" + section(update, "    int texture_w;", "    MikuPan_ScreenCopyReuse *reuse")
        + "\n#endif\n    return MikuPan_GPUCopyTexture(source_texture, g_screen_copy_texture, copy_w, copy_h);\n}",
        *(function(sprite, fn) for fn in (
            "MikuPan_UpdateScreenCopyTexture", "MikuPan_NormalizeSpriteDepthValue",
            "MikuPan_NormalizeTexturedTriangleDepths", "MikuPan_GetDepthFuncForMode",
            "MikuPan_ScreenCopyBlendForHeatHaze", "MikuPan_ApplyHeatHazeTriangleState",
            "MikuPan_ApplyParticleTriangleState", "MikuPan_SetHeatCopyUniforms",
            "MikuPan_RenderScreenCopyTriangles3DDirectUvGSAlpha", "PrepareDeformSource",
            "MikuPan_RenderTextureIdTriangles3DWithState", "ExpandScreenCopy",
            "MikuPan_RenderEnemyOutScreenCaptureTriangles", "MikuPan_RenderEnemyOutGrid")),
        *(function(sub, fn) for fn in (
            "EffectSubClampColor", "EffectSubConvertSpriteDepthToNDC",
            "EffectSubIsMainFramebufferAddress", "EffectSubIsLiveFramebufferTexture",
            "EffectSubWriteNativeScreenCopyVertex", "EffectSubRenderNativeScreenCopyQuadGSAlpha",
            "SetTexDirect", "DrawDepthFocus")),
        function(scr, "SubBlur"),
        section(scr, "static void EffectScrBuildQuad(", "\n#endif"),
        function(scr, "SubContrast2"), function(scr, "SubContrast3"),
    ]
    (destination / "screen_copy.inc").write_text("\n".join(body), encoding="utf-8")
    (destination / "desktop_heat.inc").write_text(
        function(sprite, "MikuPan_SetHeatCopyUniforms"), encoding="utf-8")

    # Reuse both fragment bodies for numeric mode-5 checks. The host supplies
    # vector operations and texture samples. Cg half literals use an h suffix.
    for shader in ("heat_haze_f", "heat_particle_color_f"):
        cg = (SHADERS / (shader + ".cg")).read_text(encoding="utf-8")
        body = cg[cg.index("{", cg.index("half4 main(")):]
        body = re.sub(r"(?<=\d)h\b", "f", body)
        (destination / (shader + ".inc")).write_text(body, encoding="utf-8")

    # Exercise the actual deduplication and cache with the control probe and
    # flashlight both using object 0, point 0. Only driver polling is omitted.
    depth = read("src/mikupan/gameplay/mikupan_point_depth.h")
    autotest = read("vita/platform/vita_autotest.cpp")
    gpu = read("src/mikupan/rendering/mikupan_gpu.h")
    query = [
        section(depth, "#define MIKUPAN_POINT_DEPTH_KEY_DEFAULT", "MIKUPAN_NAMESPACE_BEGIN"),
        section(autotest, "#define AUTOTEST_DQ_KIND", "enum AutotestState"),
        section(gpu, "#define MIKUPAN_GPU_DEPTH_QUERY_PENDING", "int MikuPan_GPUDepthQuery"),
        "namespace dq {",
        *(section(code, "static constexpr " + key + " =", "\n") for key in
          ("int kMaxRequests", "int kCacheSlots", "uint32_t kCacheMaxAge", "int kSelftestKind")),
        section(code, "struct Key\n{", "struct Bank\n{"),
        "struct { Request requests[kMaxRequests]; CacheEntry cache[kCacheSlots]; "
        "int request_count; uint32_t frame; } state, *g_dq = &state;",
        "void Poll() {}",
        function(code, "KeysEqual"), function(code, "CacheFind"), function(code, "CacheSet"),
        function(code, "CacheGet"), "}",
        function(code, "MikuPan_GPUDepthQueryPointVisibleWorldScreenQueued"),
    ]
    (destination / "depth_query.inc").write_text("\n".join(query), encoding="utf-8")


def vertex_sources():
    """Compile the shipped vertex arithmetic as C++ with the host Cg subset.

    Only adapt the entry point, semantics and vector swizzles. Read uniforms
    by name from the selected GXP's actual bound buffer, including array slots.
    """
    semantics = {"aPos": "POSITION", "aNormal": "NORMAL", "aUV": "TEXCOORD0", "aColor": "COLOR",
                 "vPos": "POSITION", "vUV": "TEXCOORD0", "vLitColor": "TEXCOORD1",
                 "vNormalVS": "TEXCOORD4", "vViewPos": "TEXCOORD5"}
    functions, table = [], []
    for path in sorted(SHADERS.glob("mesh_0x*_v.cg")):
        if "_skin" in path.stem:
            continue
        source = path.read_text(encoding="utf-8")
        helpers, main = source.split("void main(", 1)
        params, body = main.split(")", 1)
        bindings = []
        for param in params.split(","):
            decl, _, semantic = param.strip().partition(" : ")
            if decl.startswith("uniform "):
                _, kind, name = decl.split()
                field = name.split("[")[0]
                bindings.append(f'{kind} {name}; read_uniform("{field}", {field});')
                continue
            if " out " in decl:
                kind, _, name = decl.split()
                bindings.append(f"{kind} &{name} = output.{name};")
            else:
                kind, name = decl.split()
                bindings.append(f"const {kind} {name} = input.{name};")
            if semantics[name] != semantic:
                raise ValueError(f"{path.name}: expected {semantics[name]} for {name}")
        code = (f"namespace {path.stem} {{\n{helpers}\n"
                "void run(const Vertex &input, Varyings &output) {\n"
                + "\n".join(bindings) + "\n" + body + "\n}\n}")
        functions.append(re.sub(r"\.(xyz|rgb)\b", ".xyz()", code))
        table.append(f'{{"{path.stem}", {path.stem}::run}}')
    return "\n".join(functions) + "\nconst Shader shaders[] = {\n" + ",\n".join(table) + "\n};"


def generate(destination):
    code = GPU.read_text(encoding="utf-8")
    screen_copy_fixture(destination, code)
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
    (destination / "mesh_vertex.inc").write_text(vertex_sources(), encoding="utf-8")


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

    def test_screen_copy(self):
        subprocess.run([self.exe, "screen"], cwd=self.work, check=True)

    def test_draws(self):
        subprocess.run([self.exe, "draws"], cwd=self.work, check=True)

    def test_vertex_parity(self):
        subprocess.run([self.exe, "parity"], cwd=self.work, check=True)

    def test_release_preset(self):
        # Capture the actual configure arguments without invoking the SDK.
        script = ROOT / "tools/build-vita-release.sh"
        args = subprocess.check_output(
            ["bash", "-c", r'cmake() { printf "%s\n" "$@"; }; source /dev/stdin',
             str(script), "EU", "out"], input=script.read_text(encoding="utf-8"), text=True)
        flags = [s for s in args.splitlines() if s.startswith("-DMIKUPAN_VITA_SHORT_MESH_VS=")]
        self.assertEqual(flags, ["-DMIKUPAN_VITA_SHORT_MESH_VS=ON"])
        self.assertIn("-DMIKUPAN_REGION=EU", args.splitlines())

    def test_effects(self):
        subprocess.run([self.exe, "effects"], cwd=self.work, check=True)

    def test_program_failures(self):
        subprocess.run([self.exe, "programs"], cwd=self.work, check=True)

    def test_uniform_failures(self):
        subprocess.run([self.exe, "uniforms"], cwd=self.work, check=True)


if __name__ == "__main__":
    unittest.main()
