// Host-only harness. The real updater never accepts an external package path.
#include "update.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;
using namespace VitaUpdate;
static fs::path fixture;
static int moves = 0, failAt = 0;
static bool released = false;
static std::string mode;

static int moveFile(const char* from, const char* to)
{
    assert(released);
    assert(!fs::exists(to));
    if (++moves == failAt || (mode == "broken-rollback" && moves == failAt + 1))
        return -1;
    return std::rename(from, to);
}

static bool fetch(const Release&, const std::string& path, Progress& progress)
{
    assert(!released);
    if (mode == "cancel")
        progress.cancel = true;
    fs::copy_file(fixture, path);
    if (mode == "truncate")
        fs::resize_file(path, 1024);
    return mode != "offline";
}

int main(int argc, char** argv)
{
    assert(parseVersion("v1.00-beta") == 100);
    assert(parseVersion("v1.0.1-beta") == 101);
    assert(parseVersion("v1.11") == 111);
    assert(parseVersion("v12.3.4") == 1234);
    assert(displayVersion(102) == "1.0.2" && appVersion(102) == "01.02");
    for (const char* bad : {"", "v", "1.02", "v-1.02", "v1.01.2", "v1.1.10", "v1.2",
                             "v1.02-dev", "v1.02/evil", "v.01", "v0.00", "v01.02"})
        assert(parseVersion(bad) == 0);

    if (argc == 2 && std::string(argv[1]) == "--live") {
        Release release;
        Progress progress;
        if (!checkGitHub(0, release, progress))
            return 1;
        std::cout << release.tag << " " << release.sha256 << '\n';
        return 0;
    }
    assert(argc == 7);
    fixture = argv[1];
    std::ifstream feed(argv[2], std::ios::binary);
    const std::string json{std::istreambuf_iterator<char>(feed), {}};
    mode = argv[3];
    failAt = std::stoi(argv[4]);
    const int installed = std::stoi(argv[5]);
    const int available = std::stoi(argv[6]);
    Release release;
    bool found = false;
    try {
        found = selectRelease(json, installed, release);
    } catch (const std::exception&) {
        assert(available == 0);
    }
    assert(found == (available != 0));
    if (!found)
        return 0;
    assert(release.version == available);
    if (mode == "feed")
        return 0;
    Progress progress;
    const Install paths{"app", "scratch", fetch, [] { released = mode != "busy"; return released; }, moveFile};
    const auto result = install(paths, release, installed, progress);
    std::cout << "result=" << int(result) << " moves=" << moves << "\n";
    if (mode == "success")
        assert(result == Result::Success && progress.percent == 100 && moves >= 4);
    else if (mode == "rollback" || mode == "busy")
        assert(result == Result::Failed && (mode == "busy" || moves >= failAt));
    else if (mode == "broken-rollback")
        assert(result == Result::RecoveryRequired && fs::is_directory("scratch"));
    else {
        assert(!released && !moves);
        if (mode == "offline") assert(result == Result::Download);
        else if (mode == "cancel") assert(result == Result::Cancelled);
        else if (mode == "storage") assert(result == Result::Storage);
        else assert(result == Result::Invalid);
    }
    return 0;
}
