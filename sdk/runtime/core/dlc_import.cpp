// mechassault-recomp patch: the player's downloadable content brought into the port's hard disk (dlc_import.h)
#include "core/dlc_import.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <set>
#include <system_error>

#include "kernel/crypto.h"

namespace dlcimport {

namespace {

namespace fs = std::filesystem;

constexpr const char* kMeta = "ContentMeta.xbx";
constexpr uint32_t kMagic = 0x46534358;  // "XCSF"
constexpr size_t kHeader = 0x6C;         // the part the XAPI keeps: the fixed fields and two sections
constexpr size_t kChunk = 1 << 20;
constexpr int kDepth = 5;                // E\TDATA\4D530017\$C\<offering>
constexpr int kMaxDirs = 4000;           // a whole drive chosen by mistake

uint32_t Le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint16_t Le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }

bool Same(const std::string& a, const std::string& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

std::string Name(const fs::path& p) { return gameimport::Utf8(p.filename()); }

bool Hex16(const std::string& s) {
    return s.size() == 16 && std::all_of(s.begin(), s.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); });
}

std::vector<uint8_t> ReadAll(const fs::path& p, size_t limit = 64u << 20) {
    std::vector<uint8_t> out;
    std::ifstream f(p, std::ios::binary);
    if (!f) return out;
    f.seekg(0, std::ios::end);
    std::streamoff n = f.tellg();
    if (n <= 0 || uint64_t(n) > limit) return out;
    out.resize(size_t(n));
    f.seekg(0);
    f.read(reinterpret_cast<char*>(out.data()), n);
    if (!f) out.clear();
    return out;
}

// a child of dir by name in any case (the console's names and a copy's may differ; Linux minds)
fs::path Child(const fs::path& dir, const std::string& name) {
    std::error_code ec;
    fs::path exact = dir / fs::path(std::u8string(name.begin(), name.end()));
    if (fs::exists(exact, ec)) return exact;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (Same(Name(it->path()), name)) return it->path();
    return {};
}

// a path from the table of contents ('\' separated) under dir
fs::path Resolve(fs::path dir, const std::string& rel) {
    size_t at = 0;
    while (at <= rel.size()) {
        size_t end = rel.find_first_of("\\/", at);
        if (end == std::string::npos) end = rel.size();
        std::string part = rel.substr(at, end - at);
        at = end + 1;
        if (part.empty() || part == ".") continue;
        if (part == "..") return {};
        dir = Child(dir, part);
        if (dir.empty()) return {};
    }
    return dir;
}

struct Header {
    uint32_t size = 0, flags = 0, title = 0, offer_lo = 0, offer_hi = 0;
    uint32_t names_at = 0, names_len = 0, toc_at = 0, toc_len = 0;
    const uint8_t* toc_sha = nullptr;
};

bool ParseHeader(const std::vector<uint8_t>& m, Header& h) {
    if (m.size() < kHeader || Le32(&m[0x14]) != kMagic) return false;
    h.size = Le32(&m[0x18]);
    if (h.size < 0x1C || h.size > m.size()) return false;
    h.flags = Le32(&m[0x20]);
    h.title = Le32(&m[0x24]);
    h.offer_lo = Le32(&m[0x28]);
    h.offer_hi = Le32(&m[0x2C]);
    h.names_at = Le32(&m[0x34]);
    h.names_len = Le32(&m[0x38]);
    h.toc_at = Le32(&m[0x50]);
    h.toc_len = Le32(&m[0x54]);
    h.toc_sha = &m[0x58];
    return true;
}

std::string Utf8(const std::u16string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        uint32_t c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < s.size() && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00);
        if (c < 0x80) o += char(c);
        else if (c < 0x800) o += {char(0xC0 | c >> 6), char(0x80 | (c & 0x3F))};
        else if (c < 0x10000) o += {char(0xE0 | c >> 12), char(0x80 | (c >> 6 & 0x3F)), char(0x80 | (c & 0x3F))};
        else o += {char(0xF0 | c >> 18), char(0x80 | (c >> 12 & 0x3F)), char(0x80 | (c >> 6 & 0x3F)), char(0x80 | (c & 0x3F))};
    }
    return o;
}

