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
            self.assertCountEqual(re.findall(r'"(\w+)"', names.group(1)),
                                  [name for name, shader_type in targets if shader_type == kind])

    def test_compiled_files(self):
        for name, record in self.shaders.items():
            with self.subTest(shader=name):
                cg = (SHADER_DIR / (name + ".cg")).read_bytes()
                gxp = (SHADER_DIR / (name + ".gxp")).read_bytes()
                self.assertEqual(hashlib.sha256(cg).hexdigest(), record["cg_sha256"])
                self.assertEqual(hashlib.sha256(gxp).hexdigest(), record["gxp_sha256"])
                self.assertEqual(len(gxp), record["gxp_bytes"])
                self.assertEqual(gxp[:4], b"GXP\0")
                size, = struct.unpack_from("<I", gxp, 8)
                self.assertEqual((size + 3) & ~3, len(gxp))
                self.assertFalse(any(gxp[size:]))
                self.assertEqual(bool(gxp[20] & 8), record["discard"])

    def test_alpha_rejection(self):
        for name in OPAQUE_MUST_NOT_DISCARD:
            self.assertFalse(self.shaders[name]["discard"], name)
        for name in ("mesh_cutout_spot_f", "mesh_cutout_spot2_f", "sprite_cutout_f",
                      "mesh_cutout_spot2du_f",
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
                if "skin" in name:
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
                self.assertEqual(layout, 0xE4, param)
                params[param] = ("float4" if kind == 1 else "half4", length)
                offsets = range(slot, slot + length * (4 if kind == 1 else 2))
                self.assertTrue(words.isdisjoint(offsets), param)
                words.update(offsets)
        self.assertEqual(words, set(range(len(words))))
        return params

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
            ("heat_deform_color_f", ("uRenderSize",)),
            ("heat_particle_color_f", ("uFramebufferUvOffset", "uFramebufferUvScale", "uFramebufferContentUvMax")),
            ("heat_pair_f", ("uRenderSize",)),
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
