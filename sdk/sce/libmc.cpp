#include "mikupan/mikupan_region.h"
#include "libmc.h"
#include "mikupan/io/mikupan_file.h"
#include "mikupan/debug/mikupan_logging_c.h"
#include "typedefs.h"
#include <filesystem>
#include <stddef.h>
#include <string.h>


MIKUPAN_NAMESPACE_BEGIN

int retval = 0;
int mcRunCmdNo = 0;
char sifParamPath[0x3ff] = {0};

int sceMcInit()
{
    return sceMcExecFinish;
}

int sceMcSync(int mode, int *cmd, int *result)
{
    if (mcRunCmdNo == 0)
    {
        return sceMcExecIdle;
    }

    if (cmd != NULL)
    {
        *cmd = mcRunCmdNo;
    }

    mcRunCmdNo = 0;

    if (result != NULL)
    {
        *result = retval;
    }

    return sceMcExecFinish;
}

int sceMcDelete(int port, int slot, const char *name)
{
    mcRunCmdNo = SCE_MC_FUNC_DELETE;
    retval = sceMcResDeniedPermit;
    if (!name || !*name || strpbrk(name, "\\:")) return sceMcExecRun;

    // Validate before resolution. The normal user-path resolver discards
    // traversal components and creates missing parent directories.
    const auto relative = std::filesystem::path(name).relative_path();
    if (relative.empty()) return sceMcExecRun;
    auto target = std::filesystem::path(MikuPan_GetRelativePath("/"));
    if (target.empty()) return sceMcExecRun;
    std::error_code ec;
    for (const auto& part : relative)
    {
        if (part == "." || part == "..") return sceMcExecRun;
        if (part.empty()) continue;
        target /= part;
        if (std::filesystem::is_symlink(target, ec)) return sceMcExecRun;
    }

    if (std::filesystem::remove(target, ec))
        retval = sceMcResSucceed;
    else if (!ec || ec == std::errc::no_such_file_or_directory)
        retval = sceMcResNoEntry;
    else if (ec == std::errc::directory_not_empty)
        retval = sceMcResNotEmpty;
    else
        retval = sceMcResFailReplace;
    return sceMcExecRun;
}

int sceMcFormat(int port, int slot)
{
    mcRunCmdNo = SCE_MC_FUNC_FORMAT;
    retval = sceMcResSucceed;
    return sceMcExecRun;
}

int sceMcMkdir(int port, int slot, const char *name)
{
    info_log("MC requested folder creation: %s", name);
    mcRunCmdNo = SCE_MC_FUNC_MKDIR;
    retval = MikuPan_CreateFolder(name) ? sceMcResSucceed : sceMcResFailReplace;
    return sceMcExecRun;
}

int sceMcGetInfo(int port, int slot, int *type, int *free, int *format)
{
    *type = sceMcTypePS2;
    *free = 1000000;
    *format = 1;
    mcRunCmdNo = SCE_MC_FUNC_GETINFO;
    retval = sceMcResSucceed;
    return sceMcExecRun;
}

int sceMcWrite(int fd, const void *buffer, int size)
{
    info_log("MC requested file write: %s", sifParamPath);
    mcRunCmdNo = SCE_MC_FUNC_WRITE;
    retval = MikuPan_WriteFile(sifParamPath, buffer, size) ? size : sceMcResFailReplace;
    return sceMcExecRun;
}

int sceMcRead(int fd, void *buffer, int size)
{
    mcRunCmdNo = SCE_MC_FUNC_READ;
    // mcSync treats any nonnegative result as success, including zero.
    retval = MikuPan_ReadFile(sifParamPath, buffer, size) ? size : sceMcResNoEntry;
    return sceMcExecRun;
}

int sceMcClose(int fd)
{
    mcRunCmdNo = SCE_MC_FUNC_CLOSE;
    retval = sceMcResSucceed;
    return sceMcExecRun;
}

int sceMcOpen(int port, int slot, const char *name, int mode)
{
    info_log("MC requested file: %s", name);
    strncpy(sifParamPath, name, sizeof(sifParamPath) - 1);
    sifParamPath[sizeof(sifParamPath) - 1] = '\0';
    mcRunCmdNo = SCE_MC_FUNC_OPEN;
    retval = sceMcResSucceed;
    return sceMcExecRun;
}

int sceMcGetDir(int port, int slot, const char *name, unsigned mode, int maxent,
                sceMcTblGetDir *table)
{
    if (name == NULL || *name == 0)
    {
        return sceMcErrNullStr;
    }

    info_log("MC requested directory %s", name);

    strncpy(sifParamPath, name, sizeof(sifParamPath) - 1);
    sifParamPath[sizeof(sifParamPath) - 1] = '\0';

    mcRunCmdNo = SCE_MC_FUNC_GETDIR;

    const int count = MikuPan_GetListFiles(name, (MikuPan_McTblGetDir*)table, maxent);
    retval = count == 0 ? sceMcResNoEntry : count;

    return sceMcExecRun;
}
MIKUPAN_NAMESPACE_END
