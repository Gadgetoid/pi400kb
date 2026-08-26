#include "pi400.h"

#include "gadget-hid.h"

#include <sys/ioctl.h>
#include <linux/hidraw.h>
#include <linux/input.h>
#include <signal.h>
#include <errno.h>
#include <stdio.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <string.h>
#include <stdlib.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <stdbool.h>
#include <dirent.h>
#include <limits.h>
#include <linux/uinput.h>

#define EVIOC_GRAB 1
#define EVIOC_UNGRAB 0

int hid_output = -1;
volatile int running = 0;
volatile int grabbed = 0;
static char mouse_evdev_path[PATH_MAX];

int ret;
int keyboard_fd = -1;
int mouse_fd = -1;
int uinput_keyboard_fd = -1;
int uinput_mouse_fd = -1;
int has_mouse = 0;
#ifdef MOUSE_USE_EVDEV
int mouse_evdev = 1;
#else
int mouse_evdev = 0;
#endif
int mouse_buttons = 0;
int mouse_dx = 0;
int mouse_dy = 0;
int mouse_wheel = 0;
static int mouse_dirty = 0;
static int mouse_buttons_sent = -1;
static int hid_idle_pending = 0;
/* 1 = grab after keys-up, -1 = ungrab after keys-up */
static int pending_switch = 0;

static struct pollfd pollFd[2];
static int poll_count = 0;

struct hid_buf keyboard_buf;
struct hid_buf mouse_buf;

void printhex(unsigned char *buf, size_t len);
void ungrab_both(void);
void grab_both(void);
void send_empty_hid_reports_both(void);
static void drain_fd(int fd);
static void mouse_reset_pending_state(void);
static void try_send_idle_hid_reports(void);
static void reset_hid_forwarding_state(void);
#ifndef NO_OUTPUT
static int try_open_hidg0(void);
#endif
static void inject_local_releases(void);

/* Returns 0 on success, 1 if host not ready (EAGAIN), -1 on other errors. */
static int hid_write_best_effort(int fd, const void *buf, size_t len) {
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

void signal_handler(int dummy) {
    (void)dummy;
    running = 0;
}

bool modprobe_libcomposite() {
    pid_t pid;

    pid = fork();

    if (pid < 0) return false;
    if (pid == 0) {
        char* const argv[] = {"modprobe", "libcomposite", NULL};
        execv("/usr/sbin/modprobe", argv);
        exit(0);
    }
    waitpid(pid, NULL, 0);
    return true;
}

bool trigger_hook() {
    char buf[4096];
    snprintf(buf, sizeof(buf), "%s %u", HOOK_PATH, grabbed ? 1u : 0u);
    system(buf);
    return true;
}

static int8_t clamp_s8(int v) {
    if (v > 127) return 127;
    if (v < -127) return -127;
    return (int8_t)v;
}

static void setup_poll_fds(void) {
    poll_count = 0;

    if (keyboard_fd > -1) {
        pollFd[poll_count].fd = keyboard_fd;
        pollFd[poll_count].events = POLLIN;
        pollFd[poll_count].revents = 0;
        poll_count++;
    }

    if (grabbed && has_mouse) {
        int mouse_poll_fd = mouse_evdev ? uinput_mouse_fd : mouse_fd;
        if (mouse_poll_fd > -1) {
            pollFd[poll_count].fd = mouse_poll_fd;
            pollFd[poll_count].events = POLLIN;
            pollFd[poll_count].revents = 0;
            poll_count++;
        }
    }
}

static void drain_fd(int fd) {
    unsigned char buf[sizeof(struct input_event) * 64];
    int loops = 0;

    if (fd < 0) {
        return;
    }

    while (loops++ < 256) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n <= 0) {
            break;
        }
    }
}

static void mouse_reset_pending_state(void) {
    mouse_buttons = 0;
    mouse_dx = mouse_dy = mouse_wheel = 0;
    mouse_dirty = 0;
    mouse_buttons_sent = -1;
}

