#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/helpers/Color.hpp>

// A pixel of a window's own content, as its buffer holds it: premultiplied, in
// the order the window is drawn in, and opaque when the buffer has no alpha.
struct SOmarchyAppPixel {
  std::array<uint8_t, 4> rgba = {};
  bool opaque = false;

  bool operator==(const SOmarchyAppPixel &) const = default;

  // The pixel as a straight, unpremultiplied color.
  CHyprColor color() const;
};

// The color along the top of a window's content: the most common pixel in the
// row just inside its top edge, so text or an icon in that row doesn't count.
// Read back from the GPU, so call it while rendering, and not every frame.
std::optional<SOmarchyAppPixel> omarchyAppPixel(PHLWINDOW window);
