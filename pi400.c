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

#define EVIOC_GRAB 1
#define EVIOC_UNGRAB 0

int hid_output;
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

struct hid_buf keyboard_buf;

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

int grab(char *dev) {
    printf("Grabbing: %s\n", dev);
    int fd = open(dev, O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        perror("grab open");
        return -1;
    }
    ioctl(fd, EVIOCGRAB, EVIOC_UNGRAB);
    usleep(500000);
    ioctl(fd, EVIOCGRAB, EVIOC_GRAB);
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

void ungrab_both() {
    printf("Releasing Keyboard and/or Mouse\n");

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
    trigger_hook();
}

void grab_both() {
    printf("Grabbing Keyboard and/or Mouse\n");

    if (keyboard_fd > -1) {
        uinput_keyboard_fd = grab(KEYBOARD_DEV);
    }

    if (has_mouse && mouse_evdev) {
        uinput_mouse_fd = grab(mouse_evdev_path);
    } else if (has_mouse) {
        uinput_mouse_fd = grab(MOUSE_DEV);
    }

    if (uinput_keyboard_fd > -1 || uinput_mouse_fd > -1) {
        grabbed = 1;
    }

    trigger_hook();
}

void send_empty_hid_reports_both() {
    if (keyboard_fd > -1) {
#ifndef NO_OUTPUT
        memset(keyboard_buf.data, 0, KEYBOARD_HID_REPORT_SIZE);
        write(hid_output, (unsigned char *)&keyboard_buf, KEYBOARD_HID_REPORT_SIZE + 1);
#endif
    }

    if (has_mouse) {
#ifndef NO_OUTPUT
        struct hid_buf idle_mouse;
        memset(idle_mouse.data, 0, MOUSE_HID_REPORT_SIZE);
        idle_mouse.report_id = 2;
        write(hid_output, (unsigned char *)&idle_mouse, MOUSE_HID_REPORT_SIZE + 1);
#endif
    }
}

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
            printf("Failed to open mouse device\n");
        } else {
            has_mouse = 1;
            mouse_evdev = 0;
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

#ifndef NO_OUTPUT
    do {
        hid_output = open("/dev/hidg0", O_WRONLY | O_NDELAY);
    } while (hid_output == -1 && errno == EINTR);

    if (hid_output == -1) {
        printf("Error opening /dev/hidg0 for writing.\n");
        return 1;
    }
#endif

    printf("Running...\n");
    running = 1;
    signal(SIGINT, signal_handler);

    struct pollfd pollFd[2];
    int poll_count = 0;

    if (keyboard_fd > -1) {
        pollFd[poll_count].fd = keyboard_fd;
        pollFd[poll_count].events = POLLIN;
        poll_count++;
    }

    if (has_mouse) {
        int mouse_poll_fd = mouse_evdev ? uinput_mouse_fd : mouse_fd;
        if (mouse_poll_fd > -1) {
            pollFd[poll_count].fd = mouse_poll_fd;
            pollFd[poll_count].events = POLLIN;
            poll_count++;
        }
    }

    while (running) {
        if (poll_count == 0) {
            usleep(10000);
            continue;
        }

        poll(pollFd, poll_count, -1);

        if (keyboard_fd > -1) {
            int c = read(keyboard_fd, keyboard_buf.data, KEYBOARD_HID_REPORT_SIZE);

            if (c == KEYBOARD_HID_REPORT_SIZE) {
                printf("K:");
                printhex(keyboard_buf.data, KEYBOARD_HID_REPORT_SIZE);

#ifndef NO_OUTPUT
                if (grabbed) {
                    write(hid_output, (unsigned char *)&keyboard_buf, KEYBOARD_HID_REPORT_SIZE + 1);
                    usleep(1000);
                }
#endif

                if (keyboard_buf.data[0] == 0x09) {
                    if (grabbed) {
                        ungrab_both();
                        send_empty_hid_reports_both();
                    } else {
                        grab_both();
                    }
                }
                if (keyboard_buf.data[0] == 0x0b) {
                    running = 0;
                    break;
                }
            }
        }

        if (has_mouse) {
            if (mouse_evdev) {
                mouse_translate_handle_evdev(uinput_mouse_fd, hid_output, grabbed);
            } else if (mouse_fd > -1) {
                mouse_translate_handle_hidraw(mouse_fd, hid_output, grabbed);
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
