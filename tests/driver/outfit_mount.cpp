// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic mount contract. Run from tests/test_outfit_mount.py in a fresh temporary directory.
#include "../../runtime/files/content.h"
#include "../../runtime/os/os.h"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace {
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return false; } } while (false)

int lookup(const std::string& relative) {
    int id = 0;
    for (size_t start = 0;;) {
        const auto end = relative.find('/', start);
        id = content::find(id, relative.substr(start, end - start));
        if (id < 0 || end == relative.npos) return id;
        start = end + 1;
    }
}

bool equals(const std::string& path, const std::string& expected) {
    const auto id = lookup(path);
    CHECK(id > 0 && !content::node(id).dir && content::node(id).size == expected.size());
    std::string data(expected.size(), 0);
    CHECK(content::read(id, 0, data.data(), uint32_t(data.size())) && data == expected);
    CHECK(content::read(id, expected.size(), nullptr, 0));
    CHECK(!content::read(id, expected.size(), data.data(), 1));
    CHECK(!content::read(id, UINT64_MAX, data.data(), 1));
    if (data.size() > 65536) {
        CHECK(content::read(id, 65534, data.data(), 3));
        CHECK(data.substr(0, 3) == expected.substr(65534, 3));
    }
    return true;
}

bool addon_route(const char* game, const std::string& expected) {
    std::string problem;
    CHECK(content::open(game, problem));
    CHECK(equals("code/cross_f.rpx", "update program"));
    CHECK(lookup("content/0010/dummy_content.txt") < 0);
    CHECK(lookup("content/001a/dummy_content.txt") < 0);
    CHECK(content::addons().valid == (expected != "invalid"));
    if (expected == "both") {
        const std::set<uint16_t> ids{16, 26};
        CHECK(content::addons().markers == ids);
    } else {
        CHECK(content::addons().markers.empty());
    }
    CHECK(!content::open(game, problem, true));
    CHECK(!content::addons().valid && content::addons().markers.empty());
    CHECK(content::open(game, problem));
    CHECK(content::addons().valid == (expected != "invalid"));
    content::close();
    CHECK(!content::addons().valid && content::addons().markers.empty());
    return true;
}

// Exercise the ordinary title path without an outfit pack (which has its own stricter checks).
bool stock_route(const char* game, const std::string& expected) {
    std::string problem;
    if (expected == "missing") {
        CHECK(!content::open(game, problem));
        CHECK(!problem.empty() && !content::count() && !content::title());
        return true;
    }
    CHECK(content::open(game, problem));
    CHECK(content::title() == (expected == "flat" ? 0 : 0x0005000010144f00ull));
    CHECK(equals("code/cross_f.rpx", expected));
    CHECK(lookup("content/0010/dummy_content.txt") < 0);
    CHECK(lookup("0005000C10144F00_v96") < 0);
    content::close();
    CHECK(!content::count() && !content::title());
    return true;
}

bool mounted(bool legacy) {
    CHECK(content::title() == 0x0005000010144f00ull);
    int children = 0;
    for (int id = 0; id < content::count(); ++id) {
        const auto& n = content::node(id);
        if (!n.dir) continue;
        CHECK(n.first + n.count <= uint32_t(content::count()));
        for (uint32_t j = 0; j < n.count; ++j) {
            const int child = int(n.first + j);
            CHECK(child == ++children);
            CHECK(content::find(id, content::node(child).name) == child);
        }
    }
    CHECK(children == content::count() - 1);
    CHECK(equals("content/base-only.bin", std::string(65535, 'A') + "BC"));
    CHECK(equals("CONTENT/patch/update.bin", "updated"));
    CHECK(equals("code/cross_f.rpx", "update program"));
    const std::string model = "content/patch/data/FIGHTER/Fox/model/body/";
    CHECK(equals(model + "C08/model.NUD", legacy ? "fox-08-nud" : "stock"));
    CHECK((lookup(model + "c09/model.nut") > 0) == legacy);
    if (!legacy) return equals("content/patch/resource", "stock index");
    CHECK(equals(model + "c09/model.nut", "fox-09-nut"));
    CHECK(equals("content/patch/data/fighter/fox/model/body/c09/model.vbn", std::string(65535, 'P') + "QR"));
    for (auto suffix : {"", "(us_en)", "(us_fr)", "(us_sp)"}) {
        const int table = lookup(std::string("content/patch/data") + suffix + "/param/ui/ui_character_db.bin");
        CHECK(table > 0 && content::node(table).size > 0);
        const int index = lookup(std::string("content/patch/resource") + suffix);
        char tag[2];
        CHECK(index > 0 && content::read(index, 0, tag, 2) && tag[0] == 'R' && tag[1] == 'F');
    }
    return true;
}

