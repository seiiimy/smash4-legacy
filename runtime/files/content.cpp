// SPDX-License-Identifier: GPL-3.0-or-later
#include "content.h"
#include "extracted.h"
#include "outfits.h"
#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <string_view>
extern "C" size_t ZSTD_decompress(void* dst, size_t room, const void* src, size_t size);

namespace content {
constexpr uint32_t BLOCK = 65536;
#ifndef S4_BLOCKS_KEPT
#define S4_BLOCKS_KEPT 256                           // unpacked blocks held, 16 MB. The tests use few, so they get replaced
#endif
constexpr size_t KEEP = S4_BLOCKS_KEPT;
struct Cached { uint64_t block = ~0ull, used = 0; std::vector<uint8_t> data; };
static FILE* file;
static uint64_t file_size, data_at, clock_, title_;
static std::vector<uint8_t> records, names, tree;
static std::vector<Node> nodes;
static extracted::Paths loose;
static outfits::Frozen frozen;
static std::vector<Cached> cache;
static std::map<uint64_t, size_t> where;
static AddonIndex addon_index;
const AddonIndex& addons() { return addon_index; }

static uint32_t b16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t b32(const uint8_t* p) { return b16(p) << 16 | b16(p + 2); }
static uint64_t b64(const uint8_t* p) { return (uint64_t)b32(p) << 32 | b32(p + 4); }
static bool get(uint64_t at, void* to, size_t n) {
  if (at > file_size || n > file_size - at) return false;
#ifdef _WIN32
  if (_fseeki64(file, (long long)at, SEEK_SET)) return false;
#else
  if (fseeko(file, (off_t)at, SEEK_SET)) return false;
#endif
  return !n || std::fread(to, 1, n, file) == n;
}

static const std::vector<uint8_t>* block(uint64_t b) {
  if (const auto i = where.find(b); i != where.end()) { cache[i->second].used = ++clock_; return &cache[i->second].data; }
  if (b / 16 * 40 + 40 > records.size()) return nullptr;
  const uint8_t* r = records.data() + b / 16 * 40;   // one place for 16 blocks, then the size of each, less one
  uint64_t at = b64(r);
  for (uint32_t i = 0; i < b % 16; ++i) at += b16(r + 8 + i * 2) + 1;
  const uint32_t n = b16(r + 8 + b % 16 * 2) + 1;
  std::vector<uint8_t> packed(n);
  if (!get(data_at + at, packed.data(), n)) return nullptr;
  if (n < BLOCK) {                                   // a full block was stored as it is
    std::vector<uint8_t> out(BLOCK);
    if (ZSTD_decompress(out.data(), BLOCK, packed.data(), n) != BLOCK) return nullptr;
    packed.swap(out);
  }
  size_t slot = cache.size();
  if (slot < KEEP) cache.emplace_back();
  else {
    slot = 0;
    for (size_t i = 1; i < cache.size(); ++i) if (cache[i].used < cache[slot].used) slot = i;
    where.erase(cache[slot].block);
  }
  cache[slot].block = b; cache[slot].used = ++clock_; cache[slot].data.swap(packed);
  where[b] = slot;
  return &cache[slot].data;
}
bool read(int i, uint64_t pos, void* to, uint32_t bytes) {
  if ((size_t)i >= nodes.size() || (!to && bytes)) return false;
  const Node& n = nodes[(size_t)i];
  if (n.dir || pos > n.size || bytes > n.size - pos) return false;
  if (!frozen.empty()) {
    const auto it = frozen.find((size_t)i);
    if (it != frozen.end()) {
      if (bytes) std::memcpy(to, it->second.data() + pos, bytes);
      return true;
    }
  }
  if (!loose.empty()) return extracted::read(loose[(size_t)i], n.size, pos, to, bytes);
  auto* out = static_cast<uint8_t*>(to);
  for (uint64_t at = n.offset + pos; bytes;) {
    const auto* b = block(at / BLOCK);
    if (!b) return false;
    const uint32_t from = (uint32_t)(at % BLOCK), k = std::min(bytes, BLOCK - from);
    std::memcpy(out, b->data() + from, k);
    out += k; at += k; bytes -= k;
  }
  return true;
}

static std::string lower(std::string s) { for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c + 32); return s; }
bool same_name(const std::string& a, const std::string& b) { return lower(a) == lower(b); }

