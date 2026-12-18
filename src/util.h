#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <string>

#if defined(_WIN32)
#define x_fseek _fseeki64
#define x_ftell _ftelli64
#else
#define x_fseek fseeko
#define x_ftell ftello
#endif

inline uint16_t rd_le16(const uint8_t* p) {
  return (uint16_t)(p[0] | (p[1] << 8));
}

inline uint32_t rd_le32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

inline uint64_t rd_le64(const uint8_t* p) {
  return (uint64_t)rd_le32(p) | ((uint64_t)rd_le32(p + 4) << 32);
}

inline uint16_t rd_be16(const uint8_t* p) {
  return (uint16_t)((p[0] << 8) | p[1]);
}

inline uint32_t rd_be32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

inline uint64_t rd_be64(const uint8_t* p) {
  return ((uint64_t)rd_be32(p) << 32) | (uint64_t)rd_be32(p + 4);
}

inline std::string lower_ascii(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return (char)std::tolower(c); });
  return s;
}

inline std::string upper_ascii(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return (char)std::toupper(c); });
  return s;
}

inline std::string trim_ascii(const std::string& s) {
  size_t a = 0;
  size_t b = s.size();
  while (a < b && (unsigned char)s[a] <= 0x20) ++a;
  while (b > a && (unsigned char)s[b - 1] <= 0x20) --b;
  return s.substr(a, b - a);
}
