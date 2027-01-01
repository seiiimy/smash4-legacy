// Reads every file of every title in a .wua, once, and says as JSON what is there and what could not be read.
//     content_inventory game.wua [folder for the programs]
//     content_inventory --check-addons game.wua  (US v304, counts only)
// Names of the game's files are in the output: keep it private. SPDX-License-Identifier: GPL-3.0-or-later
#include "../runtime/files/content.cpp"
#include <fstream>
#ifdef _WIN32
#include <shellapi.h>
#endif

namespace content {
static std::string quoted(const std::string& s) {
  std::string out = "\"";
  for (const char c : s) {
    if (c == '"' || c == '\\') out += '\\';
    if ((unsigned char)c < 32) { char t[8]; std::snprintf(t, sizeof t, "\\u%04x", c); out += t; } else out += c;
  }
  return out + '"';
}
// open() lets go of the names and the tree when it has joined the titles. Here each title counts for itself.
static bool part_again() {
  uint8_t end[144];
  if (!get(file_size - 144, end, 144)) return false;
  auto part = [&](int k, std::vector<uint8_t>& to) { to.resize((size_t)b64(end + k * 16 + 8)); return get(b64(end + k * 16), to.data(), to.size()); };
  return part(2, names) && part(3, tree);
}
struct Item { std::string path; uint64_t at, size; };
struct Sum { uint64_t files = 0, bytes = 0; };
static bool walk(const Raw& folder, const std::string& path, std::vector<Item>& files, uint64_t& folders, int depth) {
  std::vector<Raw> list;
  if (depth > 32 || files.size() > tree.size() / 16 || !entries(folder, list)) return false;
  for (const Raw& r : list) {
    const std::string name = path.empty() ? r.name : path + "/" + r.name;
    if (r.file) files.push_back({name, r.a, r.b});
    else if (++folders > tree.size() / 16 || !walk(r, name, files, folders, depth + 1)) return false;
  }
  return true;
}
// All of it, in pieces. to: where the start of it goes, for small files
static bool whole(const Item& f, std::string* to, std::ofstream* copy) {
  for (uint64_t at = f.at, left = f.size; left;) {
    const auto* b = block(at / BLOCK);
    if (!b) return false;
    const uint32_t from = (uint32_t)(at % BLOCK), n = (uint32_t)std::min<uint64_t>(left, BLOCK - from);
    if (to && to->size() < 1 << 20) to->append(reinterpret_cast<const char*>(b->data()) + from, n);
    if (copy) copy->write(reinterpret_cast<const char*>(b->data()) + from, n);
    at += n; left -= n;
  }
  return true;
}
static std::string field(const std::string& xml, const char* name) {
  const auto start = xml.find(std::string("<") + name), open = start == std::string::npos ? start : xml.find('>', start);
  const auto end = open == std::string::npos ? open : xml.find("</", open);
  return end == std::string::npos || end - open > 65 ? "" : xml.substr(open + 1, end - open - 1);
}
// The base game keeps its table of files inside the archives, under the name "resource" in the index `ls`. Only the update has
// it as a file. An index row: crc32 of the name, started
// from zero, then place, size and which archive, little endian. A table starts with "RF".
static bool resource_in_archives(const std::vector<Item>& files) {
  auto find = [&](const std::string& name) { return std::find_if(files.begin(), files.end(), [&](const Item& f) { return lower(f.path) == name; }); };
  const auto ls = find("content/ls");
  std::string index;
  if (ls == files.end() || ls->size > 1 << 20 || !whole(*ls, &index, nullptr) || index.size() < 8 || index.compare(0, 4, std::string("of\x02\0", 4))) return false;
  auto word = [&](size_t at) { uint32_t v = 0; for (int i = 3; i >= 0; --i) v = v << 8 | (uint8_t)index[at + i]; return v; };
  if (index.size() != 8 + 16ull * word(4)) return false;
  uint32_t crc = 0;
  for (const char c : std::string("resource")) { crc ^= (uint8_t)c; for (int i = 0; i < 8; ++i) crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320u : 0); }
  for (size_t at = 8; at < index.size(); at += 16) if (word(at) == ~crc) {
    const auto dt = find("content/dt0" + std::to_string(word(at + 12) & 0xFFFF));
    const uint64_t from = word(at + 4), n = word(at + 8);
    std::string table;
    return dt != files.end() && n > 0x80 && from + n <= dt->size && whole({"", dt->at + from, n}, &table, nullptr) && !table.compare(0, 2, "RF");
  }
  return false;
}
// Inspect the separate US add-on tree without adding it to the game
// namespace. A marker is a readable file, never a purchase record.
static int check_addons(const std::string& archive) {
  std::string problem;
  if (!open(archive.c_str(), problem) || !file || !addons().valid) return 1;
  const auto& markers = addons().markers;
  std::printf(R"({"addon_present":%s,"readable_markers":%zu,"runtime_verified":false})" "\n",
              markers.empty() ? "false" : "true", markers.size());
  return 0;
}
static int inventory(const std::string& archive, const std::string& programs) {
  std::string problem;
  if (!open(archive.c_str(), problem)) { std::fprintf(stderr, "%s\n", problem.c_str()); return 1; }
  if (!part_again()) { std::fputs("the .wua is damaged\n", stderr); return 1; }
  Raw root; std::vector<Raw> top;
  if (!raw(0, root) || !entries(root, top)) return 1;
  std::string out = "{\"titles\": [";
  bool first = true, bad = false;
  for (const Raw& t : top) {
    if (t.file) continue;
    std::vector<Item> files; uint64_t folders = 0, bytes = 0;
    const bool complete = walk(t, "", files, folders, 0);
    std::sort(files.begin(), files.end(), [](const Item& a, const Item& b) { return a.at < b.at; });
    std::map<std::string, Sum> parts, packs, second;
    std::string app, meta, lost; uint64_t unreadable = 0;
    for (const Item& f : files) {
      const std::string name = lower(f.path);
      std::string* text = name == "code/app.xml" ? &app : name == "meta/meta.xml" ? &meta : nullptr;
      std::ofstream copy;
      const bool program = !programs.empty() && name == "code/cross_f.rpx";
      if (program) copy.open(std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(programs.c_str()))) / (lower(t.name) + ".rpx"), std::ios::binary);
      if (!whole(f, text, program ? &copy : nullptr) || (program && !copy)) {
        if (++unreadable <= 20) lost += (lost.empty() ? "" : ", ") + quoted(f.path);
      }
      bytes += f.size;
      const auto a = name.find('/'), b = a == std::string::npos ? a : name.find('/', a + 1);
      auto& p = parts[a == std::string::npos ? "" : name.substr(0, a)]; ++p.files; p.bytes += f.size;
      if (a != std::string::npos) {
        auto& q = second[b == std::string::npos ? name : name.substr(0, b) + "/"]; ++q.files; q.bytes += f.size;
      }
    }
    auto sums = [](const std::map<std::string, Sum>& m) {
      std::string s = "{";
      for (const auto& [k, v] : m) s += (s.size() > 1 ? ", " : "") + quoted(k) + ": [" + std::to_string(v.files) + ", " + std::to_string(v.bytes) + "]";
      return s + "}";
    };
    bad |= unreadable || !complete;
    out += std::string(first ? "\n" : ",\n") + "{\"folder\": " + quoted(t.name) + ", \"title_id\": " + quoted(field(app, "title_id")) + ", \"title_version\": " + quoted(field(app, "title_version")) +
           ", \"region\": " + quoted(field(meta, "region")) + ", \"whole_tree\": " + (complete ? "true" : "false") + ", \"folders\": " + std::to_string(folders) + ", \"files\": " + std::to_string(files.size()) +
           ", \"bytes\": " + std::to_string(bytes) + ", \"unreadable\": " + std::to_string(unreadable) + ", \"first_unreadable\": [" + lost + "], \"resource_in_archives\": " + (resource_in_archives(files) ? "true" : "false") + ", \"parts\": " + sums(parts) + ", \"entries\": " + sums(second) + "}";
    first = false;
  }
  std::printf("%s]}\n", out.c_str());
  return bad;
}
}  // namespace content

int main(int argc, char** argv) {
  if (argc != 2 && argc != 3) { std::fputs("content_inventory game.wua [folder for the programs]\n", stderr); return 2; }
  std::vector<std::string> args(argv + 1, argv + argc);
#ifdef _WIN32
  int n = 0;
  if (wchar_t** w = CommandLineToArgvW(GetCommandLineW(), &n)) {     // names with accents
    for (int i = 1; i < n && i <= (int)args.size(); ++i) {
      auto& a = args[(size_t)i - 1];
      a.assign((size_t)WideCharToMultiByte(CP_UTF8, 0, w[i], -1, nullptr, 0, nullptr, nullptr), 0);
      WideCharToMultiByte(CP_UTF8, 0, w[i], -1, a.data(), (int)a.size(), nullptr, nullptr);
      a.pop_back();
    }
    LocalFree(w);
  }
#endif
  if (args[0] == "--check-addons") {
    if (args.size() != 2) return 2;
    const int status = content::check_addons(args[1]);
    if (status) std::fputs("Expected US base, update v304 and optional separate readable v96 markers in a WUA.\n", stderr);
    return status;
  }
  return content::inventory(args[0], args.size() > 1 ? args[1] : "");
}