// Name= from the names section, UTF-16 ini text: [EN] first, then [Default], then any
std::string PackageName(const std::vector<uint8_t>& m, const Header& h) {
    if (!h.names_len || uint64_t(h.names_at) + h.names_len > m.size()) return {};
    std::u16string text;
    for (uint32_t i = 0; i + 1 < h.names_len; i += 2) text += char16_t(Le16(&m[h.names_at + i]));
    std::string en, def, any, section;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find_first_of(u"\r\n", at);
        if (end == std::u16string::npos) end = text.size();
        std::string line = Utf8(text.substr(at, end - at));
        at = end + 1;
        while (!line.empty() && (line[0] == ' ' || line[0] == '\t' || uint8_t(line[0]) == 0xEF)) {
            if (uint8_t(line[0]) == 0xEF) line.erase(0, std::min<size_t>(3, line.size()));  // a byte order mark
            else line.erase(0, 1);
        }
        if (line.empty()) continue;
        if (line[0] == '[') {
            section = line.substr(1, line.find(']') - 1);
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        while (!key.empty() && key.back() == ' ') key.pop_back();
        while (!value.empty() && (value.front() == ' ' || value.front() == '"')) value.erase(0, 1);
        while (!value.empty() && (value.back() == ' ' || value.back() == '"' || value.back() == '\0')) value.pop_back();
        if (!Same(key, "Name") || value.empty()) continue;
        if (Same(section, "EN") && en.empty()) en = value;
        else if (Same(section, "Default") && def.empty()) def = value;
        else if (any.empty()) any = value;
    }
    return !en.empty() ? en : !def.empty() ? def : any;
}

struct Range {
    uint32_t start, size;
    uint16_t sig;
};
struct Entry {
    std::string name;
    uint32_t size;
    std::vector<Range> ranges;
};

// the table of contents' files (its name tree, walked whole)
bool ReadToc(const std::vector<uint8_t>& t, std::vector<Entry>& out) {
    if (t.size() < 12) return false;
    uint32_t tree = Le32(&t[8]);
    if (tree >= t.size()) return false;
    std::vector<uint32_t> todo{0};
    std::set<uint32_t> seen;
    while (!todo.empty()) {
        uint32_t off = todo.back();
        todo.pop_back();
        if (!seen.insert(off).second || seen.size() > 100000) return false;
        uint64_t n = uint64_t(tree) + off;
        if (n + 12 > t.size()) return false;
        const uint8_t* p = &t[size_t(n)];
        uint16_t left = Le16(p), right = Le16(p + 2), count = Le16(p + 4), len = Le16(p + 6);
        if (n + 12 + count * 10ull + len > t.size()) return false;
        Entry e;
        e.size = Le32(p + 8);
        for (uint16_t i = 0; i < count; i++)
            e.ranges.push_back({Le32(p + 12 + i * 8), Le32(p + 16 + i * 8), Le16(p + 12 + count * 8 + i * 2)});
        e.name.assign(reinterpret_cast<const char*>(p + 12 + count * 10), len);
        while (!e.name.empty() && e.name.back() == '\0') e.name.pop_back();
        out.push_back(std::move(e));
        if (left) todo.push_back(left);
        if (right) todo.push_back(right);
    }
    return true;
}

// a range's signature, found as the XAPI finds it (0x18DD9): the first M are variable ones, the rest 20 bytes each
const uint8_t* SigFor(const std::vector<uint8_t>& t, uint16_t idx, uint32_t& len) {
    uint32_t n = Le32(&t[0]), m = Le32(&t[4]);
    if (idx < m) {
        uint64_t e = 0xC + uint64_t(n) * 20 + uint64_t(idx) * 8;
        if (e + 8 > t.size()) return nullptr;
        len = Le32(&t[size_t(e)]);
        uint64_t at = 0xC + uint64_t(n) * 20 + Le32(&t[size_t(e) + 4]);
        return at + len <= t.size() ? &t[size_t(at)] : nullptr;
    }
    if (idx - m >= n) return nullptr;
    uint64_t at = 0xC + uint64_t(idx) * 20;
    len = 20;
    return at + 20 <= t.size() ? &t[size_t(at)] : nullptr;
}

