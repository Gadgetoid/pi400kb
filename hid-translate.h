#ifndef HID_TRANSLATE_H
#define HID_TRANSLATE_H

#include "gadget-hid.h"

#include <stddef.h>
#include <stdint.h>

int find_hidraw_device(const char *device_type, int16_t vid, int16_t pid);
int discover_mouse_evdev(char *out, size_t outlen);

void mouse_translate_reset(void);
void mouse_translate_send(int hid_fd, int enabled);
void mouse_translate_handle_evdev(int evdev_fd, int hid_fd, int enabled);
void mouse_translate_handle_hidraw(int hidraw_fd, int hid_fd, int enabled);

#endif
