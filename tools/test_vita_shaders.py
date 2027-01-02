#!/usr/bin/env python3
"""Verify the offline shader bundle without launching an emulator or a Vita."""

import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import unittest

from compile_shaders_gxp import OPAQUE_MUST_NOT_DISCARD, PORT_ROOT, SHADER_DIR


class VitaShaderTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        manifest = (SHADER_DIR / "manifest.json").read_text(encoding="utf-8")
        cls.shaders = json.loads(manifest)["shaders"]

    def test_inventory(self):
        """A missing optional GXP would silently fall back to a slower shader."""
        for ext in ("cg", "gxp"):
            self.assertCountEqual(self.shaders, [p.stem for p in SHADER_DIR.glob("*." + ext)])
        tool = PORT_ROOT / "tools/shadertool"
        build = (tool / "CMakeLists.txt").read_text(encoding="utf-8")
        files = re.search(r"set\(SHADER_FILES\s+([^)]+)\)", build).group(1).split()
        self.assertCountEqual(self.shaders, files)
        compiler = (tool / "main.c").read_text(encoding="utf-8")
        targets = re.findall(r'\{\s*"(\w+)",\s*SHARK_(VERTEX|FRAGMENT)_SHADER\s*\}', compiler)
        self.assertCountEqual(self.shaders, [name for name, _ in targets])
        renderer = (PORT_ROOT / "vita/gpu_gxm/mikupan_gpu_gxm.cpp").read_text(encoding="utf-8")
        for stage, kind in (("Vs", "VERTEX"), ("Fs", "FRAGMENT")):
            names = re.search(r"k" + stage + r"Names\[\w+\]\s*=\s*\{([^}]+)\}", renderer)
            ordered = re.findall(r'"(\w+)"', names.group(1))
            ids = renderer.split("enum Gxm" + stage + "Id", 1)[1].split("};", 1)[0]
            enums = re.findall(r"^\s+" + stage.upper() + r"_(\w+)", ids, re.M)
            self.assertEqual(enums, [re.sub(r"_[vf](?=_t[12]$|$)", "", n).replace("flat", "f").upper().replace("0X", "0x")
                                     for n in ordered] + ["COUNT"])
            self.assertCountEqual(ordered,
                                  [name for name, shader_type in targets if shader_type == kind])

    def test_compiled_files(self):
        for name, record in self.shaders.items():
            with self.subTest(shader=name):
                # The manifest hashes Git's LF sources, including on CRLF checkouts.
                cg = (SHADER_DIR / (name + ".cg")).read_bytes().replace(b"\r\n", b"\n")
                gxp = (SHADER_DIR / (name + ".gxp")).read_bytes()
                self.assertEqual(hashlib.sha256(cg).hexdigest(), record["cg_sha256"])
                self.assertEqual(hashlib.sha256(gxp).hexdigest(), record["gxp_sha256"])
                self.assertEqual(len(gxp), record["gxp_bytes"])
                self.assertEqual(gxp[:4], b"GXP\0")
                size, = struct.unpack_from("<I", gxp, 8)
                self.assertEqual((size + 3) & ~3, len(gxp))
                self.assertFalse(any(gxp[size:]))
                self.assertEqual(bool(gxp[20] & 8), record["discard"])

    def test_patch_layouts(self):
        for style in ("opaque", "cutout"):
            for name in ("spot2du_f_t1", "fast_f_t2", "fast_tex0_f"):
                variant = f"mesh_{style}_{name}"
                base = f"mesh_{style}_{name.split('_')[0]}_f"
                self.assertEqual(self.shader_interface(variant), self.shader_interface(base))
                self.assertEqual(self.shaders[variant]["discard"], style == "cutout")
                def layout(shader):
                    b = (SHADER_DIR / (shader + ".gxp")).read_bytes()
                    count, start = struct.unpack_from("<II", b, 36)
                    return b[100:104], [b[i+4:i+16] for i in range(
                        start+40, start+40+count*16, 16)]
                self.assertEqual(layout(variant), layout(base))

    def test_alpha_rejection(self):
        for name in OPAQUE_MUST_NOT_DISCARD:
            self.assertFalse(self.shaders[name]["discard"], name)
        for name in ("mesh_cutout_spot_f", "mesh_cutout_spot2_f", "sprite_cutout_f",
                      "mesh_cutout_spot1du_f", "mesh_cutout_spot2du_f",
                      "mesh_cutout_spot2su_f",
                      "mesh_cutout_spot3du_f",
                      "mesh_cutout_spot3su_f"):
            self.assertTrue(self.shaders[name]["discard"], name)

    def shader_interface(self, name):
        # GXP 1.05 parameter and string offsets are relative to their own fields.
        binary = (SHADER_DIR / (name + ".gxp")).read_bytes()
        count, offset = struct.unpack_from("<II", binary, 36)
        params = {}
        words = set()
        for i in range(count):
            pos = 40 + offset + i * 16
            ptr, kind, layout, length, slot = struct.unpack_from("<IBBxxII", binary, pos)
            param = binary[pos + ptr:].split(b"\0", 1)[0].decode("ascii")
            self.assertNotIn(param, params)
            if kind == 0:
                if name == "sprite_v":
                    expected_slot = {"aUV": 0, "aColor": 4, "aPos": 8}[param]
                elif name == "untex_v":
                    expected_slot = {"aColor": 0, "aPos": 4}[param]
                elif "skin" in name:
                    expected_slot = {"aBonePos0": 0, "aBonePos1": 4, "aBoneNorm0": 8, "aBoneNorm1": 12, "aUV": 16}[param]
                else:
                    expected_slot = {"aPos": 0, "aNormal": 4, "aUV": 8, "aColor": 12}[param]
                self.assertEqual((layout, length, slot), (4, 1, expected_slot), param)
                params[param] = ("attribute", 1)
            elif kind == 2:
                expected_unit = {"uTexture": 0, "uAuxTexture": 1, "uAuxTexture2": 2}.get(param, 0)
                if name == "shadow_recv_f" and param == "uAuxTexture":
                    expected_unit = 0
                self.assertEqual((layout, length, slot), (4, 1, expected_unit), param)
                params[param] = ("sampler2D", 1)
            else:
                self.assertIn(kind, (1, 17), param)
                if param == "uClearZ":
                    self.assertEqual((kind, layout, length, slot), (1, 0xE1, 1, 0))
                    params[param] = ("float", 1)
                    words.add(0)
                    continue
                self.assertEqual(layout, 0xE4, param)
                params[param] = ("float4" if kind == 1 else "half4", length)
                offsets = range(slot, slot + length * (4 if kind == 1 else 2))
                self.assertTrue(words.isdisjoint(offsets), param)
                words.update(offsets)
        self.assertEqual(words, set(range(len(words))))
        return params

    def test_program_contracts(self):
        # GXP 1.05 layout: Vita3K gxm/types.h, SceGxmProgram and
        # SceGxmProgramVertexVaryings. Each offset is relative to its own field.
        renderer = (PORT_ROOT / "vita/gpu_gxm/mikupan_gpu_gxm.cpp").read_text(encoding="utf-8")
        outputs, inputs = {}, {}
        for name in self.shaders:
            with self.subTest(shader=name):
                data = (SHADER_DIR / (name + ".gxp")).read_bytes()
                src = (SHADER_DIR / (name + ".cg")).read_text(encoding="utf-8")
                args = src.split(" main(", 1)[1].split("{", 1)[0]
                frag = name.endswith(("_f", "_f_t1", "_f_t2"))

                def word(i):
                    return struct.unpack_from("<I", data, i)[0]

                def relative(i):
                    return i + word(i)

                self.assertEqual(data[4:6], b"\x01\x05")
                self.assertEqual(bool(word(20) & 1), frag)
                pa, sa = struct.unpack_from("<HH", data, 48)
                self.assertGreater(word(60), 0)
                for pos, stride in ((36, 16), (60, 8), (68, 8), (112, 8),
                                    (120, 8), (128, 4), (136, 4), (144, 8)):
                    if word(pos):
                        start = relative(pos + 4)
                        self.assertGreaterEqual(start, 156)
                        self.assertLessEqual(start + stride * word(pos), word(8))
                self.assertEqual(relative(72) + 8 * word(68), relative(76))
                containers = {}
                for i in range(word(144)):
                    index, _, start, size = struct.unpack_from("<4H", data, relative(148) + 8*i)
                    self.assertLessEqual(start + size, sa)
                    containers[index] = size
                for i in range(word(112)):
                    self.assertLess(word(relative(116) + 8*i), containers[19])

                expected = {}
                for kind, field, count in re.findall(r"uniform\s+(\w+)\s+(\w+)(?:\[(\d+)\])?", args):
                    expected[field] = ("float4", 4) if kind == "float4x4" else (kind, int(count or 1))
                    if kind == "sampler2D":
                        self.assertIn(f'sceGxmProgramFindParameterByName(p, "{field}")', renderer)
                    else:
                        stage = "fp" if frag else "vp"
                        self.assertIn(f'ResolveUniformParam({stage}.{field}, p, "{field}"', renderer)
                        if field != "uClearZ":
                            self.assertRegex(renderer, rf"\b(?:UniPut|PutMeshRgb)\(\w+, {stage}\.{field},")
                attrs = re.findall(r"\bfloat[234]\s+(a\w+)\s*:", args)
                for field in attrs:
                    self.assertIn(f'AddAttr(prog, "{field}"', renderer)
                    expected[field] = ("attribute", 1)
                self.assertEqual(self.shader_interface(name), expected)
                words = sum({"float4": 4, "half4": 2, "float": 2}.get(k, 0) * n
                            for k, n in expected.values())
                self.assertEqual(word(100), words)

                v = relative(44)
                if not frag:
                    self.assertGreaterEqual(pa, len(attrs) * 4)
                    # A TEXCOORD with two or more lanes has a Y/Z/W mask.
                    outputs[name] = {i: 1 + ((word(v+20) >> (3*i)) & 7).bit_count()
                                     for i in range(10) if (word(v+20) >> (3*i)) & 7}
                    declared = {int(i): int(width) for width, i in re.findall(
                        r"(?:float|half)(\d) out \w+\s*:\s*TEXCOORD(\d)", args)}
                    self.assertEqual(outputs[name], declared)
                    continue

                declared = {int(i): (kind, int(width)) for kind, width, i in re.findall(
                    r"(float|half)(\d) \w+\s*:\s*TEXCOORD(\d)", args)}
                active = set()
                self.assertEqual(data[v+11], 4)
                count, prefetch = struct.unpack_from("<HH", data, v+12)
                reads = registers = 0
                self.assertLessEqual(relative(v+16) + count * 16, relative(72))
                for i in range(count):
                    info, unit, size, _ = struct.unpack_from("<4I", data, relative(v+16) + 16*i)
                    if (info >> 12) & 15 != 15:
                        registers += 1 + ((size >> 4) & 3)
                    # A descriptor can pair a varying with a nondependent
                    # texture read, including one using a different TEXCOORD.
                    tc, query = (info >> 12) & 15, info & 15
                    if tc == 13:
                        self.assertIn("WPOS", args)
                    elif tc != 15:
                        kind, width = declared[tc]
                        self.assertEqual(bool(info & (1 << 29)), kind == "half")
                        self.assertGreaterEqual(1 + ((info >> 22) & 3), width)
                        active.add(tc)
                    if query != 15:
                        self.assertIn(query, declared)
                        self.assertTrue((word(28) >> (4 * unit)) & 1)
                        registers += 1 + ((size >> 6) & 3)
                        active.add(query)
                        reads += 1
                self.assertEqual(reads, prefetch)
                self.assertLessEqual(registers, pa)
                # The compiler can remove unused inputs such as sprite vDstUV.
                inputs[name] = {i: declared[i][1] for i in active}

        for fs, required in inputs.items():
            if fs.startswith("mesh_"):
                partners = [vs for vs in outputs if vs.startswith("mesh_") and
                            ("flat" not in vs or "_fast_" in fs)]
            elif fs.startswith("untex"):
                partners = ["untex_v", "bbox_v"]
            elif fs.startswith(("shadow_", "clear_")):
                partners = [fs[:-1] + "v"]
            else:
                partners = ["sprite_v"]
            for vs in partners:
                self.assertLessEqual(required.items(), outputs[vs].items(), f"{vs} -> {fs}")

    def test_heat_dispatch_bytecode(self):
        # The old shader added 0.5 to integral modes and emitted a VPCK
        # float -> integer pair in its secondary program. Never send mode 5
        # through that conversion or through the six-read ghost filter.
        for name, samples in (("heat_haze_f", 2), ("heat_particle_color_f", 1),
                              ("heat_ghost_f", 6), ("heat_pair_f", 1)):
            with self.subTest(shader=name):
                data = (SHADER_DIR / (name + ".gxp")).read_bytes()

                def instructions(pos):
                    count, delta = struct.unpack_from("<II", data, pos)
                    return struct.unpack_from(f"<{count}Q", data, pos + 4 + delta)

                program = instructions(60) + instructions(68)
                varyings = 44 + struct.unpack_from("<I", data, 44)[0]
                prefetch, = struct.unpack_from("<H", data, varyings + 14)
                smp = sum(ins >> 59 == 0b11100 for ins in program)
                self.assertEqual(smp + prefetch, samples, "SMP plus nondependent reads")
                self.assertEqual(struct.unpack_from("<I", data, 28)[0], 2)
                if name == "heat_pair_f":
                    self.assertEqual(struct.unpack_from("<I", data, 100)[0], 0, "uniform words")
                    self.assertFalse(data[20] & 8, "discard flag")
                    # USSE KILL, ignoring predicate and don't-care bits.
                    self.assertFalse(any(ins & 0xFF3FF9FFF0000000 == 0xF9300006F0000000
                                         for ins in program), "discard instruction")
                for ins in program:
                    if ins >> 59 == 0b01000 and ((ins >> 41) & 7) in (5, 6):  # VPCK from F16/F32
                        self.assertNotIn((ins >> 38) & 7, (0, 1, 2, 3, 4), "integer mode conversion")

    def test_three_spot_uniforms(self):
        """Check the three-light program and the two-light fallback ABI."""
        expected = {"uFog": ("float4", 1), "uFogColor": ("half4", 1),
                    "uTexture": ("sampler2D", 1), "uSpotCount": ("float4", 1),
                    "uMaterialAlpha": ("half4", 1), "uFlags2": ("half4", 1),
                    "uFlags3": ("half4", 1)}
        for suffix in ("Pos", "Dir", "Diff", "Spec", "Pow", "Int"):
            kind = "float4" if suffix in ("Pos", "Pow", "Int") else "half4"
            expected["uSpot" + suffix] = (kind, 3)
        for name in ("mesh_opaque_spot_f", "mesh_cutout_spot_f"):
            self.assertEqual(self.shader_interface(name), expected, name)

    def test_spot_lighting_paths(self):
        """The two-light fallback may leave stale values in the third slot."""
        lighting = []
        for kind in ("opaque", "cutout"):
            source = (SHADER_DIR / f"mesh_{kind}_spot_f.cg").read_text(encoding="utf-8")
            body = source.split("half4 main(", 1)[1].split("{", 1)[1]
            body = re.sub(r"/\*.*?\*/|//[^\n]*", "", body, flags=re.DOTALL)
            # Indirect fragment uniform fetches were expensive in the Night 1 hall.
            for field in ("Pos", "Dir", "Diff", "Spec", "Pow", "Int"):
                indices = re.findall(r"uSpot" + field + r"\s*\[([^\]]+)\]", body)
                self.assertEqual({i.strip() for i in indices}, {"0", "1", "2"}, field)
            block = body[body.index("float3 src0"):body.index("half lg")]
            lighting.append(" ".join(block.split()))
            self.assertRegex(lighting[-1], r"if \(uSpotCount\.x > 2\.0f\) lightCol \+= "
                             r"\(uSpotDiff\[2\].*?uSpotSpec\[2\].*?\) \* gate\.z;")
        self.assertEqual(*lighting)

    def test_two_spot_uniforms(self):
        """Check types, array lengths and sampler slot against UploadDrawUniforms."""
        expected = {"uFog": ("float4", 1), "uFogColor": ("half4", 1),
                    "uBwAlpha": ("half4", 1), "uTexture": ("sampler2D", 1)}
        for suffix in ("Pos", "Dir", "Diff", "Spec", "Int"):
            kind = "float4" if suffix in ("Pos", "Int") else "half4"
            expected["uSpot" + suffix] = (kind, 2)
        for name in ("mesh_opaque_spot2_f", "mesh_cutout_spot2_f"):
            self.assertEqual(self.shader_interface(name), expected, name)
        for name in self.shaders:
            match = re.fullmatch(r"mesh_(opaque|cutout)_spot2([ds])u?_f", name)
            if match:
                fields = expected.copy()
                if match[2] == "d":
                    del fields["uSpotSpec"]
                self.assertEqual(self.shader_interface(name), fields, name)

    def test_static_light_vertex_inputs(self):
        for name in self.shaders:
            variant = re.fullmatch(r"mesh_(0x2|0xA|0x12)_(amb|diff|par)(?:flat)?_v", name)
            if not variant:
                continue
            mesh, light = variant.groups()
            expected = {key: ("attribute", 1) for key in ("aPos", "aNormal", "aUV")}
            if mesh == "0x12":
                expected["aColor"] = ("attribute", 1)
            blocks = {"uMvp": 4, "uAmbient": 1, "uFog": 1}
            if mesh == "0xA":
                blocks["uView"] = 4
            else:
                blocks.update(uModelView=4, uNormalMat=3)
            if light != "amb":
                blocks.update(uLightCounts=1, uParDir=3, uParDiffuse=3)
            if light == "par":
                blocks.update(uParSpecular=3, uParHalfway=3)
            expected.update({key: ("float4", count) for key, count in blocks.items()})
            self.assertEqual(self.shader_interface(name), expected, name)

    def test_heat_variant_uniforms(self):
        for name, fields in (
            ("heat_haze_f", ("uRenderSize", "uFramebufferUvOffset", "uFramebufferUvScale",
                             "uFramebufferContentUvMax", "uFlags2")),
            ("heat_ghost_f", ("uRenderSize", "uFramebufferUvScale", "uFlags2")),
            ("heat_deform_color_f", ("uRenderSize",)),
            ("heat_particle_color_f", ("uFramebufferUvOffset", "uFramebufferUvScale", "uFramebufferContentUvMax")),
            ("heat_pair_f", ()),
        ):
            expected = {"uTexture": ("sampler2D", 1)}
            expected.update({field: ("float4", 1) for field in fields})
            self.assertEqual(self.shader_interface(name), expected, name)
            self.assertEqual(self.shaders[name]["discard"], name not in OPAQUE_MUST_NOT_DISCARD, name)

    def test_post_variants(self):
        self.assertEqual(self.shader_interface("untex_positive_f"), {})
        self.assertEqual(self.shader_interface("postprocess_invert128_f"), {"uTexture": ("sampler2D", 1)})
        self.assertEqual(self.shader_interface("postprocess_grade_f"),
                         {"uGrade": ("float4", 1), "uTexture": ("sampler2D", 1)})
        self.assertEqual(self.shader_interface("movie_yuv_f"),
                         {"uMovieYuv": ("half4", 1), "uMovieYuvCoef": ("half4", 1),
                          "uTexture": ("sampler2D", 1), "uAuxTexture": ("sampler2D", 1),
                          "uAuxTexture2": ("sampler2D", 1)})
        self.assertEqual(self.shader_interface("shadow_recv_f"),
                         {"uParams0": ("float4", 1), "uAuxTexture": ("sampler2D", 1)})

    def test_three_spot_specialized_uniforms(self):
        expected = {"uFog": ("float4", 1), "uFogColor": ("half4", 1),
                    "uBwAlpha": ("half4", 1), "uTexture": ("sampler2D", 1)}
        for suffix in ("Pos", "Dir", "Diff", "Spec", "Int"):
            kind = "float4" if suffix in ("Pos", "Int") else "half4"
            expected["uSpot" + suffix] = (kind, 3)
        for name in self.shaders:
            match = re.fullmatch(r"mesh_(opaque|cutout)_spot3([ds])u_f", name)
            if match:
                fields = expected.copy()
                if match[2] == "d":
                    del fields["uSpotSpec"]
                self.assertEqual(self.shader_interface(name), fields, name)

    def test_skin_vertex_inputs(self):
        for name in ("mesh_0x2_skin_v", "mesh_0xA_skin_v", "mesh_0x2_skin_par_v", "mesh_0xA_skin_par_v"):
            expected = {k: ("attribute", 1) for k in ("aBonePos0", "aBonePos1", "aBoneNorm0", "aBoneNorm1", "aUV")}
            blocks = {"uMvp": 4, "uView": 4, "uFog": 1, "uAmbient": 1, "uLightCounts": 1,
                      "uParDir": 3, "uParDiffuse": 3, "uParSpecular": 3, "uParHalfway": 3,
                      "uBoneRows": 256, "uSkinParams": 1}
            if "_par_" not in name:
                blocks.update(uPointPos=3, uPointDiffuse=3, uPointSpecular=3, uPointPower=3)
            expected.update({k: ("float4", c) for k, c in blocks.items()})
            self.assertEqual(self.shader_interface(name), expected, name)

    def test_negative_uniforms(self):
        self.assertEqual(self.shader_interface("postprocess_negative_f"),
                         {"uScreenNegative": ("float4", 1), "uTexture": ("sampler2D", 1)})
        self.assertEqual(self.shader_interface("postprocess_band_f"),
                         {"uPhotoNegativeContentRect": ("float4", 1), "uTexture": ("sampler2D", 1)})

    @unittest.skipUnless(shutil.which("c++"), "Requires a native C++ compiler")
    def test_postprocess_selection(self):
        code = (PORT_ROOT / "vita/gpu_gxm/mikupan_gpu_gxm.cpp").read_text(encoding="utf-8")
        branches = re.findall(r"case\s+POSTPROCESS_SHADER\s*:(.*?)\bbreak\s*;", code, re.S)
        branch, = (body for body in branches if "out_fs" in body)
        program = r"""
#include <cmath>
#include <cstdio>
enum Fs { FS_POSTPROCESS, FS_POSTPROCESS_FAST, FS_POSTPROCESS_NEGATIVE, FS_POSTPROCESS_GRADE, UNSET };
struct Block { int uPadFlags[4],uFlags2[4]; float uParams0[4],uParams1[4],uScreenNegative[4]; };
void select_fs(const Block& g_uniforms, bool g_negative_ready, bool g_grade_ready, Fs* out_fs) {
""" + branch + r"""
}
int main() {
    const auto lo=[](float v){return std::nextafter(v, -INFINITY);};
    const auto hi=[](float v){return std::nextafter(v, INFINITY);};
    const float grade[]={lo(.995f), .995f, lo(1.f), 1.f, hi(1.f), 1.005f, hi(1.005f)};
    const float alpha[]={0.f, lo(.001f), .001f, hi(.001f), 1.f};
    for(int bits=0;bits<32;bits++) for(float a:alpha)
    for(float br:grade) for(float gamma:grade) for(float con:grade) {
        Block g{};
        g.uPadFlags[0]=bits&1; g.uFlags2[0]=(bits>>1)&1; g.uFlags2[1]=(bits>>2)&1;
        g.uScreenNegative[3]=a; g.uParams0[2]=br; g.uParams0[3]=gamma; g.uParams1[2]=con;
        const auto neutral=[](float v){return v>=.995f && v<=1.005f;};
        const bool neg_ready = (bits & 8) != 0;
        const bool grade_ready = (bits & 16) != 0;
        Fs expected=FS_POSTPROCESS, actual=UNSET;
        if(!(bits&7) && neutral(gamma) && neutral(con)) {
            if(a<=.001f && neutral(br)) expected=FS_POSTPROCESS_FAST;
            else if(a>.001f && br==1.f && neg_ready) expected=FS_POSTPROCESS_NEGATIVE;
        }
        if(expected==FS_POSTPROCESS && grade_ready && !(bits&7) && a<=.001f) {
            expected=FS_POSTPROCESS_GRADE;
        }
        select_fs(g, neg_ready, grade_ready, &actual);
        if(actual!=expected) {
            std::fprintf(stderr,"flags=%d alpha=%.9g brightness=%.9g gamma=%.9g contrast=%.9g got=%d want=%d\n",
                         bits,a,br,gamma,con,actual,expected);
            return 1;
        }
    }
}
"""
        with tempfile.TemporaryDirectory() as folder:
            cpp, binary = Path(folder) / "selector.cpp", Path(folder) / "selector"
            cpp.write_text(program, encoding="utf-8")
            subprocess.run(["c++", "-std=c++17", str(cpp), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
