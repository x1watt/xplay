#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "decoder.h"

void read_mp3_metadata(const std::string& path, TrackMeta& meta);
void read_flac_metadata(const std::string& path, TrackMeta& meta);

// Parses a Vorbis-comment list starting at p[start]: u32 vendor_len, vendor,
// u32 count, then count entries of u32 len + "KEY=value".
bool parse_vorbis_comments(const uint8_t* p, size_t n, size_t start, TrackMeta& meta);
bool parse_opus_tags(const uint8_t* p, size_t n, TrackMeta& meta);
void set_meta_field(TrackMeta& meta, const std::string& key, const std::string& value);
