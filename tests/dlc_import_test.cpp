// unit test for sdk/runtime/core/dlc_import: run by tests/run.sh with a folder of made-up packages (make_dlc.py):
//   <src>/E/TDATA/4D530017/$C/4D530017000000F0   good, signed for a console's key
//   <src>/E/TDATA/4D530017/$C/4D530017000000F1   one file damaged
//   <src>/E/TDATA/4D530017/$C/4D530017000000F4   F0's European copy (the same PackageNumber)
//   <src>/content/u                              a title update laid out as a community installer does
//   <src>/E/TDATA/4D530004/$C/4D530004000000F0   another game's
//   <src>/E/TDATA/4D530017/$U/<anything>          a title update
#include "core/dlc_import.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace fs = std::filesystem;
using namespace dlcimport;

static std::vector<uint8_t> Read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
}

static bool SignedForPort(const fs::path& meta) {
    static const uint8_t zero[16] = {};
    std::vector<uint8_t> m = Read(meta);
    uint8_t sig[20];
    return Signature(m, 0x4D530017, zero, sig) && std::memcmp(sig, m.data(), 20) == 0;
}

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    fs::path src = argv[1], dest = fs::path(argv[2]) / "E" / "TDATA" / "4d530017" / "$C";
    const uint32_t title = 0x4D530017;

    // from the drive's root, as a copy of an Xbox's E drive
    gameimport::Progress progress;
    Found f = Find(src, title, &progress);
    for (const Package& p : f.packages)
        std::printf("found %s '%s' %u files %llu bytes ok=%d %s\n", p.folder.c_str(), p.name.c_str(), p.files,
                    (unsigned long long)p.bytes, p.ok, p.problem.c_str());
    std::printf("other titles %u, updates %u, copies %u, hashed %llu of %llu\n", f.other_titles, f.updates, f.copies,
                (unsigned long long)progress.done, (unsigned long long)progress.total);
    assert(f.packages.size() == 2 && f.other_titles == 1 && f.updates == 2 && f.copies == 1 && !f.truncated);
    assert(f.packages[0].number == 60);
    assert(f.packages[0].folder == "4D530017000000F0" && f.packages[0].ok && f.packages[0].name == "Test Pack");
    assert(f.packages[0].files == 4);
    assert(f.packages[1].folder == "4D530017000000F1" && !f.packages[1].ok);
    assert(f.packages[1].problem.find("Data.bin") != std::string::npos);
    assert(Summary(f.packages) == "2 packs: Test Pack, Test Pack");

    // the same from a package's own folder and from its ContentMeta.xbx
    fs::path good = src / "E" / "TDATA" / "4D530017" / "$C" / "4D530017000000F0";
    assert(Find(good, title).packages.size() == 1 && Find(good, title).packages[0].ok);
    assert(Find(good / "ContentMeta.xbx", title).packages.size() == 1);
    assert(!SignedForPort(good / "ContentMeta.xbx"));  // a console's

    // imported: the good one only, signed for the port, the source left as it was
    std::vector<uint8_t> before = Read(good / "ContentMeta.xbx");
    std::string error;
    assert(Import(f.packages, dest, title, progress, error));
    assert(fs::is_directory(dest / "4D530017000000F0") && !fs::exists(dest / "4D530017000000F1"));
    assert(SignedForPort(dest / "4D530017000000F0" / "ContentMeta.xbx"));
    assert(Read(dest / "4D530017000000F0" / "ContentMeta.xbx")[0x30] == (1 | 4));  // listed in either region
    assert(Read(good / "ContentMeta.xbx") == before);
    assert(Read(dest / "4D530017000000F0" / "Test" / "Data.bin") == Read(good / "Test" / "Data.bin"));
    for (auto& e : fs::directory_iterator(dest)) assert(e.path().filename().string()[0] != '.');  // no temporary left

    // what is installed; again over itself (signed in place) and again from the source (replaced)
    std::vector<Package> in = Installed(dest, title);
    assert(in.size() == 1 && in[0].ok && in[0].name == "Test Pack");
    Found again = Find(dest, title);
    assert(again.packages.size() == 1 && again.packages[0].ok);
    assert(Import(again.packages, dest, title, progress, error));
    assert(Import(f.packages, dest, title, progress, error));
    assert(Installed(dest, title).size() == 1 && SignedForPort(dest / "4D530017000000F0" / "ContentMeta.xbx"));
    assert(Installed(dest, 0x4D530004).empty());
    std::printf("dlc import: ok\n");
    return 0;
}
