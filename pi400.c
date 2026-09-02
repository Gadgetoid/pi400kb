#include "pi400.h"

#include "gadget-hid.h"
#include "hid-translate.h"

#include <sys/ioctl.h>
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
static int hid_idle_pending = 0;
/* 1 = grab after keys-up, -1 = ungrab after keys-up */
static int pending_switch = 0;

static struct pollfd pollFd[2];
static int poll_count = 0;

struct hid_buf keyboard_buf;

void printhex(unsigned char *buf, size_t len);
void ungrab_both(void);
void grab_both(void);
void send_empty_hid_reports_both(void);
static void drain_fd(int fd);
static void try_send_idle_hid_reports(void);
static void reset_hid_forwarding_state(void);
#ifndef NO_OUTPUT
static int try_open_hidg0(void);
#endif
static void inject_local_releases(void);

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

static void try_send_idle_hid_reports(void) {
    struct hid_buf idle_mouse;
    int ok = 1;

    if (!hid_idle_pending) {
        return;
    }

    mouse_translate_reset();
    memset(keyboard_buf.data, 0, KEYBOARD_HID_REPORT_SIZE);
    keyboard_buf.report_id = 1;
    mouse_translate_fill_idle(&idle_mouse);

#ifndef NO_OUTPUT
    if (hid_output < 0) {
        return;
    }

    if (keyboard_fd > -1) {
        if (hid_write_report_retry(hid_output, (unsigned char *)&keyboard_buf,
                                   KEYBOARD_HID_REPORT_SIZE + 1) != 0) {
            ok = 0;
        }
    }

    if (has_mouse) {
        if (hid_write_report_retry(hid_output, (unsigned char *)&idle_mouse,
                                   MOUSE_HID_REPORT_SIZE + 1) != 0) {
            ok = 0;
        } else {
            hid_write_report_retry(hid_output, (unsigned char *)&idle_mouse,
                                   MOUSE_HID_REPORT_SIZE + 1);
        }
    }
#endif

    mouse_translate_reset();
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

    mouse_translate_reset();
    hid_idle_pending = 1;
    try_send_idle_hid_reports();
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
    mouse_translate_reset();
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
        if (grabbed && has_mouse && mouse_translate_is_dirty() && !hid_idle_pending) {
            mouse_translate_send(hid_output, 1, 0);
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
                keyboard_translate_handle_hidraw(keyboard_fd, process_keyboard_report);
                if (!running) {
                    break;
                }
                continue;
            }

            if (grabbed && has_mouse) {
                int mouse_poll_fd = mouse_evdev ? uinput_mouse_fd : mouse_fd;
                if (mouse_poll_fd > -1 && pollFd[i].fd == mouse_poll_fd) {
                    if (mouse_evdev) {
                        mouse_translate_handle_evdev(uinput_mouse_fd, hid_output,
                                                     1, &hid_idle_pending);
                    } else {
                        mouse_translate_handle_hidraw(mouse_fd, hid_output);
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
