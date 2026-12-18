#pragma once

#include <memory>
#include <string>

#include "decoder.h"

std::unique_ptr<Decoder> make_miniaudio_decoder(const std::string& path,
                                                const char* format,
                                                std::string& error);
std::unique_ptr<Decoder> make_ogg_decoder(const std::string& path,
                                          const unsigned char* header,
                                          size_t header_len,
                                          std::string& error);
std::unique_ptr<Decoder> make_matroska_decoder(const std::string& path,
                                               std::string& error);
std::unique_ptr<Decoder> make_mp4_audio_decoder(const std::string& path,
                                                std::string& error);
