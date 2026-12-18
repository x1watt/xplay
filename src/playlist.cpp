#include "playlist.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <system_error>

#include "decoder.h"
#include "util.h"

namespace fs = std::filesystem;

bool is_audio_extension(const std::string& path) {
  size_t slash = path.find_last_of("/\\");
  size_t dot = path.find_last_of('.');
  if (dot == std::string::npos) return false;
  if (slash != std::string::npos && dot < slash) return false;
  std::string ext = lower_ascii(path.substr(dot + 1));
  return ext == "mp3" || ext == "flac" || ext == "wav" || ext == "ogg" ||
         ext == "oga" || ext == "opus" || ext == "webm" || ext == "mka" ||
         ext == "mkv" || ext == "mp4" || ext == "m4a" || ext == "mov";
}

namespace {

std::string extension_lower(const std::string& path) {
  size_t slash = path.find_last_of("/\\");
  size_t dot = path.find_last_of('.');
  if (dot == std::string::npos) return std::string();
  if (slash != std::string::npos && dot < slash) return std::string();
  return lower_ascii(path.substr(dot + 1));
}

void collect_directory(const std::string& dir, std::vector<std::string>& out) {
  std::vector<std::string> files;
  std::error_code ec;
  fs::recursive_directory_iterator it(
      dir, fs::directory_options::skip_permission_denied, ec);
  fs::recursive_directory_iterator end;
  if (ec) return;
  while (it != end) {
    std::error_code ec2;
    if (it->is_regular_file(ec2) && !ec2) {
      std::string p = it->path().string();
      if (is_audio_extension(p)) files.push_back(p);
    }
    it.increment(ec);
    if (ec) break;
  }
  std::sort(files.begin(), files.end());
  out.insert(out.end(), files.begin(), files.end());
}

bool expand_one(const std::string& arg, std::vector<std::string>& out,
                std::string& error) {
  std::error_code ec;
  if (fs::is_directory(arg, ec) && !ec) {
    collect_directory(arg, out);
    return true;
  }
  std::string ext = extension_lower(arg);
  if (ext == "m3u" || ext == "m3u8") {
    std::ifstream in(arg);
    if (!in) {
      error = "cannot open playlist: " + arg;
      return false;
    }
    fs::path base = fs::path(arg).parent_path();
    std::string line;
    while (std::getline(in, line)) {
      line = trim_ascii(line);
      if (line.empty() || line[0] == '#') continue;
      fs::path p(line);
      if (p.is_relative() && !base.empty()) p = base / p;
      std::error_code ec2;
      if (fs::is_directory(p, ec2) && !ec2) {
        collect_directory(p.string(), out);
      } else if (fs::exists(p, ec2) && !ec2) {
        out.push_back(p.string());
      } else {
        error = "playlist entry not found: " + p.string();
        return false;
      }
    }
    return true;
  }
  if (!fs::exists(arg, ec) || ec) {
    error = "file not found: " + arg;
    return false;
  }
  out.push_back(arg);
  return true;
}

}  // namespace

bool list_directory_view(const std::string& dir, std::vector<BrowserEntry>& out,
                         std::string& error) {
  out.clear();
  std::error_code ec;
  fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
  if (ec) {
    error = "cannot open directory: " + dir;
    return false;
  }
  std::vector<BrowserEntry> dirs;
  std::vector<BrowserEntry> files;
  fs::directory_iterator end;
  for (; it != end; it.increment(ec)) {
    if (ec) break;
    std::string name = it->path().filename().string();
    if (name.empty() || name[0] == '.') continue;
    std::error_code ec2;
    if (it->is_directory(ec2) && !ec2) {
      dirs.push_back({name, it->path().string(), true});
    } else if (it->is_regular_file(ec2) && !ec2) {
      std::string p = it->path().string();
      if (is_audio_extension(p)) files.push_back({filename_title(p), p, false});
    }
  }
  auto cmp = [](const BrowserEntry& a, const BrowserEntry& b) {
    return lower_ascii(a.label) < lower_ascii(b.label);
  };
  std::sort(dirs.begin(), dirs.end(), cmp);
  std::sort(files.begin(), files.end(), cmp);
  out.reserve(dirs.size() + files.size());
  out.insert(out.end(), dirs.begin(), dirs.end());
  out.insert(out.end(), files.begin(), files.end());
  return true;
}

bool expand_playlist_args(const std::vector<std::string>& args,
                          std::vector<std::string>& out, std::string& error) {
  for (const std::string& arg : args) {
    if (!expand_one(arg, out, error)) return false;
  }
  return true;
}
