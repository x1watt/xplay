#pragma once

#include <string>
#include <vector>

bool is_audio_extension(const std::string& path);
bool expand_playlist_args(const std::vector<std::string>& args,
                          std::vector<std::string>& out, std::string& error);
