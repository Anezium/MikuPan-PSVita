#!/usr/bin/env python3
"""Compare the shipped Cg with the v2.4.1 control flow using Clang vectors."""

import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest


TOOLS = Path(__file__).resolve().parent
SHADERS = Path(os.environ.get("MIKUPAN_SHADER_DIR", TOOLS.parent / "vita/shaders"))


# Freeze only the changed blocks from 76ce5733. Both paths use the same actual
# shader inputs, texture probes, alpha tests, and subsequent colour processing.
FEEDBACK = r"""    if (uPadFlags.x > 0.5f)
    {
        float strength = saturate(uPs2Feedback.x);
        if (strength > 0.001f)
        {
            if (uPadFlags.y > 0.5f)
            {
                float ghost = clamp(uPs2Feedback.w * strength, 0.0f, 0.20f);
                if (ghost > 0.0001f)
                {
                    float2 texel = float2(1.0f, 1.0f) / max(uTextureSize.xy, float2(1.0f, 1.0f));
                    float2 cuv = clamp(vUV, texel * 0.5f, float2(1.0f, 1.0f) - texel * 0.5f);
                    float3 prev = tex2D(uAuxTexture, cuv).rgb;
                    color = lerp(color, prev, ghost);
                }
            }
            float burn = saturate(uPs2Feedback.y * strength);
            color = lerp(color, color * color, burn);
            float sat = lerp(1.0f, clamp(uPs2Feedback.z, 0.5f, 1.5f), strength);
            float luma = dot(color, float3(0.299f, 0.587f, 0.114f));
            color = lerp(float3(luma, luma, luma), color, sat);
        }
    }

"""
HEAT = r"""    bool resolve_deform = false;
    bool modulate_only = false;
    // The CPU uploads exact integers. Avoid a half-way float-to-integer pack on SGX.
    float mode = uFlags2.w;
    float2 screen_uv = saturate(vWpos.xy / max(uRenderSize.xy, float2(1.0f, 1.0f)));

    if (mode == 1.0f)
    {
        src_uv = screen_uv;
        dst_uv = screen_uv;
    }
    else if (mode == 2.0f)
    {
        src_uv = saturate(vUV);
        dst_uv = screen_uv;
        resolve_deform = true;
    }
    else if (mode == 3.0f)
    {
        src_uv = clamp(uFramebufferUvOffset.xy + vUV * uFramebufferUvScale.xy,
                       uFramebufferUvOffset.xy,
                       uFramebufferContentUvMax.xy);
        dst_uv = src_uv;
        modulate_only = true;
    }
    else if (mode == 4.0f)
    {
        src_uv = screen_uv;
        dst_uv = screen_uv;
        modulate_only = true;
    }
    else if (mode == 5.0f)
    {
        src_uv = saturate(vUV);
        dst_uv = src_uv;
        modulate_only = true;
    }
    else
    {
        src_uv = clamp(uFramebufferUvOffset.xy + vUV * uFramebufferUvScale.xy,
                       uFramebufferUvOffset.xy,
                       uFramebufferContentUvMax.xy);
        dst_uv = clamp(uFramebufferUvOffset.xy + vDstUV * uFramebufferUvScale.xy,
                       uFramebufferUvOffset.xy,
                       uFramebufferContentUvMax.xy);
    }

"""
SPOTS = r"""    if (uSpotCount.x > 0.5f)
    {
        for (int k = 0; k < 3; k++)
        {
            if ((float)k >= uSpotCount.x)
                break;
            float3 L = uSpotPos[k].xyz - vViewPos;
            float dist2 = dot(L, L);
            float inv_dist = rsqrt(max(dist2, 1e-6f));
            half3 Ldir = (half3)(L * inv_dist);
            half cd = max(dot(Ldir, uSpotDir[k].xyz), 0.0h);
            half cos2 = cd * cd;
            if (cos2 > (half)uSpotInt[k].x)
            {
                half gate = saturate((cos2 - (half)uSpotInt[k].x) * (half)uSpotInt[k].y);
                half NdotL = max(dot(vNormalVS, Ldir), 0.0h);
                half intensity = min((half)(NdotL * uSpotPow[k].x * inv_dist), 1.0h);
                half s2 = intensity * intensity;
                half s4 = s2 * s2;
                half spec = s4 * s4;
                lightCol += (uSpotDiff[k].rgb * intensity + uSpotSpec[k].rgb * spec) * gate;
            }
        }
    }

"""


def reassemble_heat(original, output):
    """Rebuild the optimized GXP from the v2.4.1 compiler output with VitaGX."""
    if hashlib.sha256(original.read_bytes()).hexdigest() != (
            "42f14a1e15db2b5cbcb1f435f89b8c7ce18055253794fb4a8ab7667aea00f700"):
        raise ValueError("Expected the 76ce5733 heat_haze_f.gxp")
    tool = os.environ.get("GXPTOOL", "gxptool")
    text = subprocess.check_output([tool, "disasm", original], text=True)
    header, body = text.split("\n.primary\n")
    code = [line.split(";")[0].strip() for line in body.splitlines() if line.strip()]
    if len(code) != 104:
        raise ValueError("Unexpected heat program layout")

    # Primary instruction indices in the pinned input. For modes 2 through 5 the
    # uniform float comparison feeds the branch directly. Drop the
    # intermediate byte predicates without changing the discard sequence.
    for pc in (18, 23, 28, 33):
        code[pc + 1:pc + 4] = [""] * 3

    # Modes 3/4/5 already have their source in r2. Share the modulation
    # flag and skip packing the unused destination. Mode 1 also uses
    # only one texture read and obtains its destination from that read.
    keep = [i for i, op in enumerate(code) if op and i not in (50, 51, 53, 54, 55, 60, 73)]
    targets = {32: 59, 52: 59}  # mode 4 and mode 5 join mode 3
    for pc in keep:
        # Strip the flag inherited from the compiler on the four remaining
        # byte predicates. Leave skipinv and all branch targets intact.
        if code[pc].startswith("tst.fpsub.u8 "):
            code[pc] = code[pc].replace(" onceonly", "")
        branch = re.fullmatch(r"(.*br )\+(\d+)", code[pc])
        if branch:
            target = targets.get(pc, pc + int(branch[2]))
            code[pc] = branch[1] + "+" + str(keep.index(target) - keep.index(pc))
    with tempfile.TemporaryDirectory() as directory:
        asm = Path(directory) / "heat.txt"
        asm.write_text(header + "\n.primary\n" + "".join("\t" + code[i] + "\n" for i in keep),
                       encoding="utf-8")
        subprocess.run([tool, "asm", asm, output], check=True)


