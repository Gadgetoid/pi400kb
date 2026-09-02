#include "hid-translate.h"

#include <sys/ioctl.h>
#include <linux/hidraw.h>
#include <linux/input.h>
#include <errno.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <dirent.h>
#include <limits.h>
#include <stdbool.h>

static int mouse_buttons;
static int mouse_dx;
static int mouse_dy;
static int mouse_wheel;
static int mouse_dirty;
static int mouse_buttons_sent = -1;
static struct hid_buf mouse_buf;

/* Returns 0 on success, 1 if host not ready (EAGAIN), -1 on other errors. */
int hid_write_best_effort(int fd, const void *buf, size_t len) {
    if (fd < 0 || buf == NULL || len == 0) {
        return -1;
    }
    ssize_t r = write(fd, buf, len);
    if (r < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 1;
        }
        return -1;
    }
    if ((size_t)r != len) {
        return 1;
    }
    return 0;
}

int hid_write_report_retry(int fd, const void *buf, size_t len) {
#ifndef NO_OUTPUT
    int i;

    if (fd < 0 || buf == NULL || len == 0) {
        return -1;
    }

    for (i = 0; i < 8; i++) {
        int r = hid_write_best_effort(fd, buf, len);
        if (r == 0) {
            return 0;
        }
        if (r < 0) {
            return -1;
        }
        usleep(2000);
    }
    return 1;
#else
    (void)fd;
    (void)buf;
    (void)len;
    return 0;
#endif
}

static int8_t clamp_s8(int v) {
    if (v > 127) return 127;
    if (v < -127) return -127;
    return (int8_t)v;
}

void mouse_translate_reset(void) {
    mouse_buttons = 0;
    mouse_dx = mouse_dy = mouse_wheel = 0;
    mouse_dirty = 0;
    mouse_buttons_sent = -1;
}

int mouse_translate_is_dirty(void) {
    return mouse_dirty;
}

void mouse_translate_fill_idle(struct hid_buf *buf) {
    if (buf == NULL) {
        return;
    }
    memset(buf->data, 0, MOUSE_HID_REPORT_SIZE);
    buf->report_id = 2;
}

void mouse_translate_send(int hid_fd, int enabled, int idle_pending) {
    int buttons = mouse_buttons & 0x07;

    if (!enabled) {
        mouse_translate_reset();
        return;
    }
    if (idle_pending) {
        return;
    }

    if (!mouse_dirty && buttons == mouse_buttons_sent && !mouse_dx && !mouse_dy &&
        !mouse_wheel) {
        return;
    }

#ifndef NO_OUTPUT
    if (hid_fd < 0) {
        return;
    }

    mouse_buf.report_id = 2;
    mouse_buf.data[0] = (unsigned char)buttons;
    mouse_buf.data[1] = (unsigned char)clamp_s8(mouse_dx);
    mouse_buf.data[2] = (unsigned char)clamp_s8(mouse_dy);
    mouse_buf.data[3] = (unsigned char)clamp_s8(mouse_wheel);

    if (hid_write_best_effort(hid_fd, (unsigned char *)&mouse_buf,
                              MOUSE_HID_REPORT_SIZE + 1) != 0) {
        return;
    }
#else
    (void)hid_fd;
#endif
    mouse_dx = mouse_dy = mouse_wheel = 0;
    mouse_dirty = 0;
    mouse_buttons_sent = buttons;
}

void mouse_translate_handle_evdev(int evdev_fd, int hid_fd, int enabled, int *idle_pending) {
    struct input_event ev;
    int idle = idle_pending ? *idle_pending : 0;

    if (evdev_fd < 0) {
        return;
    }

    while (read(evdev_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
        if (ev.type == EV_KEY) {
            int changed = 0;
            switch (ev.code) {
            case BTN_LEFT:
                if (ev.value) {
                    mouse_buttons |= 1;
                } else {
                    mouse_buttons &= ~1;
                }
                changed = 1;
                break;
            case BTN_RIGHT:
                if (ev.value) {
                    mouse_buttons |= 2;
                } else {
                    mouse_buttons &= ~2;
                }
                changed = 1;
                break;
            case BTN_MIDDLE:
                if (ev.value) {
                    mouse_buttons |= 4;
                } else {
                    mouse_buttons &= ~4;
                }
                changed = 1;
                break;
            default:
                break;
            }
            if (changed) {
                mouse_dirty = 1;
            }
        } else if (ev.type == EV_REL) {
            switch (ev.code) {
            case REL_X:
                mouse_dx += ev.value;
                mouse_dirty = 1;
                break;
            case REL_Y:
                mouse_dy += ev.value;
                mouse_dirty = 1;
                break;
            case REL_WHEEL:
            case REL_HWHEEL:
                mouse_wheel += ev.value;
                mouse_dirty = 1;
                break;
            case REL_WHEEL_HI_RES:
            case REL_HWHEEL_HI_RES:
                mouse_wheel += ev.value / 120;
                if (ev.value != 0) {
                    mouse_dirty = 1;
                }
                break;
            default:
                break;
            }
        } else if (ev.type == EV_SYN && ev.code == SYN_DROPPED) {
            mouse_translate_reset();
            idle = 1;
            if (idle_pending) {
                *idle_pending = 1;
            }
        } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
            mouse_translate_send(hid_fd, enabled, idle);
        }
    }

    if (mouse_dirty) {
        mouse_translate_send(hid_fd, enabled, idle);
    }
}

