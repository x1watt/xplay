#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

struct ProbeResult {
  double duration = 0.0;
  bool unreadable = false;
  bool has_video = false;
};

class AsyncProber {
 public:
  AsyncProber();
  ~AsyncProber();
  AsyncProber(const AsyncProber&) = delete;
  AsyncProber& operator=(const AsyncProber&) = delete;

  void request(const std::string& key);
  bool lookup(const std::string& key, ProbeResult& out) const;
  void poll(std::vector<std::pair<std::string, ProbeResult>>& updates);

 private:
  struct State;
  std::shared_ptr<State> state_;
  std::unordered_map<std::string, ProbeResult> done_;
  std::unordered_set<std::string> requested_;
};
