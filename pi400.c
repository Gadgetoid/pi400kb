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
#include <getopt.h>
#include <sys/types.h>
#include <sys/wait.h>

#define EVIOC_GRAB 1
#define EVIOC_UNGRAB 0

int hid_output = -1;
volatile sig_atomic_t running = 0;
volatile int grabbed = 0;
static bool verbose = false; /* --verbose: log raw HID reports (contains every keystroke) */

int ret;
int keyboard_fd = -1;
int mouse_fd = -1;
int uinput_keyboard_fd = -1;
int uinput_mouse_fd = -1;
struct hid_buf keyboard_buf;
struct hid_buf mouse_buf;

void signal_handler(int dummy) {
    running = 0;
}

static bool modprobe_module(char *module) {
    pid_t pid;
    int status;

    pid = fork();

    if (pid < 0) return false;
    if (pid == 0) {
        char* const argv[] = {"modprobe", module, NULL};
        execv("/usr/sbin/modprobe", argv);
        _exit(127);
    }
    while (waitpid(pid, &status, 0) == -1) {
        if (errno != EINTR) return false;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool modprobe_libcomposite() {
    return modprobe_module("libcomposite");
}

bool trigger_hook() {
    char buf[4096];
    snprintf(buf, sizeof(buf), "%s %u", HOOK_PATH, grabbed ? 1u : 0u);
    int status = system(buf);
    return status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

int find_hidraw_device(char *device_type, int16_t vid, int16_t pid) {
    int fd;
    int ret;
    struct hidraw_devinfo hidinfo;
    char path[20];

    for(int x = 0; x < 16; x++){
        sprintf(path, "/dev/hidraw%d", x);

        if ((fd = open(path, O_RDWR | O_NONBLOCK)) == -1) {
            continue;
        }

        ret = ioctl(fd, HIDIOCGRAWINFO, &hidinfo);

        if(ret == 0 && hidinfo.vendor == vid && hidinfo.product == pid) {
            printf("Found %s at: %s\n", device_type, path);
            return fd;
        }

        close(fd);
    }

    return -1;
}

int grab(char *dev) {
    printf("Grabbing: %s\n", dev);
    int fd = open(dev, O_RDONLY);
    ioctl(fd, EVIOCGRAB, EVIOC_UNGRAB);
    usleep(500000);
    ioctl(fd, EVIOCGRAB, EVIOC_GRAB);
    return fd;
}

void ungrab(int fd) {
    ioctl(fd, EVIOCGRAB, EVIOC_UNGRAB);
    close(fd);
}

void printhex(unsigned char *buf, size_t len) {
    for(int x = 0; x < len; x++)
    {
        printf("%x ", buf[x]);
    }
    printf("\n");
}

void ungrab_both() {
    printf("Releasing Keyboard and/or Mouse\n");

    if(uinput_keyboard_fd > -1) {
        ungrab(uinput_keyboard_fd);
        uinput_keyboard_fd = -1;
    }

    if(uinput_mouse_fd > -1) {
        ungrab(uinput_mouse_fd);
        uinput_mouse_fd = -1;
    }

    grabbed = 0;

    trigger_hook();
}

void grab_both() {
    printf("Grabbing Keyboard and/or Mouse\n");

    if(keyboard_fd > -1) {
        uinput_keyboard_fd = grab(KEYBOARD_DEV);
    }

    if(mouse_fd > -1) {
        uinput_mouse_fd = grab(MOUSE_DEV);
    }

    if (uinput_keyboard_fd > -1 || uinput_mouse_fd > -1) {
        grabbed = 1;
    }

    trigger_hook();
}

void send_empty_hid_reports_both() {
    if(keyboard_fd > -1) {
#ifndef NO_OUTPUT
        memset(keyboard_buf.data, 0, KEYBOARD_HID_REPORT_SIZE);
        write(hid_output, (unsigned char *)&keyboard_buf, KEYBOARD_HID_REPORT_SIZE + 1);
#endif
    }

    if(mouse_fd > -1) {
#ifndef NO_OUTPUT
        memset(mouse_buf.data, 0, MOUSE_HID_REPORT_SIZE);
        write(hid_output, (unsigned char *)&mouse_buf, MOUSE_HID_REPORT_SIZE + 1);
#endif
    }
}

static void usage(FILE *stream, const char *program) {
    fprintf(stream, "Usage: %s [--network[=ncm|ecm]] [-v|--verbose] [-h|--help]\n", program);
    fprintf(stream, "  --network[=ncm|ecm]  Enable USB networking (default: ncm)\n");
    fprintf(stream, "  -v, --verbose        Log raw key/mouse reports (WARNING: records everything typed)\n");
    fprintf(stream, "  -h, --help          Show this help\n");
}

int main(int argc, char **argv) {
    int net_mode = NET_NONE;
    int exit_status = 0;
    int option;
    bool did_grab = false;
    const struct option options[] = {
        {"network", optional_argument, NULL, 1000},
        {"verbose", no_argument, NULL, 'v'},
        {"help", no_argument, NULL, 'h'},
        {NULL, 0, NULL, 0}
    };

    opterr = 0;
    while ((option = getopt_long(argc, argv, "vh", options, NULL)) != -1) {
        switch (option) {
        case 1000:
            if (!optarg || strcmp(optarg, "ncm") == 0) {
                net_mode = NET_NCM;
            } else if (strcmp(optarg, "ecm") == 0) {
                net_mode = NET_ECM;
            } else {
                usage(stderr, argv[0]);
                return 2;
            }
            break;
        case 'v':
            verbose = true;
            break;
        case 'h':
            usage(stdout, argv[0]);
            return 0;
        default:
            usage(stderr, argv[0]);
            return 2;
        }
    }
    if (optind != argc) {
        usage(stderr, argv[0]);
        return 2;
    }

    struct sigaction action = {0};
    action.sa_handler = signal_handler;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    running = 1;
    if (sigaction(SIGINT, &action, NULL) == -1 ||
            sigaction(SIGTERM, &action, NULL) == -1) {
        printf("Failed to install signal handlers: %s\n", strerror(errno));
        return 1;
    }

    if (!modprobe_libcomposite()) {
        printf("Failed to load libcomposite\n");
        return running ? 1 : 0;
    }
    if (net_mode != NET_NONE &&
            !modprobe_module(net_mode == NET_NCM ? "usb_f_ncm" : "usb_f_ecm")) {
        printf("Failed to load USB network module\n");
        return running ? 1 : 0;
    }
    if (!running) return 0;

    keyboard_buf.report_id = 1;
    mouse_buf.report_id = 2;

    keyboard_fd = find_hidraw_device("keyboard", KEYBOARD_VID, KEYBOARD_PID);
    if(keyboard_fd == -1) {
        printf("Failed to open keyboard device\n");
    }

    mouse_fd = find_hidraw_device("mouse", MOUSE_VID, MOUSE_PID);
    if(mouse_fd == -1) {
        printf("Failed to open mouse device\n");
    }

    if(mouse_fd == -1 && keyboard_fd == -1) {
        printf("No devices to forward, bailing out!\n");
        exit_status = 1;
        goto cleanup;
    }
    if (!running) goto cleanup;

#ifndef NO_OUTPUT
    ret = initUSB(net_mode);
    if(ret != USBG_SUCCESS) {
        exit_status = 1;
        goto cleanup;
    }
#else
    printf("USB output disabled; requested mode: %s, host/dev MACs not used\n",
            net_mode == NET_NONE ? "HID only" :
            net_mode == NET_NCM ? "HID+NCM" : "HID+ECM");
#endif
    if (!running) goto cleanup;

    grab_both();
    did_grab = true;
    if (!running) goto cleanup;

#ifndef NO_OUTPUT
    do {
        hid_output = open("/dev/hidg0", O_WRONLY | O_NDELAY);
    } while (hid_output == -1 && errno == EINTR && running);

    if (hid_output == -1){
        if (running) {
            printf("Error opening /dev/hidg0 for writing.\n");
            exit_status = 1;
        }
        goto cleanup;
    }
#endif

    printf("Running...\n");

    struct pollfd pollFd[2];
    pollFd[0].fd = keyboard_fd;
    pollFd[0].events = POLLIN;
    pollFd[1].fd = mouse_fd;
    pollFd[1].events = POLLIN;

    while (running){
        /* A timeout also covers a stop signal arriving just before poll(). */
        int poll_ret = poll(pollFd, 2, 500);
        if (poll_ret == -1) {
            if (errno == EINTR) continue;
            printf("Error polling input devices: %s\n", strerror(errno));
            exit_status = 1;
            break;
        }
        if (!running) break;
        if (poll_ret == 0) continue;

        if (mouse_fd > -1 && (pollFd[1].revents & (POLLHUP | POLLERR | POLLNVAL))) {
            printf("Mouse disconnected; continuing with keyboard only\n");
            if (uinput_mouse_fd > -1) {
                ungrab(uinput_mouse_fd);
                uinput_mouse_fd = -1;
            }
            close(mouse_fd);
            mouse_fd = -1;
            pollFd[1].fd = -1;
        }
        if (keyboard_fd > -1 && (pollFd[0].revents & (POLLHUP | POLLERR | POLLNVAL))) {
            printf("Keyboard disconnected; exiting so the service can restart\n");
            exit_status = 1;
            break;
        }

        if(keyboard_fd > -1 && (pollFd[0].revents & POLLIN)) {
            int c = read(keyboard_fd, keyboard_buf.data, KEYBOARD_HID_REPORT_SIZE);

            if(c == KEYBOARD_HID_REPORT_SIZE){
                if (verbose) {
                    printf("K:");
                    printhex(keyboard_buf.data, KEYBOARD_HID_REPORT_SIZE);
                }

#ifndef NO_OUTPUT
                if(grabbed) {
                    write(hid_output, (unsigned char *)&keyboard_buf, KEYBOARD_HID_REPORT_SIZE + 1);
                    usleep(1000);
                }
#endif

                // Trap Ctrl + Raspberry and toggle capture on/off
                if(keyboard_buf.data[0] == 0x09){
                    if(grabbed) {
                        ungrab_both();
                        send_empty_hid_reports_both();
                    } else {
                        grab_both();
                    }
                }
                // Trap Ctrl + Shift + Raspberry and exit
                if(keyboard_buf.data[0] == 0x0b){
                    running = 0;
                    break;
                }
            }
        }
        if(mouse_fd > -1 && (pollFd[1].revents & POLLIN)) {
            int c = read(mouse_fd, mouse_buf.data, MOUSE_HID_REPORT_SIZE);

            if(c == MOUSE_HID_REPORT_SIZE){
                if (verbose) {
                    printf("M:");
                    printhex(mouse_buf.data, MOUSE_HID_REPORT_SIZE);
                }

#ifndef NO_OUTPUT
                if(grabbed) {
                    write(hid_output, (unsigned char *)&mouse_buf, MOUSE_HID_REPORT_SIZE + 1);
                    usleep(1000);
                }
#endif
            }
        }
    }

cleanup:
    if (did_grab) {
        ungrab_both();
        if (hid_output > -1) send_empty_hid_reports_both();
    }

#ifndef NO_OUTPUT
    if (hid_output > -1) {
        close(hid_output);
        hid_output = -1;
    }
    printf("Cleanup USB\n");
    cleanupUSB();
#endif

    if (keyboard_fd > -1) close(keyboard_fd);
    if (mouse_fd > -1) close(mouse_fd);

    return exit_status;
}
