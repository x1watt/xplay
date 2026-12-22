#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct PlayStat {
  std::string path;
  std::string label;
  uint64_t count = 0;
};

std::string stats_file_path();

class PlayStatsStore {
 public:
  PlayStatsStore();
  explicit PlayStatsStore(std::string file_path);
  void load();
  void record_play(const std::string& path, const std::string& label);
  const std::vector<PlayStat>& entries() const { return entries_; }
  std::vector<PlayStat> sorted() const;
  const std::string& path() const { return file_path_; }

 private:
  void write_file() const;
  std::string file_path_;
  std::vector<PlayStat> entries_;
};