bool Sha1(const uint8_t* data, size_t len, uint8_t out[20]) {
    alignas(8) uint8_t ctx[128];
    crypto::ShaInit(ctx);
    crypto::ShaUpdate(ctx, data, len);
    crypto::ShaFinal(ctx, out);
    return true;
}

// SHA-1 of a file's bytes [start, start + size)
bool HashRange(const fs::path& p, uint64_t start, uint64_t size, uint8_t out[20], gameimport::Progress* progress) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    f.seekg(std::streamoff(start));
    alignas(8) uint8_t ctx[128];
    crypto::ShaInit(ctx);
    std::vector<uint8_t> buf(kChunk);
    while (size) {
        if (progress && progress->cancel) return false;
        size_t n = size_t(std::min<uint64_t>(size, buf.size()));
        f.read(reinterpret_cast<char*>(buf.data()), std::streamsize(n));
        if (size_t(f.gcount()) != n) return false;
        crypto::ShaUpdate(ctx, buf.data(), n);
        size -= n;
        if (progress) progress->done += n;
    }
    crypto::ShaFinal(ctx, out);
    return true;
}

void CountFiles(const fs::path& dir, uint32_t& files, uint64_t& bytes) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec)) {
            files++;
            bytes += it->file_size(ec);
        }
}

// checks a package's files against its table of contents; problem says what is wrong
void Verify(Package& pkg, const std::vector<uint8_t>& m, const Header& h, gameimport::Progress* progress) {
    if (uint64_t(h.toc_at) + h.toc_len > m.size() || h.toc_len < 12) {
        pkg.problem = "its ContentMeta.xbx is cut short";
        return;
    }
    std::vector<uint8_t> toc(m.begin() + h.toc_at, m.begin() + h.toc_at + h.toc_len);
    uint8_t sha[20];
    Sha1(toc.data(), toc.size(), sha);
    if (std::memcmp(sha, h.toc_sha, 20) != 0) {
        pkg.problem = "its ContentMeta.xbx is damaged";
        return;
    }
    std::vector<Entry> entries;
    if (!ReadToc(toc, entries)) {
        pkg.problem = "its ContentMeta.xbx is damaged";
        return;
    }
    for (const Entry& e : entries) {
        fs::path f = Resolve(pkg.dir, e.name);
        std::error_code ec;
        if (f.empty() || !fs::is_regular_file(f, ec)) {
            pkg.problem = e.name + " is missing";
            return;
        }
        if (fs::file_size(f, ec) != e.size) {
            pkg.problem = e.name + " is damaged (its size is not the one listed)";
            return;
        }
        for (const Range& r : e.ranges) {
            uint32_t len = 0;
            const uint8_t* want = SigFor(toc, r.sig, len);
            if (!want) {
                pkg.problem = "its ContentMeta.xbx is damaged";
                return;
            }
            if (len != 20) continue;  // not a SHA-1: the XAPI's own business
            if (uint64_t(r.start) + r.size > e.size || !HashRange(f, r.start, r.size, sha, progress)) {
                pkg.problem = progress && progress->cancel ? "stopped" : e.name + " could not be read";
                return;
            }
            if (std::memcmp(sha, want, 20) != 0) {
                pkg.problem = e.name + " is damaged (it does not match its hash)";
                return;
            }
        }
    }
    pkg.ok = true;
}

// a package's own folder name: the one it came in when that is an offering ID, else the header's
// Package.ini's [PackageInfo] PackageNumber, 0 when it has none (the game reads it at 0x21F0D0)
int PackageNumber(const fs::path& dir) {
    fs::path ini = Child(dir, "Package.ini");
    if (ini.empty()) return 0;
    std::vector<uint8_t> b = ReadAll(ini);
    std::string text(b.begin(), b.end());
    for (char& c : text) c = char(std::tolower(static_cast<unsigned char>(c)));
    size_t at = text.find("packagenumber");
    if (at == std::string::npos) return 0;
    at = text.find_first_not_of(" \t", at + 13);
    if (at == std::string::npos || text[at] != '=') return 0;
    at = text.find_first_not_of(" \t", at + 1);
    int n = 0;
    while (at != std::string::npos && at < text.size() && std::isdigit(static_cast<unsigned char>(text[at])) && n < 1000)
        n = n * 10 + (text[at++] - '0');
    return n;
}