// ---- the archive's own tree ----
struct Raw { bool file; std::string name; uint64_t a, b; };   // file: place and size. Folder: first entry and count
static bool raw(uint32_t i, Raw& r) {
  if ((uint64_t)i * 16 + 16 > tree.size()) return false;
  const uint8_t* p = tree.data() + (size_t)i * 16;
  const uint32_t w = b32(p), at = w & 0x7FFFFFFF;
  r.file = w >> 31;
  r.a = b32(p + 4); r.b = b32(p + 8);
  if (r.file) { r.a |= (uint64_t)b16(p + 14) << 32; r.b |= (uint64_t)b16(p + 12) << 32; }
  r.name.clear();
  if (at == 0x7FFFFFFF) return true;
  if (at >= names.size()) return false;
  size_t s = at, n = names[s++];
  if (n & 0x80) { if (s >= names.size()) return false; n = (n & 0x7F) | (size_t)names[s++] << 7; }
  if (n > names.size() - s) return false;
  r.name.assign(reinterpret_cast<const char*>(names.data()) + s, n);
  return true;
}
static bool entries(const Raw& folder, std::vector<Raw>& out) {
  out.clear();
  if (folder.b > tree.size() / 16) return false;
  for (uint64_t k = 0; k < folder.b; ++k) { Raw r; if (!raw((uint32_t)(folder.a + k), r)) return false; out.push_back(r); }
  return true;
}

// Inspect the separate add-on tree without ever merging it into the title.
// Build locally so one unreadable or ambiguous entry discards the entire index.
static bool add_marker(AddonIndex& index, const std::string& name) {
  if (name.size() != 4) return false;
  uint16_t id = 0;
  const auto end = name.data() + name.size();
  const auto parsed = std::from_chars(name.data(), end, id, 16);
  return parsed.ec == std::errc{} && parsed.ptr == end && index.markers.insert(id).second;
}

static AddonIndex archive_addons(const std::vector<Raw>& top) {
  unsigned bases = 0, updates = 0;
  const Raw* addon = nullptr;
  for (const auto& item : top) {
    if (item.file) continue;
    const auto name = lower(item.name);
    if (name.starts_with("00050000")) {
      if (name != "0005000010144f00_v16" && name != "0005000010144f00_v0") return {};
      ++bases;
    } else if (name.starts_with("0005000e")) {
      if (name != "0005000e10144f00_v304") return {};
      ++updates;
    } else if (name.starts_with("0005000c")) {
      if (addon || name != "0005000c10144f00_v96") return {};
      addon = &item;
    }
  }
  if (bases != 1 || updates != 1) return {};
  AddonIndex index;
  if (addon) {
    // Bound each folder before following child indices. Read one record at
    // a time so a damaged optional tree cannot allocate a huge child list.
    const auto bounded = [](const Raw& folder) {
      return !folder.file && folder.b && folder.a + folder.b <= tree.size() / 16;
    };
    if (!bounded(*addon)) return {};
    bool found = false;
    for (uint32_t i = 0; i < addon->b; ++i) {
      Raw dir;
      if (!raw(uint32_t(addon->a + i), dir)) return {};
      if (!same_name(dir.name, "content")) continue;
      if (found || !bounded(dir) || dir.b > 65536) return {};
      found = true;
      for (uint32_t j = 0; j < dir.b; ++j) {
        Raw folder, marker;
        if (!raw(uint32_t(dir.a + j), folder) || !bounded(folder) || folder.b != 1 ||
            !add_marker(index, folder.name) || !raw(uint32_t(folder.a), marker)) return {};
        if (!marker.file || !same_name(marker.name, "dummy_content.txt") || !marker.b || marker.b > 4096) return {};
        // block() reads and decompresses the whole block, including both
        // blocks of a marker that crosses an archive boundary.
        for (auto b = marker.a / BLOCK; b <= (marker.a + marker.b - 1) / BLOCK; ++b)
          if (!block(b)) return {};
      }
    }
    if (!found) return {};
  }
  index.valid = true;
  return index;
}

// Extracted folder names are arbitrary. Use the same app.xml identity
// as the mount, with a single four-digit hexadecimal title version.
static int extracted_version(const std::filesystem::path& root) {
  const auto path = root / "code" / "app.xml";
  std::error_code e;
  const auto size = std::filesystem::file_size(path, e);
  if (e || !size || size > 65536) return -1;
  std::string xml(size_t(size), '\0');
  if (!extracted::read(path, size, 0, xml.data(), uint32_t(size))) return -1;
  const auto tag = xml.find("<title_version");
  if (tag == xml.npos || xml.find_first_of(" \t\r\n>", tag + 14) != tag + 14 ||
      xml.find("<title_version", tag + 14) != xml.npos) return -1;
  const auto start = xml.find('>', tag);
  if (start == xml.npos || start + 5 > size ||
      !std::string_view(xml).substr(start + 5).starts_with("</title_version>")) return -1;
  const char* first = xml.data() + start + 1;
  uint16_t version = 0;
  const auto r = std::from_chars(first, first + 4, version, 16);
  return r.ec == std::errc{} && r.ptr == first + 4 ? version : -1;
}

