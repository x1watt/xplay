#include "favorites.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <system_error>

#include "state.h"
#include "util.h"

namespace fs = std::filesystem;

namespace {

std::string escape_field(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    switch (c) {
      case '%':
        out += "%25";
        break;
      case '\t':
        out += "%09";
        break;
      case '\n':
        out += "%0A";
        break;
      case '\r':
        out += "%0D";
        break;
      default:
        out.push_back((char)c);
    }
  }
  return out;
}

int hex_value(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::string unescape_field(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size()) {
      int hi = hex_value(s[i + 1]);
      int lo = hex_value(s[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back((char)((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    out.push_back(s[i]);
  }
  return out;
}

std::vector<std::string> split_tabs(const std::string& line) {
  std::vector<std::string> parts;
  size_t start = 0;
  while (true) {
    size_t tab = line.find('\t', start);
    if (tab == std::string::npos) {
      parts.push_back(line.substr(start));
      break;
    }
    parts.push_back(line.substr(start, tab - start));
    start = tab + 1;
  }
  return parts;
}

}  // namespace

std::string favorites_file_path() {
  std::string state = state_file_path();
  if (state.empty()) return std::string();
  fs::path p(state);
  p.replace_filename("favorites");
  return p.string();
}

FavoritesStore::FavoritesStore() : file_path_(favorites_file_path()) {}

FavoritesStore::FavoritesStore(std::string file_path)
    : file_path_(std::move(file_path)) {}

void FavoritesStore::load() {
  lists_.clear();
  if (file_path_.empty()) return;
  std::ifstream in(file_path_, std::ios::binary);
  if (!in) return;
  std::string line;
  bool first = true;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (first) {
      first = false;
      if (line.rfind("xplay-favorites", 0) == 0) continue;
    }
    std::vector<std::string> parts = split_tabs(line);
    if (parts.size() == 2 && parts[0] == "list") {
      std::string name = unescape_field(parts[1]);
      if (name.empty() || lists_.size() >= kMaxFavoriteLists) continue;
      bool dup = false;
      for (const FavoriteList& l : lists_) {
        if (lower_ascii(l.name) == lower_ascii(name)) {
          dup = true;
          break;
        }
      }
      if (dup) continue;
      FavoriteList fl;
      fl.name = name;
      lists_.push_back(fl);
    } else if (parts.size() == 4 && parts[0] == "item") {
      std::string list_name = unescape_field(parts[1]);
      std::string path = unescape_field(parts[2]);
      std::string label = unescape_field(parts[3]);
      if (path.empty()) continue;
      for (FavoriteList& l : lists_) {
        if (l.name == list_name) {
          bool dup = false;
          for (const FavoriteItem& it : l.items) {
            if (it.path == path) {
              dup = true;
              break;
            }
          }
          if (!dup) l.items.push_back({path, label});
          break;
        }
      }
    }
  }
}

bool FavoritesStore::add_list(const std::string& raw_name, std::string& error) {
  std::string name = trim_ascii(raw_name);
  if (name.empty()) {
    error = "list name cannot be empty";
    return false;
  }
  if (name == "." || name == "..") {
    error = "that list name is reserved";
    return false;
  }
  if (name.size() > 64) {
    error = "list name is too long (max 64 characters)";
    return false;
  }
  for (unsigned char c : name) {
    if (c < 0x20 || c == 0x7F) {
      error = "list name contains control characters";
      return false;
    }
  }
  if (lists_.size() >= kMaxFavoriteLists) {
    error = "maximum of 9 favorite lists reached";
    return false;
  }
  std::string lname = lower_ascii(name);
  for (const FavoriteList& l : lists_) {
    if (lower_ascii(l.name) == lname) {
      error = "a favorite list with that name already exists";
      return false;
    }
  }
  FavoriteList fl;
  fl.name = name;
  lists_.push_back(fl);
  write_file();
  return true;
}

bool FavoritesStore::add_item(size_t list_index, const std::string& path,
                              const std::string& label, std::string& error) {
  if (list_index >= lists_.size()) {
    error = "invalid favorite list";
    return false;
  }
  if (path.empty()) {
    error = "invalid track path";
    return false;
  }
  FavoriteList& list = lists_[list_index];
  for (const FavoriteItem& it : list.items) {
    if (it.path == path) {
      error = "track is already in list '" + list.name + "'";
      return false;
    }
  }
  list.items.push_back({path, label});
  write_file();
  return true;
}

void FavoritesStore::write_file() const {
  if (file_path_.empty()) return;
  std::error_code ec;
  fs::path p(file_path_);
  if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
  std::string content = "xplay-favorites 1\n";
  for (const FavoriteList& l : lists_) {
    content += "list\t";
    content += escape_field(l.name);
    content += '\n';
    for (const FavoriteItem& it : l.items) {
      content += "item\t";
      content += escape_field(l.name);
      content += '\t';
      content += escape_field(it.path);
      content += '\t';
      content += escape_field(it.label);
      content += '\n';
    }
  }
  std::string tmp = file_path_ + ".tmp";
  FILE* f = fopen(tmp.c_str(), "wb");
  if (!f) return;
  size_t written = fwrite(content.data(), 1, content.size(), f);
  fclose(f);
  if (written != content.size()) {
    ec.clear();
    fs::remove(tmp, ec);
    return;
  }
  ec.clear();
  fs::rename(tmp, p, ec);
  if (ec) {
    ec.clear();
    fs::remove(p, ec);
    ec.clear();
    fs::rename(tmp, p, ec);
  }
  if (ec) {
    ec.clear();
    fs::remove(tmp, ec);
  }
}
