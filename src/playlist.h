#pragma once

#include <string>
#include <vector>

struct BrowserEntry {
  std::string label;
  std::string path;
  bool is_dir = false;
};

bool is_audio_extension(const std::string& path);
bool list_directory_view(const std::string& dir, std::vector<BrowserEntry>& out,
                         std::string& error);
bool expand_playlist_args(const std::vector<std::string>& args,
                          std::vector<std::string>& out, std::string& error);