static int write_hid_report_retry(const void *buf, size_t len) {
#ifndef NO_OUTPUT
    int i;

    if (hid_output < 0 || buf == NULL || len == 0) {
        return -1;
    }

    for (i = 0; i < 8; i++) {
        int r = hid_write_best_effort(hid_output, buf, len);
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
    (void)buf;
    (void)len;
    return 0;
#endif
}

static void try_send_idle_hid_reports(void) {
    int ok = 1;

    if (!hid_idle_pending) {
        return;
    }

    mouse_reset_pending_state();
    memset(keyboard_buf.data, 0, KEYBOARD_HID_REPORT_SIZE);
    keyboard_buf.report_id = 1;
    memset(mouse_buf.data, 0, MOUSE_HID_REPORT_SIZE);
    mouse_buf.report_id = 2;

#ifndef NO_OUTPUT
    if (hid_output < 0) {
        return;
    }

    if (keyboard_fd > -1) {
        if (write_hid_report_retry((unsigned char *)&keyboard_buf,
                                   KEYBOARD_HID_REPORT_SIZE + 1) != 0) {
            ok = 0;
        }
    }

    if (has_mouse) {
        if (write_hid_report_retry((unsigned char *)&mouse_buf,
                                   MOUSE_HID_REPORT_SIZE + 1) != 0) {
            ok = 0;
        } else {
            write_hid_report_retry((unsigned char *)&mouse_buf,
                                   MOUSE_HID_REPORT_SIZE + 1);
        }
    }
#endif

    mouse_reset_pending_state();
    if (ok) {
        hid_idle_pending = 0;
    }
}

static void reset_hid_forwarding_state(void) {
    drain_fd(uinput_keyboard_fd);
    drain_fd(uinput_mouse_fd);
    if (has_mouse && !mouse_evdev) {
        drain_fd(mouse_fd);
    }

    mouse_reset_pending_state();
    hid_idle_pending = 1;
    try_send_idle_hid_reports();
}

void send_mouse_hid_report(void) {
    int buttons = mouse_buttons & 0x07;

    if (!has_mouse || !grabbed) {
        mouse_reset_pending_state();
        return;
    }
    if (hid_idle_pending) {
        return;
    }

    if (!mouse_dirty && buttons == mouse_buttons_sent && !mouse_dx && !mouse_dy &&
        !mouse_wheel) {
        return;
    }

#ifndef NO_OUTPUT
    if (hid_output < 0) {
        return;
    }

    mouse_buf.report_id = 2;
    mouse_buf.data[0] = (unsigned char)buttons;
    mouse_buf.data[1] = (unsigned char)clamp_s8(mouse_dx);
    mouse_buf.data[2] = (unsigned char)clamp_s8(mouse_dy);
    mouse_buf.data[3] = (unsigned char)clamp_s8(mouse_wheel);

    if (hid_write_best_effort(hid_output, (unsigned char *)&mouse_buf,
                              MOUSE_HID_REPORT_SIZE + 1) != 0) {
        return;
    }
#endif
    mouse_dx = mouse_dy = mouse_wheel = 0;
    mouse_dirty = 0;
    mouse_buttons_sent = buttons;
}

void handle_mouse_evdev(void) {
    struct input_event ev;
    int mouse_poll_fd = uinput_mouse_fd > -1 ? uinput_mouse_fd : -1;

    if (mouse_poll_fd < 0) {
        return;
    }

    while (read(mouse_poll_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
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
            mouse_reset_pending_state();
            hid_idle_pending = 1;
        } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
            send_mouse_hid_report();
        }
    }

    if (mouse_dirty) {
        send_mouse_hid_report();
    }
}


static bool keyboard_keys_empty(const unsigned char *data) {
    int i;
    for (i = 2; i < KEYBOARD_HID_REPORT_SIZE; i++) {
        if (data[i] != 0) {
            return false;
        }
    }
    return true;
}

static bool keyboard_report_idle(const unsigned char *data) {
    return data[0] == 0 && keyboard_keys_empty(data);
}

static bool is_toggle_combo(const unsigned char *data) {
    return data[0] == 0x09 && keyboard_keys_empty(data);
}

static bool is_exit_combo(const unsigned char *data) {
    return data[0] == 0x0b && keyboard_keys_empty(data);
}

static void process_keyboard_report(unsigned char *data) {
    memcpy(keyboard_buf.data, data, KEYBOARD_HID_REPORT_SIZE);

    if (is_exit_combo(data)) {
        running = 0;
        return;
    }

    /* Wait for a full keys-up before grab/ungrab so local Super/Ctrl cannot stick,
     * and never forward the toggle combo to the host (Ctrl+Cmd on a Mac). */
    if (is_toggle_combo(data) && pending_switch == 0) {
        pending_switch = grabbed ? -1 : 1;
        hid_idle_pending = 1;
        try_send_idle_hid_reports();
        return;
    }

    if (pending_switch != 0 && keyboard_report_idle(data)) {
        int action = pending_switch;
        pending_switch = 0;
        if (action > 0) {
            grab_both();
        } else {
            ungrab_both();
        }
        return;
    }

    if (pending_switch != 0) {
        return;
    }

#ifndef NO_OUTPUT
    if (grabbed && hid_output >= 0) {
        hid_write_best_effort(hid_output, (unsigned char *)&keyboard_buf, KEYBOARD_HID_REPORT_SIZE + 1);
    }
#endif
}


