#!/usr/bin/env python3
"""Build a host harness for real EU/US save logic in a private directory."""
import ast
import os
import re
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile


def snippets(src, out):
    # Extract the I/O and UI entry points without building a renderer.
    def get(target):
        return (src / target).read_text(encoding="utf-8")

    def put(target, data):
        (out / target).write_text(data, encoding="utf-8")

    def sliceof(data, begin, end):
        start = data.index(begin)
        return data[start:data.index(end, start + len(begin))]

    ui=get('mikupan/ui/mikupan_rml_save_load.cpp')
    options=get('mikupan/ui/mikupan_rml_options.cpp')
    # Compile the actual choice, including the getter and setter used in the menu.
    # The host substitute for RmlUi stores its callbacks and untranslated text.
    marker = '"Frame Rate",'
    row_start = options.rindex('rows.push_back(Choice(', 0, options.index(marker))
    row = options[row_start:options.index('));', options.index(marker)) + 3]
    put('fps_choice.inc', row)
    help_text = ast.literal_eval('(' + row.split('Fixed(', 1)[1].split('),', 1)[0] + ')')
    keys = ['Frame Rate', help_text, *re.findall(r'"([^"]+)"', row.split('{', 1)[1].split('}', 1)[0])]
    for locale in ('fr', 'es', 'it', 'de'):
        catalog=(src.parent/'resources/lang'/f'{locale}.po').read_text(encoding="utf-8")
        for key in keys:
            found = re.findall(r'^msgid "' + re.escape(key) + r'"\nmsgstr "(.+)"$', catalog, re.M)
            if len(found) != 1:
                raise ValueError(f"{locale} needs exactly one translation for {key}")
    io=get('mikupan/io/mikupan_file.cpp')
    mc=get('mc/mc_main.cpp')
    put('ui.inc',sliceof(ui,'static std::filesystem::path MikuPan_RmlSaveLoadDirectory(void)\n{','static bool MikuPan_RmlSaveLoadReadGameplayData(')
        +sliceof(ui,'static bool MikuPan_RmlSaveLoadTemporaryIsComplete(','static void MikuPan_RmlSaveLoadScan(void)\n{')
        +sliceof(ui,'enum class MikuPanSaveLoadSlotResult','static int MikuPan_RmlSaveLoadSelectedEntry(void)\n{'))
    put('io.inc','#ifdef __vita__\n'+sliceof(io,'static std::filesystem::path VitaAlbumSlot(','u_int MikuPan_GetFileSize(')
        +sliceof(io,'u_char MikuPan_FolderExists(const char *folder)','MIKUPAN_NAMESPACE_END'))
    put('mc.inc',sliceof(mc,'char mcCtrlLoad()\n{','char mcCtrlMakeDir()\n{'))
    album = get('ingame/menu/ig_album.cpp')
    put('album_name.inc',
        sliceof(album, '#define BASE_ADDRESS ', '\n\n')
        + '\n' + sliceof(get('ingame/menu/ig_menu.cpp'), 'int Get4Byte(u_char *addr)\n{',
                          'int64_t GetIngameMSGAddr(')
        + sliceof(album, 'u_char* GetSubjectNameAddr(u_short kind,', 'static void IngameAlbumSort()'))
    (out / "psp2/io").mkdir(parents=True)
    (out / "psp2/kernel").mkdir(parents=True)
    put("psp2/io/stat.h", '#pragma once\nextern "C" int sceIoMkdir(const char*, int);\n')
    put("psp2/kernel/processmgr.h", '#pragma once\nextern "C" unsigned sceKernelGetProcessTimeLow();\n')
    (out / "psp2common/kernel").mkdir(parents=True)
    put("psp2common/kernel/threadmgr.h", "#pragma once\nusing SceUID = int;\n"
        "using SceKernelThreadEntry = int (*)(unsigned, void*);\n")
    put("psp2/io/fcntl.h", '#pragma once\nextern "C" int sceIoSync(const char*, int);\n'
                           'extern "C" int sceIoRename(const char*, const char*);\n')
    put("platform.h", '#include "typedefs.h"\n#define __vita__ 1\n')


def main():
    if sys.argv[1:] not in ([], ["--qa"], ["--eu"]):
        sys.exit(f"Usage: {sys.argv[0]} [--qa|--eu]")
    root = Path(__file__).resolve().parents[1]
    engine = root / "engine/MikuPan"
    deps = Path(os.environ.get("FFV_DEPS_DIR", Path.home() / "vita-j0/fatal-frame/deps"))
    sources = [engine / name for name in (
        "src/main/glob.cpp", "src/mc/mc_exec.cpp", "src/mc/mc_acs.cpp", "sdk/sce/libmc.cpp",
        "src/mikupan/mikupan_memory.cpp", "src/mikupan/save/mikupan_save_codec.cpp",
        "src/mikupan/mikupan_config.cpp", "src/mikupan/mikupan_utils.cpp",
        "src/mikupan/mikupan_config_ini.cpp")]
    sources += [root / "vita/platform/vita_user_migration.cpp", Path(__file__).with_suffix(".cpp")]
    flags = shlex.split(os.environ.get("CXX", "c++"))
    flags += ["-std=gnu++20", "-O1", "-UNDEBUG", "-fno-strict-aliasing", "-fsigned-char",
              "-fwrapv", "-fno-fast-math", "-ffp-contract=off", "-ffunction-sections",
              "-fdata-sections", "-DSPDLOG_COMPILED_LIB"]
    libs = ["-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections"]
    if os.environ.get("MIKUPAN_SANITIZE"):
        flags += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"], "-fno-sanitize-recover=all",
                  "-fno-omit-frame-pointer"]
    if not os.environ.get("SDL3_ROOT") and shutil.which("pkg-config") and not subprocess.call(
            ["pkg-config", "--exists", "sdl3"]):
        libs += shlex.split(subprocess.check_output(["pkg-config", "--libs", "sdl3"], text=True))
        flags += shlex.split(subprocess.check_output(["pkg-config", "--cflags", "sdl3"], text=True))
    else:
        sdl = Path(os.environ.get("SDL3_ROOT", "/opt/homebrew/opt/sdl3"))
        flags += ["-I", sdl / "include"]
        libs += ["-L", sdl / "lib", "-lSDL3"]
    with tempfile.TemporaryDirectory(prefix="save-tests-") as tmp:
        base = Path(tmp)
        snippets(engine / "src", base)
        for directory in (base, engine / "sdk", engine / "src", deps / "spdlog/include",
                          deps / "cglm/include", deps / "inipp/inipp", root / "vita/platform"):
            flags += ["-I", directory]
        flags += ["-include", base / "platform.h"]
        for region in (("eu",) if sys.argv[1:] else ("eu", "us")):
            work = base / region
            work.mkdir()
            env = dict(os.environ, HOME=str(work), CFFIXED_USER_HOME=str(work),
                       XDG_CONFIG_HOME=str(work), TMPDIR=str(work))
            defines = ["-DBUILD_EU_VERSION"] if region == "eu" else []
            if "--qa" in sys.argv:
                defines.append("-DMIKUPAN_VITA_QA=1")
            subprocess.run(flags + defines + sources + libs + ["-o", work / "test"],
                           cwd=work, env=env, check=True)
            subprocess.run([work / "test"], cwd=work, env=env, check=True)


if __name__ == "__main__":
    main()