static AddonIndex extracted_addons(const std::filesystem::path& input) {
  namespace fs = std::filesystem;
  std::error_code e;
  const auto root = fs::absolute(input, e);
  if (e || extracted::title_id(root)) return {};
  unsigned bases = 0, updates = 0;
  fs::path addon;
  for (fs::directory_iterator it(root, e), end; !e && it != end; it.increment(e)) {
    const auto& p = it->path();
    if (!extracted::plain(p, true)) continue;
    const auto id = extracted::title_id(p);
    if (id >> 32 == 0x00050000) {
      const auto version = extracted_version(p);
      if (id != outfits::us || (version != 0 && version != 16)) return {};
      ++bases;
    } else if (id >> 32 == 0x0005000e) {
      if (id != 0x0005000e10144f00ull || extracted_version(p) != 304) return {};
      ++updates;
    } else if (id >> 32 == 0x0005000c) {
      if (!addon.empty() || id != 0x0005000c10144f00ull || extracted_version(p) != 96) return {};
      addon = p;
    }
  }
  if (e || bases != 1 || updates != 1) return {};
  AddonIndex index;
  if (!addon.empty()) {
    fs::path content;
    for (fs::directory_iterator it(addon, e), end; !e && it != end; it.increment(e)) {
      if (!same_name(extracted::filename(it->path()), "content")) continue;
      if (!content.empty() || !extracted::plain(it->path(), true)) return {};
      content = it->path();
    }
    if (e || content.empty()) return {};
    for (fs::directory_iterator it(content, e), end; !e && it != end; it.increment(e)) {
      const auto& folder = it->path();
      if (!extracted::plain(folder, true) || !add_marker(index, extracted::filename(folder))) return {};
      fs::directory_iterator marker(folder, e);
      if (e || marker == end || !same_name(extracted::filename(marker->path()), "dummy_content.txt") ||
          !extracted::plain(marker->path(), false)) return {};
      const auto size = fs::file_size(marker->path(), e);
      uint8_t bytes[4096];
      if (e || !size || size > sizeof bytes || !extracted::read(marker->path(), size, 0, bytes, uint32_t(size))) return {};
      marker.increment(e);
      if (e || marker != end) return {};
    }
    if (e || index.markers.empty()) return {};
  }
  index.valid = true;
  return index;
}

// Folders of the same name are joined, the first of them winning. Entries end up next to each other.
static bool join(const std::vector<Raw>& from) {
  std::vector<std::vector<Raw>> sources{from};
  nodes.push_back({"", true, 0, 0, 0, 0});
  for (size_t i = 0; i < nodes.size(); ++i) {
    if (nodes[i].dir) {
      std::map<std::string, std::vector<Raw>> here;
      for (const Raw& s : sources[i]) {
        std::vector<Raw> list;
        if (!entries(s, list)) return false;
        for (Raw& r : list) { auto& v = here[lower(r.name)]; if (v.empty() || (!v[0].file && !r.file)) v.push_back(r); }
      }
      nodes[i].first = (uint32_t)nodes.size(); nodes[i].count = (uint32_t)here.size();
      if (nodes.size() + here.size() > tree.size() / 16 + 1) return false;       // folders inside themselves
      for (auto& [key, v] : here) {
        if (v[0].file) nodes.push_back({v[0].name, false, 0, 0, v[0].a, v[0].b}); else nodes.push_back({v[0].name, true, 0, 0, 0, 0});
        sources.push_back(v[0].file ? std::vector<Raw>{} : v);
      }
    }
    std::vector<Raw>().swap(sources[i]);
  }
  return true;
}