void handle_keyboard_hidraw(void) {
    unsigned char buf[64];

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
            process_keyboard_report(data);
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

static int discover_mouse_evdev(char *out, size_t outlen) {
    DIR *dir;
    struct dirent *ent;
    const char *by_id = "/dev/input/by-id";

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

int find_hidraw_device(char *device_type, int16_t vid, int16_t pid) {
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

int grab(char *dev) {
    printf("Grabbing: %s\n", dev);
    int fd = open(dev, O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        perror("grab open");
        return -1;
    }
    ioctl(fd, EVIOCGRAB, EVIOC_UNGRAB);
    drain_fd(fd);
    ioctl(fd, EVIOCGRAB, EVIOC_GRAB);
    drain_fd(fd);
    return fd;
}

void ungrab(int fd) {
    if (fd < 0) return;
    ioctl(fd, EVIOCGRAB, EVIOC_UNGRAB);
    close(fd);
}

void printhex(unsigned char *buf, size_t len) {
    for (size_t x = 0; x < len; x++) {
        printf("%x ", buf[x]);
    }
    printf("\n");
}

static void uinput_emit(int fd, int type, int code, int value) {
    struct input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = (unsigned short)type;
    ev.code = (unsigned short)code;
    ev.value = value;
    write(fd, &ev, sizeof(ev));
}

static void inject_local_releases(void) {
    static const int codes[] = {
        KEY_LEFTCTRL, KEY_RIGHTCTRL, KEY_LEFTSHIFT, KEY_RIGHTSHIFT,
        KEY_LEFTALT, KEY_RIGHTALT, KEY_LEFTMETA, KEY_RIGHTMETA,
        BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA,
        BTN_FORWARD, BTN_BACK
    };
    struct uinput_setup setup;
    size_t i;
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        fd = open("/dev/input/uinput", O_WRONLY | O_NONBLOCK);
    }
    if (fd < 0) {
        return;
    }

    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_EVBIT, EV_SYN);
    for (i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
        ioctl(fd, UI_SET_KEYBIT, codes[i]);
    }

    memset(&setup, 0, sizeof(setup));
    snprintf(setup.name, UINPUT_MAX_NAME_SIZE, "pi400kb-reset");
    setup.id.bustype = BUS_USB;
    setup.id.vendor = 0x1209;
    setup.id.product = 0x4000;
    if (ioctl(fd, UI_DEV_SETUP, &setup) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        close(fd);
        return;
    }
    usleep(20000);

    for (i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
        uinput_emit(fd, EV_KEY, codes[i], 0);
    }
    uinput_emit(fd, EV_SYN, SYN_REPORT, 0);
    usleep(20000);

    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
}

void ungrab_both() {
    printf("Releasing Keyboard and/or Mouse\n");

    hid_idle_pending = 1;
    try_send_idle_hid_reports();

    if (uinput_keyboard_fd > -1) {
        ungrab(uinput_keyboard_fd);
        uinput_keyboard_fd = -1;
    }

    if (uinput_mouse_fd > -1) {
        ungrab(uinput_mouse_fd);
        uinput_mouse_fd = -1;
    }

    grabbed = 0;
    mouse_reset_pending_state();
    inject_local_releases();
    setup_poll_fds();
    trigger_hook();

    hid_idle_pending = 1;
    try_send_idle_hid_reports();
}

void grab_both() {
    printf("Grabbing Keyboard and/or Mouse\n");

    hid_idle_pending = 1;
    try_send_idle_hid_reports();

    if (keyboard_fd > -1) {
        uinput_keyboard_fd = grab(KEYBOARD_DEV);
    }

    if (has_mouse && mouse_evdev) {
        uinput_mouse_fd = grab(mouse_evdev_path);
    }

    if (uinput_keyboard_fd > -1 || uinput_mouse_fd > -1) {
        grabbed = 1;
    }

    reset_hid_forwarding_state();
    setup_poll_fds();
    trigger_hook();
}

void send_empty_hid_reports_both() {
    hid_idle_pending = 1;
    try_send_idle_hid_reports();
}

#ifndef NO_OUTPUT
static int try_open_hidg0(void) {
    int fd = open("/dev/hidg0", O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        return -1;
    }

    if (hid_output < 0) {
        static int announced = 0;
        if (!announced) {
            printf("USB HID gadget ready (/dev/hidg0)\n");
            announced = 1;
        }
    } else if (hid_output != fd) {
        close(hid_output);
    }

    hid_output = fd;
    return 0;
}
#endif

int main() {
    modprobe_libcomposite();

    keyboard_buf.report_id = 1;
    mouse_buf.report_id = 2;

    keyboard_fd = find_hidraw_device("keyboard", KEYBOARD_VID, KEYBOARD_PID);
    if (keyboard_fd == -1) {
        printf("Failed to open keyboard device\n");
    }

#ifdef MOUSE_USE_EVDEV
    mouse_evdev_path[0] = '\0';
    if (discover_mouse_evdev(mouse_evdev_path, sizeof(mouse_evdev_path)) == 0) {
        has_mouse = 1;
        mouse_evdev = 1;
        printf("Mouse: evdev via %s\n", mouse_evdev_path);
    } else {
        printf("No evdev mouse at %s (will try hidraw)\n", MOUSE_DEV);
    }
#endif
    if (!has_mouse) {
        mouse_fd = find_hidraw_device("mouse", MOUSE_VID, MOUSE_PID);
        if (mouse_fd == -1) {
            printf("Failed to open mouse device (hidraw)\n");
        } else {
            has_mouse = 1;
            mouse_evdev = 0;
            printf("Mouse: hidraw passthrough (limited; prefer evdev)\n");
        }
    }

    if (!has_mouse && keyboard_fd == -1) {
        printf("No devices to forward, bailing out!\n");
        return 1;
    }

#ifndef NO_OUTPUT
    ret = initUSB();
    if (ret != USBG_SUCCESS && ret != USBG_ERROR_EXIST) {
        return 1;
    }
#endif

    grab_both();

    printf("Running...\n");
    running = 1;
    signal(SIGINT, signal_handler);

#ifndef NO_OUTPUT
    try_open_hidg0();
    if (hid_output < 0) {
        printf("Waiting for USB host (plug Pi USB-C into your Mac)...\n");
    }
#endif

    setup_poll_fds();

    while (running) {
#ifndef NO_OUTPUT
        if (hid_output < 0) {
            try_open_hidg0();
            if (hid_output >= 0) {
                hid_idle_pending = 1;
            } else {
                usleep(500000);
            }
        }
        try_send_idle_hid_reports();
        if (grabbed && has_mouse && mouse_dirty && !hid_idle_pending) {
            send_mouse_hid_report();
        }
#endif

        if (poll_count == 0) {
            usleep(10000);
            continue;
        }

        int poll_ret = poll(pollFd, poll_count, hid_idle_pending ? 10 : -1);
        if (poll_ret < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("poll");
            break;
        }
        if (poll_ret == 0) {
            continue;
        }

        for (int i = 0; i < poll_count; i++) {
            if (!(pollFd[i].revents & POLLIN)) {
                continue;
            }

            if (keyboard_fd > -1 && pollFd[i].fd == keyboard_fd) {
                handle_keyboard_hidraw();
                if (!running) {
                    break;
                }
                continue;
            }

            if (grabbed && has_mouse) {
                int mouse_poll_fd = mouse_evdev ? uinput_mouse_fd : mouse_fd;
                if (mouse_poll_fd > -1 && pollFd[i].fd == mouse_poll_fd) {
                    if (mouse_evdev) {
                        handle_mouse_evdev();
                    } else {
                        int c = read(mouse_fd, mouse_buf.data, MOUSE_HID_REPORT_SIZE);
                        if (c == MOUSE_HID_REPORT_SIZE) {
#ifndef NO_OUTPUT
                            if (hid_output >= 0) {
                                mouse_buf.report_id = 2;
                                hid_write_best_effort(hid_output, (unsigned char *)&mouse_buf, MOUSE_HID_REPORT_SIZE + 1);
                            }
#endif
                        }
                    }
                }
            }
        }
    }

    ungrab_both();
    send_empty_hid_reports_both();

#ifndef NO_OUTPUT
    printf("Cleanup USB\n");
    cleanupUSB();
#endif

    return 0;
}