void mouse_translate_handle_hidraw(int hidraw_fd, int hid_fd) {
    int c = read(hidraw_fd, mouse_buf.data, MOUSE_HID_REPORT_SIZE);
    if (c == MOUSE_HID_REPORT_SIZE) {
#ifndef NO_OUTPUT
        if (hid_fd >= 0) {
            mouse_buf.report_id = 2;
            hid_write_best_effort(hid_fd, (unsigned char *)&mouse_buf,
                                  MOUSE_HID_REPORT_SIZE + 1);
        }
#else
        (void)hid_fd;
#endif
    }
}

void keyboard_translate_handle_hidraw(int keyboard_fd, keyboard_report_fn on_report) {
    unsigned char buf[64];

    if (keyboard_fd < 0 || on_report == NULL) {
        return;
    }

    while (1) {
        int c = read(keyboard_fd, buf, sizeof(buf));
        if (c < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            perror("keyboard read");
            break;
        }
        if (c == 0) {
            break;
        }

        unsigned char *data = buf;
        if (c == KEYBOARD_HID_REPORT_SIZE + 1) {
            data = buf + 1;
            c = KEYBOARD_HID_REPORT_SIZE;
        }

        if (c == KEYBOARD_HID_REPORT_SIZE) {
            on_report(data);
        }
    }
}

static bool input_path_is_keyboard(const char *path) {
    return strstr(path, "Keyboard") != NULL || strstr(path, "keyboard") != NULL ||
           strstr(path, "Pi_500") != NULL;
}

static bool input_device_matches_vidpid(const char *path, int16_t vid, int16_t pid) {
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    struct input_id id;
    bool match = false;

    if (fd < 0) {
        return false;
    }

    if (ioctl(fd, EVIOCGID, &id) == 0 && id.vendor == (unsigned short)vid &&
        id.product == (unsigned short)pid) {
        match = true;
    }

    close(fd);
    return match;
}

int discover_mouse_evdev(char *out, size_t outlen) {
    DIR *dir;
    struct dirent *ent;
    const char *by_id = "/dev/input/by-id";

    if (out == NULL || outlen == 0) {
        return -1;
    }

    if (access(MOUSE_DEV, R_OK) == 0) {
        snprintf(out, outlen, "%s", MOUSE_DEV);
        return 0;
    }

    dir = opendir(by_id);
    if (!dir) {
        return -1;
    }

    while ((ent = readdir(dir)) != NULL) {
        char path[PATH_MAX];

        if (strstr(ent->d_name, "event-mouse") == NULL) {
            continue;
        }

        snprintf(path, sizeof(path), "%s/%s", by_id, ent->d_name);
        if (input_path_is_keyboard(path)) {
            continue;
        }
        if (!input_device_matches_vidpid(path, MOUSE_VID, MOUSE_PID)) {
            continue;
        }

        snprintf(out, outlen, "%s", path);
        closedir(dir);
        return 0;
    }
    closedir(dir);

    /* Any non-keyboard event-mouse node (path baked in at build may be stale). */
    dir = opendir(by_id);
    if (!dir) {
        return -1;
    }

    while ((ent = readdir(dir)) != NULL) {
        char path[PATH_MAX];

        if (strstr(ent->d_name, "event-mouse") == NULL) {
            continue;
        }

        snprintf(path, sizeof(path), "%s/%s", by_id, ent->d_name);
        if (input_path_is_keyboard(path)) {
            continue;
        }
        if (access(path, R_OK) != 0) {
            continue;
        }

        snprintf(out, outlen, "%s", path);
        closedir(dir);
        return 0;
    }

    closedir(dir);
    return -1;
}

int find_hidraw_device(const char *device_type, int16_t vid, int16_t pid) {
    int fd;
    int ret;
    struct hidraw_devinfo hidinfo;
    char path[20];
    char phys[256];

    for (int x = 0; x < 16; x++) {
        sprintf(path, "/dev/hidraw%d", x);

        if ((fd = open(path, O_RDWR | O_NONBLOCK)) == -1) {
            continue;
        }

        ret = ioctl(fd, HIDIOCGRAWINFO, &hidinfo);
        if (ret < 0 || hidinfo.vendor != vid || hidinfo.product != pid) {
            close(fd);
            continue;
        }

        phys[0] = '\0';
        ioctl(fd, HIDIOCGRAWPHYS(sizeof(phys)), phys);

        if (strcmp(device_type, "mouse") == 0 && strstr(phys, "/input1") != NULL) {
            close(fd);
            continue;
        }
        if (strcmp(device_type, "keyboard") == 0 && strstr(phys, "/input1") != NULL) {
            close(fd);
            continue;
        }

        printf("Found %s at: %s (%s)\n", device_type, path, phys);
        return fd;
    }

    return -1;
}
