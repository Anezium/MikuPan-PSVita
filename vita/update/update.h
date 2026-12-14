#pragma once

#include <atomic>
#include <cstddef>
#include <string>
#include <string_view>

namespace VitaUpdate {

constexpr size_t kMaxFeed = 512 * 1024;
constexpr size_t kMaxVpk = 32 * 1024 * 1024;
constexpr size_t kMaxInstalled = 64 * 1024 * 1024;
constexpr char kTitle[] = "PZEROEU01";
constexpr char kAsset[] = "Project-Zero-EU-25th.vpk";

struct Release {
    int version = 0; // 01.02 -> 102
    std::string tag;
    std::string sha256;
    std::string notes;
    size_t bytes = 0;
};

struct Progress {
    std::atomic<bool> cancel{false};
    std::atomic<unsigned> percent{0};
};

int parseVersion(std::string_view tag);
std::string displayVersion(int version);
std::string appVersion(int version);
std::string formatReleaseNotes(std::string_view body, size_t maxBytes = 260);
std::string buildUpdatePrompt(int installed, const Release& release, std::string_view question,
                              size_t maxBytes = 511);
bool selectRelease(const std::string& json, int installed, Release& selected);
bool checkGitHub(int installed, Release& selected, Progress& progress);
bool download(const Release& release, const std::string& path, Progress& progress);

enum class Result { Success, Cancelled, Storage, Download, Invalid, Failed, RecoveryRequired };

// All writes go to a fresh scratch directory until the complete package is verified.
// Paths below are supplied by the platform, never by the feed or archive.
struct Install {
    std::string app;
    std::string scratch;
    bool (*fetch)(const Release&, const std::string&, Progress&) = download;
    bool (*releaseMount)() = nullptr;
    int (*move)(const char*, const char*) = nullptr;
};

Result install(const Install& paths, const Release& next, int installed, Progress& progress);
void start();
void poll();
void shutdown();

} // namespace VitaUpdate
