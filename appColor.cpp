#include "appColor.hpp"

#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/protocols/core/Compositor.hpp>
#include <hyprland/src/render/Texture.hpp>

#include <GLES3/gl32.h>

#include <algorithm>
#include <unordered_map>
#include <vector>

CHyprColor SOmarchyAppPixel::color() const {
  if (rgba[3] == 0)
    return CHyprColor(0, 0, 0, 0);
  const double A = rgba[3] / 255.0;
  const auto STRAIGHT = [&](uint8_t v) { return std::clamp(v / 255.0 / A, 0.0, 1.0); };
  return CHyprColor(STRAIGHT(rgba[0]), STRAIGHT(rgba[1]), STRAIGHT(rgba[2]), A);
}

static void clearGLErrors() {
  while (glGetError() != GL_NO_ERROR) {
  }
}

// A row of a texture, read where it lies in GPU memory through a framebuffer
// of its own, with the GL state it touches put back. A texture whose format GL
// has no order for is sampled through a swizzle, which a read doesn't apply,
// so the row is put into the order the window is drawn in. Empty if unreadable.
static std::vector<uint8_t> readRow(GLuint texture, int x, int y, int width) {
  std::vector<uint8_t> row(static_cast<size_t>(width) * 4);

  GLint drawFB = 0, readFB = 0, pack = 4, boundTexture = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFB);
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFB);
  glGetIntegerv(GL_PACK_ALIGNMENT, &pack);
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &boundTexture);
  clearGLErrors();

  GLuint fb = 0;
  glGenFramebuffers(1, &fb);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
  glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
  bool read = false;
  if (glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(x, y, width, 1, GL_RGBA, GL_UNSIGNED_BYTE, row.data());
    read = glGetError() == GL_NO_ERROR;
  }

  GLint swizzle[4] = {GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA};
  glBindTexture(GL_TEXTURE_2D, texture);
  for (int c = 0; c < 4; ++c)
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R + c, &swizzle[c]);

  glBindTexture(GL_TEXTURE_2D, boundTexture);
  glPixelStorei(GL_PACK_ALIGNMENT, pack);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, readFB);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, drawFB);
  glDeleteFramebuffers(1, &fb);
  clearGLErrors();

  if (!read)
    return {};

  for (size_t i = 0; i < row.size(); i += 4) {
    const std::array<uint8_t, 4> STORED = {row[i], row[i + 1], row[i + 2], row[i + 3]};
    for (int c = 0; c < 4; ++c) {
      switch (swizzle[c]) {
        case GL_RED: row[i + c] = STORED[0]; break;
        case GL_GREEN: row[i + c] = STORED[1]; break;
        case GL_BLUE: row[i + c] = STORED[2]; break;
        case GL_ALPHA: row[i + c] = STORED[3]; break;
        case GL_ONE: row[i + c] = 255; break;
        case GL_ZERO: row[i + c] = 0; break;
        default: break;
      }
    }
  }

  return row;
}

std::optional<SOmarchyAppPixel> omarchyAppPixel(PHLWINDOW window) {
  if (!window)
    return std::nullopt;

  const auto SURFACE = window->backend().surface();
  if (!SURFACE || SURFACE->m_current.transform != WL_OUTPUT_TRANSFORM_NORMAL)
    return std::nullopt;

  const auto TEXTURE = SURFACE->m_current.texture;
  if (!TEXTURE || TEXTURE->m_texID == 0 || TEXTURE->m_size.x < 1 || TEXTURE->m_size.y < 1 ||
      (TEXTURE->m_type != Render::TEXTURE_RGBA && TEXTURE->m_type != Render::TEXTURE_RGBX))
    return std::nullopt;

  // A Wayland window's geometry leaves out the shadows a client draws around it.
  CBox content = {{}, SURFACE->m_current.size};
  if (window->backend().type() == Desktop::View::eBackendType::WINDOW_BACKEND_WAYLAND && !window->backend().geometry().box.empty())
    content = window->backend().geometry().box;
  if (content.w < 8 || content.h < 4)
    return std::nullopt;

  // A pixel in from the top, and clear of rounded corners.
  const auto FROM  = window->backend().surfaceLocalToBuffer({content.x + content.w * 0.1, content.y + 1});
  const auto TO    = window->backend().surfaceLocalToBuffer({content.x + content.w * 0.9, content.y + 1});
  const int  X     = std::clamp(static_cast<int>(FROM.x), 0, static_cast<int>(TEXTURE->m_size.x) - 1);
  const int  Y     = std::clamp(static_cast<int>(FROM.y), 0, static_cast<int>(TEXTURE->m_size.y) - 1);
  const int  WIDTH = std::clamp(static_cast<int>(TO.x) - X, 1, static_cast<int>(TEXTURE->m_size.x) - X);

  const auto ROW = readRow(TEXTURE->m_texID, X, Y, WIDTH);
  if (ROW.empty())
    return std::nullopt;

  const bool OPAQUE = TEXTURE->m_type == Render::TEXTURE_RGBX || TEXTURE->m_opaque;
  const auto PIXEL  = [&](int i) {
    const auto *P = &ROW[static_cast<size_t>(i) * 4];
    return SOmarchyAppPixel{{P[0], P[1], P[2], OPAQUE ? uint8_t{255} : P[3]}, OPAQUE};
  };
  const auto BUCKET = [](const SOmarchyAppPixel &p) {
    return uint32_t(p.rgba[0] >> 3) << 15 | uint32_t(p.rgba[1] >> 3) << 10 | uint32_t(p.rgba[2] >> 3) << 5 | uint32_t(p.rgba[3] >> 3);
  };
  const auto EXACT = [](const SOmarchyAppPixel &p) {
    return uint32_t(p.rgba[0]) << 24 | uint32_t(p.rgba[1]) << 16 | uint32_t(p.rgba[2]) << 8 | p.rgba[3];
  };

  // Colors close enough to look alike share a bucket, since dithering and
  // antialiasing spread one color over several close values. The fullest
  // bucket's most common exact pixel wins, so the bar is drawn from the very
  // bytes the window is.
  std::unordered_map<uint32_t, size_t> buckets;
  uint32_t fullest = 0;
  for (int i = 0; i < WIDTH; ++i)
    if (const auto KEY = BUCKET(PIXEL(i)); ++buckets[KEY] > buckets[fullest])
      fullest = KEY;

  std::unordered_map<uint32_t, size_t> counts;
  std::optional<SOmarchyAppPixel> common;
  size_t commonCount = 0;
  for (int i = 0; i < WIDTH; ++i) {
    const auto P = PIXEL(i);
    if (BUCKET(P) != fullest)
      continue;
    if (const auto COUNT = ++counts[EXACT(P)]; COUNT > commonCount)
      commonCount = COUNT, common = P;
  }

  // A see-through top, as of a window that draws nothing there, has no color.
  if (!common || common->rgba[3] < 8)
    return std::nullopt;

  return common;
}
