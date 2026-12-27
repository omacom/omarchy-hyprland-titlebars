#pragma once

#include <string>
#include <cairo/cairo.h>
#include <hyprland/src/render/Texture.hpp>

// Whether a file is there to load: a regular one, as opening a FIFO would hang
// the compositor, and not enormous, on disk or once a PNG is unpacked.
bool omarchyLoadable(const std::string &path);

// An image file at a size in physical pixels, or null when it won't load. The
// caller owns the surface.
cairo_surface_t *omarchyLoadSurface(const std::string &path, int width, int height, bool stretch);

// A texture that knows whether anything can show through it.
SP<Render::ITexture> omarchyCreateTexture(cairo_surface_t *surface);