def adapt(source):
    """Adapt Cg constructors, precision casts and discard to the host shim."""
    source = re.sub(r"(\d+\.\d+)h\b", r"half(\1f)", source)
    source = re.sub(r"\b(float[234]|half[34])\(", r"make_\1(", source)
    source = source.replace("(half3)(L * inv_dist)", "to_half(L * inv_dist)")
    source = re.sub(r"\(half3\)(tex2D\([^)]+\)\.rgb)", r"to_half(\1)", source)
    source = source.replace("(half4)tex2D(uTexture, vUV)", "to_half(tex2D(uTexture, vUV))")
    return source.replace("discard;", "return reject();")


def diffuse(name):
    source = (SHADERS / f"{name}.cg").read_text(encoding="utf-8")
    _, main = source.split(" main(", 1)
    params, body = main.split(")", 1)
    fields = [p.strip().removeprefix("uniform ").split(" : ")[0] + ";" for p in params.split(",")]
    body = adapt(body).replace("(half3)(src", "to_half(src")
    body = body.replace("half2(", "make_half2(").replace("(half2)make_float2(", "to_half(make_float2(")
    body = re.sub(r"to_half\(make_float2\(([^;]+)\);", r"to_half(make_float2(\1));", body)
    body = body.replace("(half2)(f * power * inv)", "to_half(to_float(f) * power * inv)")
    body = body.replace("max(dist2, 1e-6f)", "max(dist2, make_float2(1e-6f,1e-6f))")
    return f"struct {name} {{\n" + "\n".join(fields) + "\nhalf4 run() " + body + "\n};\n"


def fragment(name, begin, end, original):
    source = (SHADERS / f"{name}.cg").read_text(encoding="utf-8")
    result, main = source.split(" main(", 1)
    params, body = main.split(")", 1)
    fields = [p.strip().removeprefix("uniform ").split(" : ")[0] + ";" for p in params.split(",")]
    start = body.index(begin)
    reference = body[:start] + original + body[body.index(end, start):]
    return (f"struct {name} {{\n" + "\n".join(fields) +
            f"\n{result} reference() " + adapt(reference) +
            f"\n{result} run() " + adapt(body) + "\n};\n")


class Wave2Tests(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("GXPTOOL") or shutil.which("gxptool"),
                         "set GXPTOOL to check the assembled heat program")
    def test_heat_reassembly(self):
        shipped = SHADERS / "heat_haze_f.gxp"
        with tempfile.TemporaryDirectory(prefix="ff1-heat-") as directory:
            original = Path(directory) / "base.gxp"
            original.write_bytes(subprocess.check_output(
                ["git", "show", "76ce5733:vita/shaders/heat_haze_f.gxp"], cwd=TOOLS))
            rebuilt = Path(directory) / "heat.gxp"
            reassemble_heat(original, rebuilt)
            self.assertEqual(rebuilt.read_bytes(), shipped.read_bytes())
        text = subprocess.check_output(
            [os.environ.get("GXPTOOL", "gxptool"), "disasm", shipped], text=True)
        self.assertEqual(text.count("onceonly"), 0, "unexpected onceonly in heat_haze_f")
        secondary, primary = text.split("\n.secondary\n")[1].split("\n.primary\n")
        self.assertEqual((len(primary.strip().splitlines()), len(secondary.strip().splitlines())),
                         (85, 4))
        self.assertEqual(len(re.findall(r"tst\.sub\.f32 p0,[^\n]*\n\s*p0 br ", primary)), 4)

    def test_fragment_parity(self):
        fragments = [
            *(diffuse(f"mesh_{kind}_spot{count}du_f")
              for kind in ("cutout", "opaque") for count in (1, 2)),
            fragment("postprocess_f", "    float feedback =", "    if (uFlags2.x", FEEDBACK),
            fragment("heat_haze_f", "    float mode =", "    half3 src =", HEAT),
            *(fragment(f"mesh_{kind}_f", "    for (int k", "    half lg =", SPOTS)
              for kind in ("cutout", "opaque")),
        ]
        with tempfile.TemporaryDirectory(prefix="ff1-wave2-") as directory:
            work = Path(directory)
            (work / "fragments.inc").write_text("\n".join(fragments), encoding="utf-8")
            exe = work / "wave2"
            command = [os.environ.get("CLANGXX", "clang++"), "-std=c++17", "-O1",
                       "-fno-fast-math", "-ffp-contract=off", "-fno-omit-frame-pointer",
                       "-fsanitize=" + os.environ.get("MIKUPAN_SANITIZE", "address,undefined"),
                       "-fno-sanitize-recover=all", "-I", str(work)]
            subprocess.run(command + [str(TOOLS / "test_vita_shaders_wave2.cpp"), "-o", str(exe)],
                           cwd=work, check=True)
            subprocess.run([exe], cwd=work, check=True)


if __name__ == "__main__":
    unittest.main()
