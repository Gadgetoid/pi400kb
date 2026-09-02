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
static struct hid_buf mouse_buf;

static void printhex(unsigned char *buf, size_t len) {
    for (size_t x = 0; x < len; x++) {
        printf("%x ", buf[x]);
    }
    printf("\n");
}

static int8_t clamp_s8(int v) {
    if (v > 127) return 127;
    if (v < -127) return -127;
    return (int8_t)v;
}

void mouse_translate_reset(void) {
    mouse_buttons = 0;
    mouse_dx = mouse_dy = mouse_wheel = 0;
}

void mouse_translate_send(int hid_fd, int enabled) {
#ifndef NO_OUTPUT
    if (!enabled || hid_fd < 0) {
        mouse_dx = mouse_dy = mouse_wheel = 0;
        return;
    }

    mouse_buf.report_id = 2;
    mouse_buf.data[0] = (unsigned char)(mouse_buttons & 0x07);
    mouse_buf.data[1] = (unsigned char)clamp_s8(mouse_dx);
    mouse_buf.data[2] = (unsigned char)clamp_s8(mouse_dy);
    mouse_buf.data[3] = (unsigned char)clamp_s8(mouse_wheel);

    if (mouse_buf.data[0] || mouse_buf.data[1] || mouse_buf.data[2] || mouse_buf.data[3]) {
        printf("M:");
        printhex(mouse_buf.data, MOUSE_HID_REPORT_SIZE);
        write(hid_fd, (unsigned char *)&mouse_buf, MOUSE_HID_REPORT_SIZE + 1);
        usleep(1000);
    }
#else
    (void)hid_fd;
    (void)enabled;
#endif
    mouse_dx = mouse_dy = mouse_wheel = 0;
}

void mouse_translate_handle_evdev(int evdev_fd, int hid_fd, int enabled) {
    struct input_event ev;

    if (evdev_fd < 0) {
        return;
    }

    while (read(evdev_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
        if (ev.type == EV_KEY) {
            switch (ev.code) {
            case BTN_LEFT:
                if (ev.value) mouse_buttons |= 1; else mouse_buttons &= ~1;
                break;
            case BTN_RIGHT:
                if (ev.value) mouse_buttons |= 2; else mouse_buttons &= ~2;
                break;
            case BTN_MIDDLE:
                if (ev.value) mouse_buttons |= 4; else mouse_buttons &= ~4;
                break;
            default:
                break;
            }
        } else if (ev.type == EV_REL) {
            switch (ev.code) {
            case REL_X:
                mouse_dx += ev.value;
                break;
            case REL_Y:
                mouse_dy += ev.value;
                break;
            case REL_WHEEL:
            case REL_HWHEEL:
                mouse_wheel += ev.value;
                break;
            case REL_WHEEL_HI_RES:
            case REL_HWHEEL_HI_RES:
                mouse_wheel += ev.value / 120;
                break;
            default:
                break;
            }
        } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
            mouse_translate_send(hid_fd, enabled);
        }
    }
}

void mouse_translate_handle_hidraw(int hidraw_fd, int hid_fd, int enabled) {
    int c = read(hidraw_fd, mouse_buf.data, MOUSE_HID_REPORT_SIZE);
    if (c == MOUSE_HID_REPORT_SIZE) {
        printf("M:");
        printhex(mouse_buf.data, MOUSE_HID_REPORT_SIZE);
#ifndef NO_OUTPUT
        if (enabled && hid_fd >= 0) {
            mouse_buf.report_id = 2;
            write(hid_fd, (unsigned char *)&mouse_buf, MOUSE_HID_REPORT_SIZE + 1);
            usleep(1000);
        }
#else
        (void)hid_fd;
        (void)enabled;
#endif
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
