#pragma once

#include <cstdio>
#include <string>
#include <vector>

struct Options {
  bool null_backend = false;
  bool no_tui = false;
  bool loop = false;
  bool no_color = false;
  bool show_help = false;
  bool show_version = false;
  bool info_mode = false;
  bool decode_raw = false;
  std::string decode_raw_path;
  double volume = 1.0;
  double start_seek = 0.0;
  std::vector<std::string> inputs;
};

bool parse_args(int argc, char** argv, Options& opts, std::string& error);
void print_usage(FILE* out);
int run_app(const Options& opts);
