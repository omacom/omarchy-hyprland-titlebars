#include "decorationMode.hpp"

#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/protocols/core/Compositor.hpp>
#include <hyprland/src/protocols/WaylandProtocol.hpp>
#include <hyprland/src/protocols/types/SurfaceRole.hpp>
#include <hyprland/src/helpers/math/Math.hpp>
#include <hyprland/src/helpers/signal/Signal.hpp>
#include <hyprland/protocols/xdg-shell.hpp>
#include <hyprutils/math/Edges.hpp>

#include <functional>
#include <utility>

// Hyprland keeps each toplevel's decoration request, its request handler and
// raw wl_resource to itself, so those headers are read through the same door
// barDeco.hpp opens for the input manager. Everything they include is in
// already, so only they are opened.
#define private public
#include <hyprland/protocols/xdg-decoration-unstable-v1.hpp>
#include <hyprland/src/protocols/XDGShell.hpp>
#include <hyprland/src/protocols/XDGDecoration.hpp>
#undef private

static SP<CXDGSurfaceResource> xdgSurfaceOf(PHLWINDOW window) {
  if (!window)
    return nullptr;

  const auto surface = window->resource();
  if (!surface || !surface->m_role || surface->m_role->role() != SURFACE_ROLE_XDG_SHELL)
    return nullptr;

  return static_cast<CXDGSurfaceRole*>(surface->m_role.get())->m_xdgSurface.lock();
}

static CXDGDecoration* decorationOf(const SP<CXDGSurfaceResource>& xdgSurface) {
  if (!xdgSurface || !PROTO::xdgDecoration)
    return nullptr;

  const auto toplevel = xdgSurface->m_toplevel.lock();
  if (!toplevel || !toplevel->m_resource)
    return nullptr;

  wl_resource* const resource = toplevel->m_resource->resource();
  if (!resource)
    return nullptr;

  // Look up by this window's live wl_resource* instead of iterating
  // m_decorations and calling CXDGToplevelResource::fromResource(): during
  // wl_client_destroy, an xdg_toplevel resource can be destroyed before its
  // zxdg_toplevel_decoration_v1, leaving a dangling key in m_decorations.
  const auto it = PROTO::xdgDecoration->m_decorations.find(resource);
  if (it == PROTO::xdgDecoration->m_decorations.end() || !it->second || !it->second->m_resource)
    return nullptr;

  wl_resource* const decoResource = it->second->m_resource->resource();
  if (!decoResource || wl_resource_get_client(decoResource) != wl_resource_get_client(resource))
    return nullptr;

  return it->second.get();
}

bool omarchyWantsServerDecorations(PHLWINDOW window) {
  const auto decoration = decorationOf(xdgSurfaceOf(window));
  return decoration && decoration->mostRecentlyRequested == ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
}

static void grantClientDecorations(CXDGDecoration* decoration, const SP<CXDGSurfaceResource>& xdgSurface) {
  decoration->m_resource->sendConfigure(ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
  decoration->mostRecentlySent = ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
  decoration->mostRecentlyRequested = ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;

  // The mode takes effect with the xdg_surface.configure that follows it.
  if (xdgSurface)
    xdgSurface->scheduleConfigure();
}

namespace {
// Stands in for Hyprland's set_mode handler, which it keeps to hand back. It is
// owned by the decoration it points to, so it cannot outlive it.
struct SClientSideAnswer {
  CXDGDecoration* decoration = nullptr;
  WP<CXDGSurfaceResource> xdgSurface;
  std::function<void(CZxdgToplevelDecorationV1*, zxdgToplevelDecorationV1Mode)> original;

  void operator()(CZxdgToplevelDecorationV1* resource, zxdgToplevelDecorationV1Mode mode) const {
    if (mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE)
      grantClientDecorations(decoration, xdgSurface.lock());
    else
      original(resource, mode);
  }
};
}

static void restoreAnswer(CXDGDecoration* decoration, const SP<CXDGSurfaceResource>& xdgSurface = nullptr) {
  auto& handler = decoration->m_resource->requests.setMode;
  if (auto* const answer = handler.target<SClientSideAnswer>()) {
    // Moved out first: assigning over the handler destroys the answer.
    auto original = std::move(answer->original);
    handler = std::move(original);

    // When the bar returns, let Hyprland answer the same request again.
    // Unloading removes the bar entirely, so leave the client's frame alone.
    if (xdgSurface && decoration->mostRecentlySent == ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE) {
      handler(decoration->m_resource.get(), ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
      xdgSurface->scheduleConfigure();
    }
  }
}

void omarchyAnswerClientDecorations(PHLWINDOW window, bool answer) {
  const auto xdgSurface = xdgSurfaceOf(window);
  const auto decoration = decorationOf(xdgSurface);
  if (!decoration)
    return;

  if (!answer) {
    restoreAnswer(decoration, xdgSurface);
    return;
  }

  auto& handler = decoration->m_resource->requests.setMode;
  if (!handler.target<SClientSideAnswer>())
    handler = SClientSideAnswer{decoration, xdgSurface, handler};

  // Hyprland has already answered a request made before this was in place.
  if (decoration->mostRecentlyRequested == ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE &&
      decoration->mostRecentlySent != ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE)
    grantClientDecorations(decoration, xdgSurface);
}

void omarchyRestoreDecorationAnswers() {
  if (!PROTO::xdgDecoration)
    return;

  // Only the values are touched: a key can dangle, as in decorationOf().
  for (auto& [toplevel, decoration] : PROTO::xdgDecoration->m_decorations) {
    if (decoration && decoration->m_resource)
      restoreAnswer(decoration.get());
  }
}