std::string FolderFor(const fs::path& dir, const Header& h) {
    std::string name = Name(dir);
    if (Hex16(name)) {
        for (char& c : name) c = char(std::toupper(static_cast<unsigned char>(c)));
        return name;
    }
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%08X%08X", h.offer_hi, h.offer_lo);
    return buf;
}

bool Write(const fs::path& p, const std::vector<uint8_t>& data) {
    fs::path tmp = p;
    tmp += ".new";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
        if (!f) return false;
    }
    std::error_code ec;
    fs::rename(tmp, p, ec);
    if (ec) fs::remove(tmp, ec);
    return !ec;
}

const uint8_t kPortKey[16] = {};  // the port's XboxHDKey (kernel export 323)
// the game regions the port reports (kernel XC_FACTORY_GAME_REGION: North America in English, Europe in French or
// German). XFindFirstContent lists a pack only when its region flags (0x30) have the console's (Rev 1 0x23D2D6, the
// filter set at 0xCB0C4), so a North American pack would vanish in French and a European one in English
constexpr uint32_t kPortRegions = 1 | 4;

// signs a package folder's ContentMeta.xbx for the port, for either region
bool SignFolder(const fs::path& dir, uint32_t title_id, std::string& error) {
    fs::path meta = Child(dir, kMeta);
    std::vector<uint8_t> m = meta.empty() ? std::vector<uint8_t>{} : ReadAll(meta);
    if (m.size() >= kHeader) {
        uint32_t regions = Le32(&m[0x30]) | kPortRegions;
        for (int i = 0; i < 4; i++) m[0x30 + i] = uint8_t(regions >> (8 * i));
    }
    if (!Sign(m, title_id, kPortKey)) {
        error = gameimport::Utf8(dir / kMeta) + " could not be read";
        return false;
    }
    if (!Write(meta, m)) {
        error = gameimport::Utf8(meta) + " could not be written";
        return false;
    }
    return true;
}

bool CopyTree(const fs::path& from, const fs::path& to, gameimport::Progress& progress, std::string& error) {
    std::error_code ec;
    fs::create_directories(to, ec);
    for (fs::recursive_directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
        fs::path rel = fs::relative(it->path(), from, ec);
        if (ec) break;
        fs::path dest = to / rel;
        if (it->is_directory(ec)) {
            fs::create_directories(dest, ec);
            continue;
        }
        if (!it->is_regular_file(ec)) continue;
        {
            std::lock_guard<std::mutex> l(progress.lock);
            progress.current = gameimport::Utf8(rel);
        }
        std::ifstream in(it->path(), std::ios::binary);
        std::ofstream out(dest, std::ios::binary | std::ios::trunc);
        if (!in || !out) {
            error = gameimport::Utf8(!in ? it->path() : dest) + " could not be " + (!in ? "read" : "written");
            return false;
        }
        std::vector<char> buf(kChunk);
        while (in) {
            if (progress.cancel) {
                error = "stopped";
                return false;
            }
            in.read(buf.data(), std::streamsize(buf.size()));
            std::streamsize n = in.gcount();
            if (n <= 0) break;
            out.write(buf.data(), n);
            progress.done += uint64_t(n);
        }
        if (!out || in.bad()) {
            error = gameimport::Utf8(dest) + " could not be written";
            return false;
        }
        progress.files_done++;
    }
    if (ec) {
        error = gameimport::Utf8(from) + " could not be read (" + ec.message() + ")";
        return false;
    }
    return true;
}

}  // namespace

