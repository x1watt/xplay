#include "gui.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "font_data.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

namespace {

struct Glyph {
  int w = 0;
  int h = 0;
  int xoff = 0;
  int yoff = 0;
  int advance = 0;
  std::vector<unsigned char> bmp;
};

struct FontState {
  bool ready = false;
  stbtt_fontinfo info{};
  std::unordered_map<int, std::unordered_map<int, Glyph>> cache;
};

FontState& font_state() {
  static FontState fs;
  if (!fs.ready) {
    int offset = stbtt_GetFontOffsetForIndex(kFontTtf, 0);
    stbtt_InitFont(&fs.info, kFontTtf, offset);
    fs.ready = true;
  }
  return fs;
}

int codepoint_for(char ch) {
  unsigned char c = (unsigned char)ch;
  return c < 128 ? (int)c : (int)'?';
}

const Glyph& get_glyph(int px, char ch) {
  FontState& fs = font_state();
  auto& per = fs.cache[px];
  int cp = codepoint_for(ch);
  auto it = per.find(cp);
  if (it != per.end()) return it->second;
  Glyph g;
  float scale = stbtt_ScaleForPixelHeight(&fs.info, (float)px);
  int adv = 0, lsb = 0;
  stbtt_GetCodepointHMetrics(&fs.info, cp, &adv, &lsb);
  g.advance = (int)lround((double)adv * (double)scale);
  int ascent = 0, descent = 0, lineGap = 0;
  stbtt_GetFontVMetrics(&fs.info, &ascent, &descent, &lineGap);
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  stbtt_GetCodepointBitmapBox(&fs.info, cp, scale, scale, &x0, &y0, &x1, &y1);
  g.w = x1 - x0;
  g.h = y1 - y0;
  g.xoff = x0;
  g.yoff = (int)ceil((double)ascent * (double)scale) + y0;
  if (g.w > 0 && g.h > 0) {
    g.bmp.resize((size_t)g.w * (size_t)g.h);
    stbtt_MakeCodepointBitmap(&fs.info, g.bmp.data(), g.w, g.h, g.w, scale, scale, cp);
  }
  return per.emplace(cp, std::move(g)).first->second;
}

}  // namespace

int gui_font_advance(int px) { return get_glyph(px, 'M').advance; }

int gui_font_height(int px) {
  FontState& fs = font_state();
  float scale = stbtt_ScaleForPixelHeight(&fs.info, (float)px);
  int ascent = 0, descent = 0, lineGap = 0;
  stbtt_GetFontVMetrics(&fs.info, &ascent, &descent, &lineGap);
  return (int)ceil((double)(ascent - descent + lineGap) * (double)scale) + 2;
}

void GuiFramebuffer::resize(int w, int h) {
  if (w < 1) w = 1;
  if (h < 1) h = 1;
  if (w == width && h == height) return;
  width = w;
  height = h;
  pixels.assign((size_t)w * (size_t)h, 0xFF000000u);
}

void GuiFramebuffer::clear(GuiColor c) {
  uint32_t v = 0xFF000000u | ((uint32_t)c.r << 16) | ((uint32_t)c.g << 8) | c.b;
  std::fill(pixels.begin(), pixels.end(), v);
}

void GuiFramebuffer::fill_rect(int x, int y, int w, int h, GuiColor c) {
  if (w <= 0 || h <= 0) return;
  int x0 = std::max(0, x);
  int y0 = std::max(0, y);
  int x1 = std::min(width, x + w);
  int y1 = std::min(height, y + h);
  if (x1 <= x0 || y1 <= y0) return;
  uint32_t v = 0xFF000000u | ((uint32_t)c.r << 16) | ((uint32_t)c.g << 8) | c.b;
  for (int yy = y0; yy < y1; ++yy) {
    uint32_t* row = pixels.data() + (size_t)yy * (size_t)width;
    std::fill(row + x0, row + x1, v);
  }
}

void GuiFramebuffer::draw_char(int x, int y, char ch, GuiColor c, int px) {
  if (px < 6) px = 6;
  const Glyph& g = get_glyph(px, ch);
  int gx = x + g.xoff;
  int gy = y + g.yoff;
  for (int row = 0; row < g.h; ++row) {
    int py = gy + row;
    if (py < 0 || py >= height) continue;
    uint32_t* dst_row = pixels.data() + (size_t)py * (size_t)width;
    const unsigned char* src = g.bmp.data() + (size_t)row * (size_t)g.w;
    for (int col = 0; col < g.w; ++col) {
      int pxx = gx + col;
      if (pxx < 0 || pxx >= width) continue;
      unsigned a = src[col];
      if (a == 0) continue;
      uint32_t& d = dst_row[pxx];
      unsigned dr = (d >> 16) & 0xFF;
      unsigned dg = (d >> 8) & 0xFF;
      unsigned db = d & 0xFF;
      unsigned r = ((unsigned)c.r * a + dr * (255u - a)) / 255u;
      unsigned gg = ((unsigned)c.g * a + dg * (255u - a)) / 255u;
      unsigned bb = ((unsigned)c.b * a + db * (255u - a)) / 255u;
      d = 0xFF000000u | (r << 16) | (gg << 8) | bb;
    }
  }
}

void GuiFramebuffer::draw_text(int x, int y, const std::string& text, GuiColor c,
                              int px) {
  if (px < 6) px = 6;
  int cx = x;
  int advance = gui_font_advance(px);
  for (char ch : text) {
    if (ch == '\n') {
      cx = x;
      y += gui_font_height(px);
      continue;
    }
    draw_char(cx, y, ch, c, px);
    cx += advance;
  }
}

int GuiFramebuffer::text_width(const std::string& text, int px) const {
  if (px < 6) px = 6;
  return (int)text.size() * gui_font_advance(px);
}

int GuiFramebuffer::text_height(int px) const {
  if (px < 6) px = 6;
  return gui_font_height(px);
}