void close() {
  if (file) std::fclose(file);
  file = nullptr; title_ = 0; clock_ = 0;
  nodes.clear(); cache.clear(); where.clear(); records.clear();
  frozen.clear(); loose.clear(); names.clear(); tree.clear();
  addon_index = {};
}
bool open(const char* path, std::string& problem, bool probe_update_only, const char* partial_archives,
          const char* legacy_outfits) {
  close();
  problem.clear();
  if (legacy_outfits && (probe_update_only || partial_archives || !path || !*legacy_outfits)) {
    problem = "Legacy outfits require a complete game";
    return false;
  }
  if (!path || !*path) { problem = "cannot open the .wua"; return false; }
  auto finish = [&]() {
    if (!legacy_outfits) return true;
    if (title_ == outfits::us && outfits::merge(legacy_outfits, nodes, loose, frozen)) return true;
    problem = "invalid Legacy outfit pack or incompatible title";
    close();
    return false;
  };
  if (partial_archives && !probe_update_only) { problem = "archive probes require an extracted update"; return false; }
  const std::filesystem::path p{std::u8string(reinterpret_cast<const char8_t*>(path))};
  std::error_code ec;
  if (std::filesystem::is_directory(p, ec)) {
    if (extracted::mount(p, probe_update_only, partial_archives, title_, nodes, loose, problem, legacy_outfits != nullptr)) {
      if (!probe_update_only && title_ == outfits::us) addon_index = extracted_addons(p);
      return finish();
    }
    close();
    return false;
  }
  if (probe_update_only) { problem = "a partial boot probe needs an extracted update directory"; return false; }
#ifdef _WIN32
  file = _wfopen(p.c_str(), L"rb");
#else
  file = std::fopen(p.c_str(), "rb");
#endif
  if (!file) { problem = "cannot open the .wua"; return false; }
  std::error_code e;
  file_size = std::filesystem::file_size(p, e);
  uint8_t end[144];
  auto bad = [&](const char* why) { problem = why; close(); return false; };
  if (e || file_size < 144 || !get(file_size - 144, end, 144) || b32(end + 140) != 0x169F52D6 || b32(end + 136) != 0x61BF3A01 || b64(end + 128) != file_size)
    return bad("not a complete .wua");
  auto part = [&](int k, std::vector<uint8_t>& to) {
    const uint64_t at = b64(end + k * 16), n = b64(end + k * 16 + 8);
    if (at > file_size || n > file_size - at || n > 0x40000000) return false;
    to.resize((size_t)n);
    return get(at, to.data(), (size_t)n);
  };
  data_at = b64(end);
  if (!part(1, records) || !part(2, names) || !part(3, tree)) return bad("the .wua is damaged");
  Raw root; std::vector<Raw> top;
  if (!raw(0, root) || root.file || !entries(root, top)) return bad("the .wua is damaged");
  // Cemu names the folders inside <title id>_v<version>: 00050000... is the game, 0005000E... its update
  Raw game{}, update{}; long game_version = -1, update_version = -1; uint64_t game_id = 0, update_id = 0;
  bool has_addon = false;
  for (const Raw& r : top) {
    if (r.file || r.name.size() < 19 || r.name[16] != '_' || (r.name[17] | 32) != 'v') continue;
    const uint64_t id = std::strtoull(r.name.substr(0, 16).c_str(), nullptr, 16); const long v = std::strtol(r.name.c_str() + 18, nullptr, 10);
    if (id >> 32 == 0x0005000C && r.name.find_first_not_of("0123456789abcdefABCDEF") == 16 &&
        r.name.find_first_not_of("0123456789", 18) == std::string::npos) has_addon = true;
    if (id >> 32 == 0x00050000 && v > game_version) { game = r; game_version = v; game_id = id; }
    if (id >> 32 == 0x0005000E && v > update_version) { update = r; update_version = v; update_id = id; }
  }
  std::vector<Raw> from;
  if (update_version >= 0 && game_version < 0) return bad("the .wua has the update but not the game");
  // A nested add-on without its base is not a flat game archive.
  if (has_addon && game_version < 0) return bad("the .wua has add-on content but no base game");
  if (update_version >= 0 && (uint32_t)update_id != (uint32_t)game_id) return bad("the update in the .wua is for another game");
  if (legacy_outfits && (game_id != outfits::us || update_version != 304 ||
      lower(update.name) != "0005000e10144f00_v304" ||
      (lower(game.name) != "0005000010144f00_v16" && lower(game.name) != "0005000010144f00_v0")))
    return bad("Legacy outfits require the US base game and update v304");
  if (update_version >= 0) from.push_back(update);
  if (game_version >= 0) from.push_back(game); else from.push_back(root);
  title_ = game_id;
  if (!join(from)) return bad("the .wua is damaged");
  for (const Node& n : nodes) if (!n.dir && n.size > 0xFFFFFFFFull) return bad("a file in the .wua is too large");
  if (title_ == outfits::us) addon_index = archive_addons(top);
  std::vector<uint8_t>().swap(names); std::vector<uint8_t>().swap(tree);
  return finish();
}
int find(int folder, const std::string& name) {
  if (folder < 0 || (size_t)folder >= nodes.size() || !nodes[(size_t)folder].dir) return -1;
  const std::string key = lower(name);
  uint32_t lo = nodes[(size_t)folder].first, hi = lo + nodes[(size_t)folder].count;
  while (lo < hi) { const uint32_t mid = (lo + hi) / 2; if (lower(nodes[mid].name) < key) lo = mid + 1; else hi = mid; }
  return lo < nodes[(size_t)folder].first + nodes[(size_t)folder].count && lower(nodes[lo].name) == key ? (int)lo : -1;
}
const Node& node(int i) { return nodes[(size_t)i]; }
int count() { return (int)nodes.size(); }
uint64_t title() { return title_; }
}  // namespace content
