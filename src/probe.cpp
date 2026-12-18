#include "probe.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

#include "decoder.h"
#include "video_demux.h"

struct AsyncProber::State {
  std::mutex m;
  std::condition_variable cv;
  std::deque<std::string> tasks;
  std::vector<std::pair<std::string, ProbeResult>> results;
  std::unordered_map<std::string, std::chrono::steady_clock::time_point> started;
  bool stop = false;
};

AsyncProber::AsyncProber() : state_(std::make_shared<State>()) {
  auto st = state_;
  for (int i = 0; i < 3; ++i) {
    std::thread([st]() {
      for (;;) {
        std::string path;
        {
          std::unique_lock<std::mutex> lk(st->m);
          st->cv.wait(lk, [&] { return st->stop || !st->tasks.empty(); });
          if (st->stop) return;
          path = std::move(st->tasks.front());
          st->tasks.pop_front();
          st->started[path] = std::chrono::steady_clock::now();
        }
        ProbeResult res;
        try {
          std::string err;
          auto dec = open_decoder(path, err);
          if (dec) {
            res.duration = dec->meta().duration;
          } else {
            res.unreadable = true;
          }
          std::string verr;
          auto vd = open_video_demuxer(path, verr);
          res.has_video = (vd != nullptr);
        } catch (...) {
          res.unreadable = true;
        }
        {
          std::lock_guard<std::mutex> lk(st->m);
          st->started.erase(path);
          st->results.push_back({path, res});
        }
      }
    }).detach();
  }
}

AsyncProber::~AsyncProber() {
  {
    std::lock_guard<std::mutex> lk(state_->m);
    state_->stop = true;
  }
  state_->cv.notify_all();
}

void AsyncProber::request(const std::string& key) {
  if (done_.find(key) != done_.end() || requested_.find(key) != requested_.end()) return;
  requested_.insert(key);
  {
    std::lock_guard<std::mutex> lk(state_->m);
    state_->tasks.push_back(key);
  }
  state_->cv.notify_one();
}

bool AsyncProber::lookup(const std::string& key, ProbeResult& out) const {
  auto it = done_.find(key);
  if (it == done_.end()) return false;
  out = it->second;
  return true;
}

void AsyncProber::poll(std::vector<std::pair<std::string, ProbeResult>>& updates) {
  std::vector<std::pair<std::string, ProbeResult>> incoming;
  std::vector<std::string> timed_out;
  auto now = std::chrono::steady_clock::now();
  {
    std::lock_guard<std::mutex> lk(state_->m);
    incoming.swap(state_->results);
    for (auto it = state_->started.begin(); it != state_->started.end();) {
      if (now - it->second > std::chrono::milliseconds(2000)) {
        timed_out.push_back(it->first);
        it = state_->started.erase(it);
      } else {
        ++it;
      }
    }
  }
  for (const std::string& key : timed_out) {
    ProbeResult res;
    res.unreadable = true;
    done_[key] = res;
    requested_.erase(key);
    updates.push_back({key, res});
  }
  for (auto& pr : incoming) {
    done_[pr.first] = pr.second;
    requested_.erase(pr.first);
    updates.push_back(pr);
  }
}
