#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

struct Mp4Sample {
  uint64_t offset = 0;
  uint32_t size = 0;
  double pts = 0.0;
  bool key = false;
};

struct Mp4Track {
  uint32_t id = 0;
  std::string handler;
  std::string codec;
  int width = 0;
  int height = 0;
  int channels = 0;
  int sample_rate = 0;
  uint32_t timescale = 0;
  double duration = 0.0;
  uint64_t trim_start_ticks = 0;
  std::vector<uint8_t> codec_private;
  std::vector<Mp4Sample> samples;
};

bool parse_mp4(const std::string& path, std::vector<Mp4Track>& tracks,
               std::string& error);
bool read_mp4_sample(FILE* fp, const Mp4Sample& sample, std::vector<uint8_t>& out);