bool Signature(const std::vector<uint8_t>& meta, uint32_t title_id, const uint8_t hd_key[16], uint8_t out[20]) {
    Header h;
    if (!ParseHeader(meta, h)) return false;
    uint8_t title[4] = {uint8_t(title_id), uint8_t(title_id >> 8), uint8_t(title_id >> 16), uint8_t(title_id >> 24)};
    uint8_t key[20];
    crypto::Hmac(hd_key, 16, title, 4, nullptr, 0, key);  // 0x18A8B: XcHMAC(XboxHDKey, title ID)
    crypto::Hmac(key, 20, &meta[0x14], h.size - 0x14, nullptr, 0, out);  // 0x18AAA
    return true;
}

bool Sign(std::vector<uint8_t>& meta, uint32_t title_id, const uint8_t hd_key[16]) {
    uint8_t sig[20];
    if (!Signature(meta, title_id, hd_key, sig)) return false;
    std::memcpy(meta.data(), sig, 20);
    return true;
}

Found Find(const fs::path& source, uint32_t title_id, gameimport::Progress* progress) {
    Found found;
    std::error_code ec;
    // the folders holding a ContentMeta.xbx, breadth first, not into a package or a title update
    std::vector<fs::path> dirs;
    fs::path start = source;
    if (fs::is_regular_file(start, ec) && Same(Name(start), kMeta)) start = start.parent_path();
    std::deque<std::pair<fs::path, int>> todo{{start, 0}};
    int visited = 0;
    while (!todo.empty()) {
        auto [dir, depth] = todo.front();
        todo.pop_front();
        if (++visited > kMaxDirs) {
            found.truncated = true;
            break;
        }
        if (!Child(dir, kMeta).empty()) {
            dirs.push_back(dir);
            continue;
        }
        if (depth >= kDepth) continue;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code e2;
            if (!it->is_directory(e2) || it->is_symlink(e2)) continue;
            std::string name = Name(it->path());
            if (name.empty() || name[0] == '.') continue;  // ours (.import-, .old-) and hidden ones
            if (Same(name, "$U")) {
                for (fs::directory_iterator u(it->path(), e2), uend; !e2 && u != uend; u.increment(e2)) found.updates++;
                continue;
            }
            todo.push_back({it->path(), depth + 1});
        }
        ec.clear();
    }
    // this title's, then checked
    std::vector<std::pair<Package, std::vector<uint8_t>>> mine;
    uint64_t total = 0;
    for (const fs::path& dir : dirs) {
        std::vector<uint8_t> m = ReadAll(Child(dir, kMeta));
        Header h;
        Package p;
        p.dir = dir;
        CountFiles(dir, p.files, p.bytes);
        if (!ParseHeader(m, h)) {
            p.folder = Name(dir);
            p.name = p.folder;
            p.problem = "its ContentMeta.xbx is not one an Xbox wrote";
            mine.push_back({std::move(p), {}});
            continue;
        }
        if (h.title != title_id) {
            found.other_titles++;
            continue;
        }
        // a title update under another name than $U (the "u" folder of a community installer's content folder): no
        // offering ID, or an executable of its own
        if ((h.offer_lo == 0 && h.offer_hi == 0) || !Child(dir, "default.xbe").empty()) {
            found.updates++;
            continue;
        }
        p.number = PackageNumber(dir);
        p.folder = FolderFor(dir, h);
        p.name = PackageName(m, h);
        if (p.name.empty()) p.name = p.folder;
        if (!(h.flags & 1)) p.problem = "it is not marked as finished downloading";
        total += p.bytes;
        mine.push_back({std::move(p), std::move(m)});
    }
    if (progress) {
        progress->done = 0;
        progress->total = total;
    }
    for (auto& [p, m] : mine) {
        if (progress && progress->cancel) break;
        if (p.problem.empty()) {
            Header h;
            ParseHeader(m, h);
            if (progress) {
                std::lock_guard<std::mutex> l(progress->lock);
                progress->current = p.name;
            }
            Verify(p, m, h, progress);
        }
        // one per offering ID, a good copy before a damaged one
        auto same = std::find_if(found.packages.begin(), found.packages.end(),
                                 [&](const Package& q) { return q.folder == p.folder; });
        if (same == found.packages.end()) found.packages.push_back(std::move(p));
        else if (!same->ok && p.ok) *same = std::move(p);
    }
    std::sort(found.packages.begin(), found.packages.end(),
              [](const Package& a, const Package& b) { return a.folder < b.folder; });
    // one copy of each pack: the North American and European offerings of a pack (the same PackageNumber) are the
    // same maps and 'Mechs to the game, which lists them once (it reads both); the first good one by offering ID,
    // the North American one when both are there, is kept and the others left out
    std::vector<Package> kept;
    for (Package& p : found.packages) {
        bool copy = p.ok && p.number > 0 && std::any_of(kept.begin(), kept.end(), [&](const Package& q) {
                        return q.ok && q.number == p.number;
                    });
        if (copy) found.copies++;
        else kept.push_back(std::move(p));
    }
    found.packages = std::move(kept);
    return found;
}

