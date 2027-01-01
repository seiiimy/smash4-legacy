// Read the player's .wua (a ZArchive) or extracted title folders.
// Nothing is unpacked to disk. The update's files go over the base game's. Names ignore case.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace content {
struct Node {
  std::string name;
  bool dir;
  uint32_t first, count;            // a folder's entries, sorted by name
  uint64_t offset, size;            // a file, in the unpacked archive
};
// Local source inventory only. Markers say nothing about purchases or access.
// A supported US pair with no separate add-on has a valid, empty index.
struct AddonIndex {
  bool valid = false;
  std::set<uint16_t> markers;
};
const AddonIndex& addons();                          // contents reset on close or another open
bool open(const char* path, std::string& problem, bool probe_update_only = false,
          const char* partial_archives = nullptr, const char* legacy_outfits = nullptr);
void close();
int find(int folder, const std::string& name);       // -1: not there. Node 0 holds content, code and meta
const Node& node(int i);
int count();
uint64_t title();                                    // title id of the base game, 0 if the archive does not say
bool read(int file, uint64_t pos, void* to, uint32_t bytes);   // all of it or false
bool same_name(const std::string& a, const std::string& b);
}  // namespace content
