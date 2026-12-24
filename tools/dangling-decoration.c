#define _GNU_SOURCE
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-decoration-protocol.h"
#include "xdg-shell-protocol.h"

static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct xdg_wm_base *wm_base;
static struct zxdg_decoration_manager_v1 *deco_manager;
static int configured;

static void wm_ping(void *data, struct xdg_wm_base *base, uint32_t serial) {
  xdg_wm_base_pong(base, serial);
}

static void surface_configure(void *data, struct xdg_surface *surface, uint32_t serial) {
  xdg_surface_ack_configure(surface, serial);
  configured = 1;
}

static void global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version) {
  if (!strcmp(interface, "wl_compositor"))
    compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
  else if (!strcmp(interface, "wl_shm"))
    shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
  else if (!strcmp(interface, "xdg_wm_base"))
    wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
  else if (!strcmp(interface, "zxdg_decoration_manager_v1"))
    deco_manager = wl_registry_bind(registry, name, &zxdg_decoration_manager_v1_interface, 1);
}

static void removed(void *data, struct wl_registry *registry, uint32_t name) {}

int main(int argc, char **argv) {
  struct wl_display *display = wl_display_connect(NULL);
  if (!display)
    return 1;
  struct wl_registry *registry = wl_display_get_registry(display);
  const struct wl_registry_listener registry_listener = {global, removed};
  wl_registry_add_listener(registry, &registry_listener, NULL);
  if (wl_display_roundtrip(display) < 0)
    return 2;
  if (!compositor || !shm || !wm_base || !deco_manager)
    return 3;

  const struct xdg_wm_base_listener wm_listener = {wm_ping};
  xdg_wm_base_add_listener(wm_base, &wm_listener, NULL);

  struct wl_surface *surface = wl_compositor_create_surface(compositor);
  struct xdg_surface *xdg_surface = xdg_wm_base_get_xdg_surface(wm_base, surface);
  const struct xdg_surface_listener xdg_surface_listener = {surface_configure};
  xdg_surface_add_listener(xdg_surface, &xdg_surface_listener, NULL);
  struct xdg_toplevel *toplevel = xdg_surface_get_toplevel(xdg_surface);
  struct zxdg_toplevel_decoration_v1 *decoration =
      zxdg_decoration_manager_v1_get_toplevel_decoration(deco_manager, toplevel);
  zxdg_toplevel_decoration_v1_set_mode(decoration, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
  wl_surface_commit(surface);
  while (!configured) {
    if (wl_display_dispatch(display) < 0)
      return 4;
  }

  int fd = memfd_create("oht-dangling-deco", 0);
  if (fd < 0)
    return 5;
  int size = 64 * 64 * 4;
  if (ftruncate(fd, size) < 0)
    return 6;
  struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
  struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, 64, 64, 64 * 4, WL_SHM_FORMAT_XRGB8888);
  wl_surface_attach(surface, buffer, 0, 0);
  wl_surface_commit(surface);
  if (wl_display_roundtrip(display) < 0)
    return 7;

  // Let the verifier measure the same mapped window between requests.
  if (argc == 2 && !strcmp(argv[1], "--switch")) {
    char mode;
    while (read(STDIN_FILENO, &mode, 1) == 1) {
      zxdg_toplevel_decoration_v1_set_mode(decoration, mode == 'c' ? ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE : ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
      wl_surface_commit(surface);
      if (wl_display_roundtrip(display) < 0)
        return 10;
    }
  }

  // Destroy the toplevel before its decoration object so the compositor's
  // xdg-decoration map still holds the destroyed toplevel resource when the
  // surface unmaps and updates window decorations.
  xdg_toplevel_destroy(toplevel);
  xdg_surface_destroy(xdg_surface);
  wl_surface_destroy(surface);
  if (wl_display_roundtrip(display) < 0)
    return 8;
  zxdg_toplevel_decoration_v1_destroy(decoration);
  if (wl_display_roundtrip(display) < 0)
    return 9;
  return 0;
}