bool Import(const std::vector<Package>& packages, const fs::path& content, uint32_t title_id,
            gameimport::Progress& progress, std::string& error) {
    std::error_code ec;
    fs::create_directories(content, ec);
    if (!fs::is_directory(content, ec)) {
        error = gameimport::Utf8(content) + " could not be made";
        return false;
    }
    uint64_t total = 0;
    uint32_t files = 0;
    for (const Package& p : packages)
        if (p.ok) {
            total += p.bytes;
            files += p.files;
        }
    progress.done = 0;
    progress.total = total;
    progress.files_done = 0;
    progress.files_total = files;
    for (const Package& p : packages) {
        if (!p.ok) continue;
        fs::path dest = content / p.folder;
        if (fs::exists(dest, ec) && fs::equivalent(p.dir, dest, ec)) {  // already in place: signed again
            if (!SignFolder(dest, title_id, error)) return false;
            progress.done += p.bytes;
            continue;
        }
        fs::path tmp = content / (".import-" + p.folder), old = content / (".old-" + p.folder);
        fs::remove_all(tmp, ec);
        if (!CopyTree(p.dir, tmp, progress, error) || !SignFolder(tmp, title_id, error)) {
            fs::remove_all(tmp, ec);
            return false;
        }
        fs::remove_all(old, ec);
        if (fs::exists(dest, ec)) {
            fs::rename(dest, old, ec);
            if (ec) {
                error = gameimport::Utf8(dest) + " could not be replaced (" + ec.message() + ")";
                fs::remove_all(tmp, ec);
                return false;
            }
        }
        fs::rename(tmp, dest, ec);
        if (ec) {
            error = gameimport::Utf8(dest) + " could not be written (" + ec.message() + ")";
            std::error_code e2;
            if (fs::exists(old, e2)) fs::rename(old, dest, e2);
            fs::remove_all(tmp, e2);
            return false;
        }
        fs::remove_all(old, ec);
    }
    return true;
}

std::vector<Package> Installed(const fs::path& content, uint32_t title_id) {
    std::vector<Package> out;
    std::error_code ec;
    for (fs::directory_iterator it(content, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (!it->is_directory(e2) || !Hex16(Name(it->path()))) continue;
        Package p;
        p.dir = it->path();
        p.folder = Name(it->path());
        std::vector<uint8_t> m = ReadAll(Child(it->path(), kMeta));
        Header h;
        if (!ParseHeader(m, h) || h.title != title_id) continue;
        p.name = PackageName(m, h);
        if (p.name.empty()) p.name = p.folder;
        CountFiles(p.dir, p.files, p.bytes);
        uint8_t sig[20];
        p.ok = Signature(m, title_id, kPortKey, sig) && std::memcmp(sig, m.data(), 20) == 0;
        if (!p.ok) p.problem = "not signed for this port: import it again";
        out.push_back(std::move(p));
    }
    std::sort(out.begin(), out.end(), [](const Package& a, const Package& b) { return a.folder < b.folder; });
    return out;
}

std::string Summary(const std::vector<Package>& packages) {
    std::string s = std::to_string(packages.size()) + (packages.size() == 1 ? " pack" : " packs");
    for (size_t i = 0; i < packages.size() && i < 3; i++) s += (i ? ", " : ": ") + packages[i].name;
    if (packages.size() > 3) s += " and " + std::to_string(packages.size() - 3) + " more";
    return s;
}

}  // namespace dlcimport
