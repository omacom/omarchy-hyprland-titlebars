#include <wayland-client.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "pointer-protocol.h"

static struct zwlr_virtual_pointer_manager_v1 *manager;

static void global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version) {
  if (!strcmp(interface, "zwlr_virtual_pointer_manager_v1"))
    manager = wl_registry_bind(registry, name, &zwlr_virtual_pointer_manager_v1_interface, 1);
}

static void removed(void *data, struct wl_registry *registry, uint32_t name) {}

int main(int argc, char **argv) {
  if (argc != 3)
    return 2;
  int width = atoi(argv[1]);
  int height = atoi(argv[2]);
  if (width <= 0 || height <= 0)
    return 2;
  struct wl_display *display = wl_display_connect(NULL);
  if (!display)
    return 1;
  struct wl_registry *registry = wl_display_get_registry(display);
  const struct wl_registry_listener listener = {global, removed};
  wl_registry_add_listener(registry, &listener, NULL);
  if (wl_display_roundtrip(display) < 0)
    return 4;
  if (!manager)
    return 3;
  struct zwlr_virtual_pointer_v1 *pointer = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(manager, NULL);
  char line[128], command[32];
  while (fgets(line, sizeof(line), stdin)) {
    int x = 0, y = 0;
    int n = sscanf(line, "%31s %d %d", command, &x, &y);
    if (n < 1)
      continue;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint32_t now = (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
    if (!strcmp(command, "move") && n >= 3)
      zwlr_virtual_pointer_v1_motion_absolute(pointer, now, x, y, width, height);
    else if (!strcmp(command, "down"))
      zwlr_virtual_pointer_v1_button(pointer, now, n >= 2 ? (uint32_t)x : 272, WL_POINTER_BUTTON_STATE_PRESSED);
    else if (!strcmp(command, "up"))
      zwlr_virtual_pointer_v1_button(pointer, now, n >= 2 ? (uint32_t)x : 272, WL_POINTER_BUTTON_STATE_RELEASED);
    else if (!strcmp(command, "wait") && n >= 2 && x > 0)
      usleep((useconds_t)x * 1000);
    else
      continue;
    zwlr_virtual_pointer_v1_frame(pointer);
    if (wl_display_roundtrip(display) < 0)
      return 4;
  }
  zwlr_virtual_pointer_v1_destroy(pointer);
  zwlr_virtual_pointer_manager_v1_destroy(manager);
  wl_registry_destroy(registry);
  wl_display_roundtrip(display);
  wl_display_disconnect(display);
  return 0;
}
