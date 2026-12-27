#pragma once

#include <cairo.h>

#include <cstdint>
#include <span>
#include <string_view>

constexpr float   OMARCHY_DEFAULT_INACTIVE_TITLE_OPACITY = 1.0F;
constexpr bool    OMARCHY_DEFAULT_TRAFFIC_LIGHT_BUTTONS  = false;
constexpr int64_t OMARCHY_DEFAULT_BUTTON_ROUNDING        = -1;

struct SOmarchyRGBA {
  double r = 0.0;
  double g = 0.0;
  double b = 0.0;
  double a = 0.0;
};

struct SOmarchyTrafficLightMetrics {
  double scaledDiameter = 0.0;
  int    pixelDiameter  = 0;
  int    surfaceSize    = 0;
  double center         = 0.0;
  double radius         = 0.0;
};

struct SOmarchyButtonRect {
  bool   right        = true;
  double x            = 0.0;
  double y            = 0.0;
  double size         = 0.0;
  bool   trafficLight = true;
};

enum class EOmarchyTrafficLightGlyph {
  None,
  Close,
  Minimize,
  Zoom,
  Fullscreen,
};

// True when traffic_light_buttons opts into smooth Cairo circular buttons.
// Defaulting to false preserves legacy button_rounding behavior (including -1).
bool omarchyUseTrafficLightStyle(bool trafficLightButtons);

// Clamps inactive_title_opacity to [0, 1] (NaN falls back to 1.0).
float omarchyClampInactiveTitleOpacity(float opacity);

// Effective title/icon opacity multiplier for focused vs unfocused windows.
float omarchyTitleOpacity(bool focused, float inactiveOpacity);

// Recognizes traffic-light vector glyph names ("close", "minimize", "zoom",
// "fullscreen"). Any other string returns None so callers fall back to text.
EOmarchyTrafficLightGlyph omarchyParseTrafficLightGlyph(std::string_view name);

// Resolves a button's traffic-light glyph from shape first, then icon when
// shape is empty. Unknown shapes return None so legacy shapes/text still work.
EOmarchyTrafficLightGlyph omarchyResolveTrafficLightGlyph(std::string_view shape, std::string_view icon);

// Physical pixel metrics for a circular traffic-light surface with a 1px
// transparent margin around the circle to avoid clipping and edge bleed.
SOmarchyTrafficLightMetrics omarchyTrafficLightMetrics(float buttonSize, float scale);

// 2-bit hover mask (bit 0 = left group, bit 1 = right group) for contiguous
// runs of traffic-light buttons on each side so moving across inter-light gaps
// does not flicker glyphs, while non-traffic-light buttons split runs and do
// not activate the lights.
unsigned int omarchyTrafficGroupHoverMask(std::span<const SOmarchyButtonRect> buttons, double cursorX, double cursorY);

bool omarchyTrafficGroupIsHovered(unsigned int mask, bool right);

// Whether an unfocused traffic light should draw in inactive_button_color.
// Hovering the group restores active colors, matching macOS behavior.
bool omarchyTrafficLightUseInactiveColor(bool focused, bool groupHovered, bool hasInactiveColor);

// Whether a traffic-light glyph should be visible given icon_on_hover and
// whether any light in the button's group is hovered.
bool omarchyShouldShowTrafficLightGlyph(bool iconOnHover, bool groupHovered);

// Renders a smooth anti-aliased circular traffic-light face onto a new
// CAIRO_FORMAT_ARGB32 surface at physical scale. Caller owns the surface.
cairo_surface_t *omarchyDrawTrafficLightCircle(float buttonSize, float scale, const SOmarchyRGBA &fill, float borderSize, const SOmarchyRGBA &border);

// Renders a crisp vector glyph for a traffic-light button onto a new
// CAIRO_FORMAT_ARGB32 surface matching omarchyTrafficLightMetrics().
// Returns nullptr for None, invalid dimensions, or zero alpha. Caller owns the surface.
cairo_surface_t *omarchyDrawTrafficLightGlyph(EOmarchyTrafficLightGlyph glyph, float buttonSize, float scale, const SOmarchyRGBA &color);
