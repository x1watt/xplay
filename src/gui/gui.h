#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "tui.h"

struct GuiColor {
  uint8_t r = 0;
  uint8_t g = 0;
  uint8_t b = 0;
};

constexpr GuiColor gui_rgb(uint8_t r, uint8_t g, uint8_t b) {
  return GuiColor{r, g, b};
}

struct GuiFramebuffer {
  int width = 0;
  int height = 0;
  std::vector<uint32_t> pixels;

  void resize(int w, int h);
  void clear(GuiColor c);
  void fill_rect(int x, int y, int w, int h, GuiColor c);
  void draw_text(int x, int y, const std::string& text, GuiColor c, int scale = 1);
  void draw_char(int x, int y, char ch, GuiColor c, int scale = 1);
  int text_width(const std::string& text, int scale = 1) const;
  int text_height(int scale = 1) const;
};

int gui_font_advance(int px);
int gui_font_height(int px);

enum class GuiEventType {
  None,
  Key,
  Text,
  MouseDown,
  MouseWheel,
  Resize,
  Close
};

struct GuiEvent {
  GuiEventType type = GuiEventType::None;
  Key key = Key::None;
  char text = 0;
  int x = 0;
  int y = 0;
  int wheel = 0;
  int width = 0;
  int height = 0;
};

class GuiBackend {
 public:
  virtual ~GuiBackend() = default;
  virtual bool init(const std::string& title, int width, int height,
                    std::string& error) = 0;
  virtual void present(const GuiFramebuffer& fb) = 0;
  virtual bool poll(GuiEvent& event, int timeout_ms) = 0;
  virtual void get_size(int& width, int& height) const = 0;
  virtual void shutdown() = 0;
};

std::unique_ptr<GuiBackend> create_gui_backend();
