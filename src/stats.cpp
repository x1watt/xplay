#include "stats.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>

#include "state.h"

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

std::string stats_file_path() {
  std::string state = state_file_path();
  if (state.empty()) return std::string();
  fs::path p(state);
  p.replace_filename("stats");
  return p.string();
}

PlayStatsStore::PlayStatsStore() : file_path_(stats_file_path()) {}

PlayStatsStore::PlayStatsStore(std::string file_path)
    : file_path_(std::move(file_path)) {}

void PlayStatsStore::load() {
  entries_.clear();
  if (file_path_.empty()) return;
  std::ifstream in(file_path_, std::ios::binary);
  if (!in) return;
  std::string line;
  bool first = true;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (first) {
      first = false;
      if (line.rfind("xplay-stats", 0) == 0) continue;
    }
    std::vector<std::string> parts = split_tabs(line);
    if (parts.size() < 2) continue;
    char* end = nullptr;
    unsigned long long count = strtoull(parts[0].c_str(), &end, 10);
    if (end == parts[0].c_str()) continue;
    std::string path = unescape_field(parts[1]);
    if (path.empty()) continue;
    std::string label = parts.size() > 2 ? unescape_field(parts[2]) : std::string();
    bool merged = false;
    for (PlayStat& e : entries_) {
      if (e.path == path) {
        e.count += count;
        if (!label.empty()) e.label = label;
        merged = true;
        break;
      }
    }
    if (!merged) entries_.push_back({path, label, (uint64_t)count});
  }
}

void PlayStatsStore::record_play(const std::string& path, const std::string& label) {
  if (path.empty()) return;
  bool found = false;
  for (PlayStat& e : entries_) {
    if (e.path == path) {
      ++e.count;
      if (!label.empty()) e.label = label;
      found = true;
      break;
    }
  }
  if (!found) entries_.push_back({path, label, 1});
  write_file();
}

std::vector<PlayStat> PlayStatsStore::sorted() const {
  std::vector<PlayStat> out = entries_;
  std::sort(out.begin(), out.end(), [](const PlayStat& a, const PlayStat& b) {
    if (a.count != b.count) return a.count > b.count;
    if (a.label != b.label) return a.label < b.label;
    return a.path < b.path;
  });
  return out;
}

void PlayStatsStore::write_file() const {
  if (file_path_.empty()) return;
  std::error_code ec;
  fs::path p(file_path_);
  if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
  std::string content = "xplay-stats 1\n";
  for (const PlayStat& e : entries_) {
    content += std::to_string(e.count);
    content += '\t';
    content += escape_field(e.path);
    content += '\t';
    content += escape_field(e.label);
    content += '\n';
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
