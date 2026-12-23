#!/usr/bin/env python3
"""Exercise the actual GXM photo fade and negative passes on a host, without VitaSDK."""

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile


def function(source, name):
    """Only copy complete top-level definitions. Fail if the interface changes."""
    matches = list(re.finditer(
        rf'^(?:static |extern "C" )?[\w *]+?\b{re.escape(name)}\s*\([^;{{}}]*\)\s*\n\{{',
        source, re.MULTILINE))
    if len(matches) != 1:
        raise ValueError(f"Expected one definition of {name}, found {len(matches)}")
    match = matches[0]
    return source[match.start():source.index("\n}", match.end()) + 2]


def negative_definitions(root, gpu):
    base = root / "src/mikupan"
    utils = (base / "mikupan_utils.cpp").read_text(encoding="utf-8")
    ui = (base / "ui/mikupan_ui_settings.cpp").read_text(encoding="utf-8")
    renderer = (base / "rendering/mikupan_renderer.cpp").read_text(encoding="utf-8")
    shader = (root / "vita/shaders/postprocess_f.cg").read_text(encoding="utf-8")
    yield function(utils, "MikuPan_ClampInt")
    for name in ("MikuPan_ResolveAspect", "MikuPan_GetPictureSize",
                 "MikuPan_IsPs2ScaleResolution", "MikuPan_GetRenderResolutionSize"):
        yield function(ui, name)
    viewport = function(utils, "MikuPan_ConvertScreenToNDCCoord")
    yield viewport.replace("MikuPan_ConvertScreenToNDCCoord", "ReducedSceneViewport")
    yield "#define MIKUPAN_VITA_NATIVE_SCENE 1"
    yield viewport
    yield "#undef MIKUPAN_VITA_NATIVE_SCENE"
    yield function(utils, "MikuPan_ConvertPs2ScreenCoordToNDCMaintainAspectRatio")
    yield function(renderer, "MikuPan_ConvertPs2RectToRenderTextureUv")
    for effect in ("MikuPan_ApplyScreenNegative", "MikuPan_CaptureSceneFeedbackFrame"):
        if "MikuPan_CopyCurrentSceneToTexture(" not in function(renderer, effect):
            raise ValueError(f"{effect} must fill a physical scene-sized target")
    yield "#define __vita__ 1"
    yield function(renderer, "MikuPan_GetSceneCopyAllocSize")
    yield function(renderer, "MikuPan_CopyCurrentSceneToTexture")
    yield renderer[renderer.index("struct BlurFrame"):renderer.index("static int g_photo_capture_suppress")]
    for name in ("CurrentBlurCamera", "SameBlurCamera", "MikuPan_RequestGhostFrame",
                 "MikuPan_CaptureGhostFrame", "MikuPan_RequestPreviousBlurFrame",
                 "MikuPan_ResetBlurFrameHistory", "MikuPan_IsValidEnemyOutCaptureSlot",
                 "MikuPan_ReleaseEnemyOutCaptureSlot", "MikuPan_EnsureEnemyOutCaptureTexture",
                 "MikuPan_CaptureEnemyOutScreen"):
        yield function(renderer, name)
    yield "#undef __vita__"
    for name in ("MikuPan_EnsurePauseCaptureTexture", "MikuPan_PreparePauseCapture",
                 "MikuPan_CapturePauseScreen", "MikuPan_ClearPauseScreenCapture",
                 "MikuPan_GetPauseScreenCaptureTexture"):
        yield function(renderer, name)
    # Use the actual submitted quad and Cg coverage predicates as independent oracles.
    frame = function(renderer, "MikuPan_EndFrame")
    start = frame.index("float quad[] = {")
    yield "static const " + frame[start:frame.index("};", start) + 2]
    start = frame.index("float photo_negative_content_rect[4] = ")
    yield "static const " + frame[start:frame.index("};", start) + 2]
    if "ConvertPs2RectToRenderTextureUv(photo_negative_content_rect" in re.sub(r"\s+", "", frame):
        raise ValueError("the negative must cover the whole scene, like its source")
    start = shader.index("bool in_content =")
    end = shader.index("{", shader.index("if (in_content", start))
    yield ("bool ShaderMask(UV vUV, Rect uPhotoNegativeContentRect, Rect uPhotoNegativeRect) {\n"
           + shader[start:end] + "return true;\nreturn false;\n}")
    selector = function(gpu, "SelectPrograms")
    start = selector.rindex("case POSTPROCESS_SHADER:")
    end = selector.index("case SHADOW_SILHOUETTE_SHADER:", start)
    yield ("void SelectPostprocess(GxmFsId *out_fs) { switch (g_current_shader) {\n"
           + selector[start:end] + "default: assert(false);\n}}")
    for name in ("DrawArraysInternal", "MikuPan_VitaGpuMatchesSpriteUpload",
                 "TryPhotoNegativeWindow", "MikuPan_GPUDrawArrays"):
        yield function(gpu, name)


def main():
    tools = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=tools.parent)
    args = parser.parse_args()
    gpu = args.root.resolve() / "vita/gpu_gxm"
    source = (gpu / "mikupan_gpu_gxm.cpp").read_text(encoding="utf-8")
    negative = negative_definitions(args.root, source)
    start = source.index("static volatile unsigned int *g_photo_notif_addr")
    end = source.index("static SceGxmNotification NextPhotoNotification", start)
    definitions = [source[start:end]]
    for name in ("NextPhotoNotification", "ReadPhotoPixels", "DrawArraysInternal",
                 "MikuPan_VitaGpuMatchesSpriteUpload", "MikuPan_VitaGpuDrawPhotoPreview",
                 "MikuPan_VitaGpuSubmitPhoto", "MikuPan_VitaGpuReadPhoto",
                 "MikuPan_VitaGpuPhotoFade", "MikuPan_VitaGpuBlackReviewDraw"):
        definitions.append(function(source, name))
    sprite = args.root / "src/mikupan/rendering/mikupan_sprite.cpp"
    source = sprite.read_text(encoding="utf-8")
    for name in ("CheckPhotoReviewRectangle", "PhotoReviewDrawMatches", "SkipBlackReviewDraw"):
        definitions.append(function(source, name))

    compiler = shlex.split(os.environ.get("CXX", "c++"))
    flags = ["-std=c++17", "-O2", "-UNDEBUG"]
    sanitizer = os.environ.get("MIKUPAN_SANITIZE")
    if sanitizer:
        flags.extend([f"-fsanitize={sanitizer}", "-fno-omit-frame-pointer",
                      "-fno-sanitize-recover=all"])
    with tempfile.TemporaryDirectory(prefix="photo-fade-") as tmp:
        directory = Path(tmp)
        for case, code in (("photo_fade", definitions), ("photo_negative", negative)):
            (directory / f"{case}.inc").write_text("\n\n".join(code), encoding="utf-8")
            exe = directory / case
            subprocess.run([*compiler, *flags, "-I", str(directory), "-I", str(gpu),
                            str(tools / f"test_vita_{case}.cpp"), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
