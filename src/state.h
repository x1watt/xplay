#pragma once

#include <map>
#include <string>

struct ResumeInfo {
  std::string track;
  double position = 0.0;
  bool valid = false;
};

std::string state_file_path();

class StateStore {
 public:
  StateStore();
  explicit StateStore(std::string state_file);
  void load();
  bool lookup(const std::string& folder_key, ResumeInfo& out) const;
  void save(const std::string& folder_key, const std::string& track_key,
            double position);
  void remove(const std::string& folder_key);
  const std::string& path() const { return file_path_; }

 private:
  void write_file() const;
  std::string file_path_;
  std::map<std::string, ResumeInfo> entries_;
};
