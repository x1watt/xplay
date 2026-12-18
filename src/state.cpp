#include "state.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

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

}  // namespace

std::string state_file_path() {
  const char* override_dir = getenv("XPLAY_STATE_DIR");
  if (override_dir && *override_dir) {
    return std::string(override_dir) + "/state";
  }
#if defined(_WIN32)
  const char* base = getenv("LOCALAPPDATA");
  if (!base || !*base) base = getenv("APPDATA");
  if (!base || !*base) return std::string();
  return std::string(base) + "\\xplay\\state";
#elif defined(__APPLE__)
  const char* home = getenv("HOME");
  if (!home || !*home) return std::string();
  return std::string(home) + "/Library/Application Support/xplay/state";
#else
  const char* xdg = getenv("XDG_STATE_HOME");
  if (xdg && *xdg) return std::string(xdg) + "/xplay/state";
  const char* home = getenv("HOME");
  if (!home || !*home) return std::string();
  return std::string(home) + "/.local/state/xplay/state";
#endif
}

StateStore::StateStore() : file_path_(state_file_path()) {}

StateStore::StateStore(std::string state_file) : file_path_(std::move(state_file)) {}

void StateStore::load() {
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
      if (line.rfind("xplay-state", 0) == 0) continue;
    }
    size_t t1 = line.find('\t');
    if (t1 == std::string::npos) continue;
    size_t t2 = line.find('\t', t1 + 1);
    if (t2 == std::string::npos) continue;
    std::string folder = unescape_field(line.substr(0, t1));
    std::string pos_str = line.substr(t1 + 1, t2 - t1 - 1);
    std::string track = unescape_field(line.substr(t2 + 1));
    if (folder.empty() || track.empty()) continue;
    char* end = nullptr;
    double pos = strtod(pos_str.c_str(), &end);
    if (end == pos_str.c_str() || pos < 0.0) continue;
    ResumeInfo info;
    info.track = track;
    info.position = pos;
    info.valid = true;
    entries_[folder] = info;
  }
}

bool StateStore::lookup(const std::string& folder_key, ResumeInfo& out) const {
  auto it = entries_.find(folder_key);
  if (it == entries_.end()) return false;
  out = it->second;
  return out.valid;
}

void StateStore::save(const std::string& folder_key, const std::string& track_key,
                      double position) {
  if (folder_key.empty() || track_key.empty()) return;
  ResumeInfo info;
  info.track = track_key;
  info.position = position < 0.0 ? 0.0 : position;
  info.valid = true;
  entries_[folder_key] = info;
  write_file();
}

void StateStore::remove(const std::string& folder_key) {
  if (entries_.erase(folder_key) > 0) write_file();
}

void StateStore::write_file() const {
  if (file_path_.empty()) return;
  std::error_code ec;
  fs::path p(file_path_);
  if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
  std::string content = "xplay-state 1\n";
  for (const auto& kv : entries_) {
    char pos_buf[64];
    snprintf(pos_buf, sizeof(pos_buf), "%.3f", kv.second.position);
    content += escape_field(kv.first);
    content.push_back('\t');
    content += pos_buf;
    content.push_back('\t');
    content += escape_field(kv.second.track);
    content.push_back('\n');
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
