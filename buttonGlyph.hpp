#pragma once

#include <cairo/cairo.h>
#include <string>

// The stroke of a button's sign in device pixels: bold, 1.75 logical pixels on
// any screen, in whole pixels so every edge is crisp.
int omarchyButtonStroke(double scale);

// A button `size` logical pixels wide, in device pixels: the nearest width of
// the stroke's parity, so a line of the stroke centers in it exactly.
int omarchyButtonPixels(double size, double scale);

// The bar's height in device pixels: bar_height scaled, to the nearest whole
// number of the stroke's parity, so buttons and signs center in it exactly.
// Never more than a device pixel from the scaled height.
int omarchyBarPixels(double height, double scale);

// The close, maximize and minimize signs drawn as shapes on the pixel grid of a
// square button `px` device pixels wide, in one color with straight alpha. All
// three span the same centered box with the same stroke. A font draws each sign
// at its own size and weight, and off the pixel grid: at a fractional scale
// the minus sits between two rows and blurs, and the three disagree in size.
// Null for any other icon, which stays text.
cairo_surface_t *omarchyButtonGlyph(const std::string &icon, double r, double g, double b, double a, int px, int stroke);
