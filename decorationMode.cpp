#include "decorationMode.hpp"

#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/protocols/core/Compositor.hpp>
#include <hyprland/src/protocols/WaylandProtocol.hpp>
#include <hyprland/src/protocols/types/SurfaceRole.hpp>
#include <hyprland/src/helpers/math/Math.hpp>
#include <hyprland/src/helpers/signal/Signal.hpp>
#include <hyprland/protocols/xdg-shell.hpp>
#include <hyprland/protocols/xdg-decoration-unstable-v1.hpp>
#include <hyprutils/math/Edges.hpp>

// Hyprland keeps each toplevel's decoration request and raw wl_resource to
// itself, so those two headers are read through the same door barDeco.hpp opens
// for the input manager. Everything they include is in already, so only they
// are opened.
#define private public
#include <hyprland/src/protocols/XDGShell.hpp>
#include <hyprland/src/protocols/XDGDecoration.hpp>
#undef private

bool omarchyWantsServerDecorations(PHLWINDOW window) {
  if (!window || !PROTO::xdgDecoration)
    return false;

  const auto surface = window->resource();
  if (!surface || !surface->m_role || surface->m_role->role() != SURFACE_ROLE_XDG_SHELL)
    return false;

  const auto xdgSurface = static_cast<CXDGSurfaceRole*>(surface->m_role.get())->m_xdgSurface.lock();
  if (!xdgSurface)
    return false;

  const auto toplevel = xdgSurface->m_toplevel.lock();
  if (!toplevel || !toplevel->m_resource)
    return false;

  wl_resource* const resource = toplevel->m_resource->resource();
  if (!resource)
    return false;

  // Look up by this window's live wl_resource* instead of iterating
  // m_decorations and calling CXDGToplevelResource::fromResource(): during
  // wl_client_destroy, an xdg_toplevel resource can be destroyed before its
  // zxdg_toplevel_decoration_v1, leaving a dangling key in m_decorations.
  const auto it = PROTO::xdgDecoration->m_decorations.find(resource);
  if (it == PROTO::xdgDecoration->m_decorations.end() || !it->second || !it->second->m_resource)
    return false;

  wl_resource* const decoResource = it->second->m_resource->resource();
  if (!decoResource || wl_resource_get_client(decoResource) != wl_resource_get_client(resource))
    return false;

  return it->second->mostRecentlyRequested == ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
}