bool check_packages() {
    CHECK(equals("content/patch/data/fighter/fox/model/body/c08/packed", "body-eight"));
    CHECK(equals("content/patch/data/fighter/fox/model/body/c09/packed", std::string(65535, 'P') + "QR"));
    CHECK(equals("content/patch/data/fighter/fox/model/gun/packed", "shared"));
    CHECK(equals("content/patch/data/ui/replace/chr/chr_13/packed", "pictures"));
    for (auto suffix : {"", "(us_en)", "(us_fr)", "(us_sp)"}) {
        CHECK(equals(std::string("content/patch/data") + suffix + "/param/packed", "changed table"));
    }
    return true;
}

// Exercise the actual packer's complete output, including any shared packages
// and regional variants, then ensure reopening stock restores every old node.
bool overlay(const char* game, const char* pack, const std::filesystem::path& root) {
    std::string problem;
    CHECK(content::open(game, problem));
    const int count = content::count();
    const auto read = [](const std::filesystem::path& file) {
        std::ifstream stream(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(stream), {});
    };
    const std::string index = "content/patch/resource";
    auto original = read(std::filesystem::path(game) / "0005000e10144f00_v304" / index);
    CHECK(!original.empty() && equals(index, original));
    const char* copy = "overlay-temporary.bin";
    CHECK(std::filesystem::copy_file(pack, copy));
    CHECK(content::open(game, problem, false, nullptr, copy));
    CHECK(std::filesystem::remove(copy));
    int seen = 0;
    for (const auto& file : std::filesystem::recursive_directory_iterator(root / "content")) {
        if (!file.is_regular_file()) continue;
        const auto path = file.path().lexically_relative(root).generic_string();
        const auto data = read(file.path());
        CHECK(!data.empty() && equals(path, data));
        if (path == index) CHECK(data != original);
        ++seen;
    }
    CHECK(seen > 10);
    CHECK(content::open(game, problem) && content::count() == count && equals(index, original));
    content::close();
    return true;
}
bool test(bool expect, const char* game, const char* pack, bool packed) {
    std::string problem;
    os::Options opts;
    opts.game = game;
    CHECK(opts.valid_outfits());
    opts.legacy_outfits = pack;
    CHECK(!opts.valid_outfits());
    opts.legacy_profile = true;
    CHECK(opts.valid_outfits());
    opts.probe_update_only = true;
    CHECK(!opts.valid_outfits());
    CHECK(!content::open(game, problem, true, nullptr, pack));
    CHECK(!content::open(game, problem, false, game, pack));
    CHECK(content::count() == 0 && content::title() == 0);
    if (!expect) {
        CHECK(!content::open(game, problem, false, nullptr, pack));
        CHECK(!problem.empty() && content::count() == 0 && content::title() == 0);
        return true;
    }
    CHECK(content::open(game, problem) && mounted(false));
    // Remove only the exclusive temporary copy we just created. All future
    // reads, including reads at a restored node ID, must keep working.
    const char* copy = "freeze-test.bin";
    CHECK(std::filesystem::copy_file(pack, copy));
    CHECK(content::open(game, problem, false, nullptr, copy));
    CHECK(std::filesystem::remove(copy));
    if (packed) {
        CHECK(check_packages());
        CHECK(content::open(game, problem) && mounted(false));
        CHECK(lookup("content/patch/data/fighter/fox/model/body/c09/packed") < 0);
        return true;
    }
    CHECK(mounted(true));
    const auto retained = lookup("content/patch/data/fighter/fox/model/body/c09/model.nut");
    char bytes[3];
    CHECK(content::read(retained, 4, bytes, 3) && std::string(bytes, 3) == "09-");
    CHECK(content::open(game, problem, false, nullptr, pack));
    CHECK(lookup("content/patch/data/fighter/fox/model/body/c09/model.nut") == retained);
    CHECK(mounted(true));
    CHECK(!content::open(game, problem, true, nullptr, pack) && !content::count());
    CHECK(content::open(game, problem) && mounted(false));
    content::close();
    CHECK(!content::count() && !content::title());
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 5 && std::string(argv[1]) == "overlay")
        return overlay(argv[2], argv[3], argv[4]) ? 0 : 1;
    if (argc != 4) return 2;
    const std::string mode = argv[1];
    if (mode == "addons") return addon_route(argv[2], argv[3]) ? 0 : 1;
    if (mode == "stock") return stock_route(argv[2], argv[3]) ? 0 : 1;
    if (mode != "accept" && mode != "reject" && mode != "packed") return 2;
    return test(mode != "reject", argv[2], argv[3], mode == "packed") ? 0 : 1;
}
