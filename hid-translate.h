#ifndef HID_TRANSLATE_H
#define HID_TRANSLATE_H

#include "gadget-hid.h"

#include <stddef.h>
#include <stdint.h>

int hid_write_best_effort(int fd, const void *buf, size_t len);
int hid_write_report_retry(int fd, const void *buf, size_t len);

int find_hidraw_device(const char *device_type, int16_t vid, int16_t pid);
int discover_mouse_evdev(char *out, size_t outlen);

void mouse_translate_reset(void);
int mouse_translate_is_dirty(void);
void mouse_translate_fill_idle(struct hid_buf *buf);
void mouse_translate_send(int hid_fd, int enabled, int idle_pending);
void mouse_translate_handle_evdev(int evdev_fd, int hid_fd, int enabled, int *idle_pending);
void mouse_translate_handle_hidraw(int hidraw_fd, int hid_fd);

typedef void (*keyboard_report_fn)(unsigned char *data);
void keyboard_translate_handle_hidraw(int keyboard_fd, keyboard_report_fn on_report);

#endif
