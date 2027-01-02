// Host-only harness. The real updater never accepts an external package path.
#include "update.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

namespace fs = std::filesystem;
using namespace VitaUpdate;
static fs::path fixture;
static int moves = 0, failAt = 0;
static bool released = false;
static std::string mode;
static std::vector<std::string> placed;

static int moveFile(const char* from, const char* to)
{
    assert(released);
    assert(!fs::exists(to));
    if (++moves == failAt || (mode == "broken-rollback" && moves == failAt + 1))
        return -1;
    if (std::string_view(from).starts_with("scratch/new-"))
        placed.emplace_back(to);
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

static bool isValidUtf8(std::string_view s)
{
    for (size_t i = 0; i < s.size();) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        size_t len = 0;
        if ((b & 0x80) == 0) len = 1;
        else if ((b & 0xE0) == 0xC0) len = 2;
        else if ((b & 0xF0) == 0xE0) len = 3;
        else if ((b & 0xF8) == 0xF0) len = 4;
        else return false;
        if (i + len > s.size()) return false;
        for (size_t k = 1; k < len; ++k) {
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80)
                return false;
        }
        i += len;
    }
    return true;
}

static void checkReleaseNotesAndPrompt()
{
    assert(parseVersion("v1.1.0-beta") == 110);
    assert(parseVersion("v1.10-beta") == 110);
    assert(displayVersion(110) == "1.1.0" && appVersion(110) == "01.10");

    assert(formatReleaseNotes("").empty());
    assert(formatReleaseNotes("   \r\n## Heading only\r\n---\r\n").empty());

    const std::string md =
        "<!-- internal note -->\r\n"
        "## What's New\r\n"
        "- **Mirror fix**: stable 30 FPS in Night 1 (`room 26`)\r\n"
        "* Fixed 1-5 FPS drop after ~20 minutes ([details](https://example.com/pr/1))\r\n"
        "+ Native PlayStation auto-updater ![badge](https://example.com/a.png)\r\n"
        "```\n"
        "- ignored code block bullet\n"
        "```\n"
        "## Installation\r\n"
        "- Should not appear from second section\r\n";
    const std::string formatted = formatReleaseNotes(md);
    assert(formatted.find("\xE2\x80\xA2 Mirror fix: stable 30 FPS in Night 1 (room 26)") != std::string::npos);
    assert(formatted.find("\xE2\x80\xA2 Fixed 1-5 FPS drop after ~20 minutes (details)") != std::string::npos);
    assert(formatted.find("\xE2\x80\xA2 Native PlayStation auto-updater") != std::string::npos);
    assert(formatted.find("https://") == std::string::npos);
    assert(formatted.find("ignored code block") == std::string::npos);
    assert(formatted.find("second section") == std::string::npos);
    assert(formatted.find("internal note") == std::string::npos);
    assert(isValidUtf8(formatted));

    const std::string plain = formatReleaseNotes("Improved stability and fixed rare crash.\nSecond line.");
    assert(plain == "Improved stability and fixed rare crash.\nSecond line.");

    // Stress UTF-8 truncation at every small/medium byte boundary.
    const std::string utf8Heavy =
        "- Amélioration majeure des performances écran/miroir (résolution native 960×544) — zéro saccade\n"
        "- Correction de la chute à 1–5 FPS après vingt minutes de jeu et cinématiques 🔥\n"
        "- Mise à jour native PlayStation vérifiée par empreinte SHA-256 côté console\n"
        "- Quatrième ligne très longue avec des accents éèêëàâçîïôùûü et caractères spéciaux\n";
    for (size_t limit : {size_t(1), size_t(2), size_t(3), size_t(10), size_t(31), size_t(64), size_t(120), size_t(260)}) {
        const std::string out = formatReleaseNotes(utf8Heavy, limit);
        assert(out.size() <= limit);
        assert(isValidUtf8(out));
    }

    Release rel;
    rel.version = 111;
    rel.bytes = 11515622;
    const char* questions[] = {
        "Download this update from GitHub and restart the game?",
        "Télécharger cette mise à jour depuis GitHub et redémarrer le jeu ?",
        "Scaricare questo aggiornamento da GitHub e riavviare il gioco?",
        "¿Descargar esta actualización de GitHub y reiniciar el juego?",
        "Dieses Update von GitHub herunterladen und das Spiel neu starten?",
    };
    // Empty notes -> classic compact 2-section prompt.
    const std::string noNotes = buildUpdatePrompt(110, rel, questions[0], 511);
    assert(noNotes == "Project Zero  v1.1.0  \xE2\x86\x92  v1.1.1  (11.0 MiB)\n\n"
                      "Download this update from GitHub and restart the game?");
    // Populated notes -> bounded strictly under SCE_MSG_DIALOG_USER_MSG_SIZE (512) in every language.
    rel.notes = formatReleaseNotes(utf8Heavy, 400);
    for (const char* q : questions) {
        const std::string prompt = buildUpdatePrompt(110, rel, q, 511);
        assert(prompt.size() <= 511);
        assert(isValidUtf8(prompt));
        assert(prompt.find("v1.1.0") != std::string::npos);
        assert(prompt.find("v1.1.1") != std::string::npos);
        assert(prompt.find(q) != std::string::npos);
        assert(prompt.find("\xE2\x80\xA2 ") != std::string::npos);
    }
}

int main(int argc, char** argv)
{
    assert(parseVersion("v1.00-beta") == 100);
    assert(parseVersion("v1.0.1-beta") == 101);
    assert(parseVersion("v1.11") == 111);
    assert(parseVersion("v12.3.4") == 1234);
    assert(parseVersion("v2.0.0") == 200 && parseVersion("v2.00") == 200);
    assert(appVersion(200) == "02.00" && displayVersion(200) == "2.0.0");
    assert(parseVersion("v2.5.0") == 250 && parseVersion("v2.4.1") == 241);
    assert(appVersion(250) == "02.50" && displayVersion(250) == "2.5.0");
    assert(parseVersion("v2.0") == 0);
    assert(displayVersion(102) == "1.0.2" && appVersion(102) == "01.02");
    for (const char* bad : {"", "v", "1.02", "v-1.02", "v1.01.2", "v1.1.10", "v1.2",
                             "v1.02-dev", "v1.02/evil", "v.01", "v0.00", "v01.02"})
        assert(parseVersion(bad) == 0);
    checkReleaseNotesAndPrompt();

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
    if (mode == "success") {
        assert(result == Result::Success && progress.percent == 100 && moves >= 4);
        assert(placed.size() >= 2 && placed.back() == "app/eboot.bin");
        assert(placed[placed.size() - 2] == "app/sce_sys/param.sfo");
    }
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
