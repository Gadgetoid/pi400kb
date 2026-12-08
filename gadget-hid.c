#include "gadget-hid.h"
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <linux/usb/ch9.h>
#include <usbg/usbg.h>
#include <usbg/function/hid.h>
#include <usbg/function/net.h>

usbg_state *s;
usbg_gadget *g;
usbg_config *c;
usbg_function *f_hid;
usbg_function *f_net;

static char report_desc[] = {
    0x05, 0x01,        // Usage Page (Generic Desktop Ctrls)
    0x09, 0x06,        // Usage (Keyboard)
    0xA1, 0x01,        // Collection (Application)
    0x85, 0x01,        //   Report ID (1)
    0x05, 0x07,        //   Usage Page (Kbrd/Keypad)
    0x19, 0xE0,        //   Usage Minimum (0xE0)
    0x29, 0xE7,        //   Usage Maximum (0xE7)
    0x15, 0x00,        //   Logical Minimum (0)
    0x25, 0x01,        //   Logical Maximum (1)
    0x75, 0x01,        //   Report Size (1)
    0x95, 0x08,        //   Report Count (8)
    0x81, 0x02,        //   Input (Data,Var,Abs,No Wrap,Linear,Preferred State,No Null Position)
    0x95, 0x01,        //   Report Count (1)
    0x75, 0x08,        //   Report Size (8)
    0x81, 0x01,        //   Input (Const,Array,Abs,No Wrap,Linear,Preferred State,No Null Position)
    0x95, 0x03,        //   Report Count (3)
    0x75, 0x01,        //   Report Size (1)
    0x05, 0x08,        //   Usage Page (LEDs)
    0x19, 0x01,        //   Usage Minimum (Num Lock)
    0x29, 0x03,        //   Usage Maximum (Scroll Lock)
    0x91, 0x02,        //   Output (Data,Var,Abs,No Wrap,Linear,Preferred State,No Null Position,Non-volatile)
    0x95, 0x05,        //   Report Count (5)
    0x75, 0x01,        //   Report Size (1)
    0x91, 0x01,        //   Output (Const,Array,Abs,No Wrap,Linear,Preferred State,No Null Position,Non-volatile)
    0x95, 0x06,        //   Report Count (6)
    0x75, 0x08,        //   Report Size (8)
    0x15, 0x00,        //   Logical Minimum (0)
    0x26, 0xFF, 0x00,  //   Logical Maximum (255)
    0x05, 0x07,        //   Usage Page (Kbrd/Keypad)
    0x19, 0x00,        //   Usage Minimum (0x00)
    0x2A, 0xFF, 0x00,  //   Usage Maximum (0xFF)
    0x81, 0x00,        //   Input (Data,Array,Abs,No Wrap,Linear,Preferred State,No Null Position)
    0xC0,              // End Collection

    0x05, 0x01,        // Usage Page (Generic Desktop Ctrls)
    0x09, 0x02,        // Usage (Mouse)
    0xA1, 0x01,        // Collection (Application)
    0x85, 0x02,        //   Report ID (2)
    0x09, 0x01,        //   Usage (Pointer)
    0xA1, 0x00,        //   Collection (Physical)
    0x05, 0x09,        //     Usage Page (Button)
    0x19, 0x01,        //     Usage Minimum (0x01)
    0x29, 0x03,        //     Usage Maximum (0x03)
    0x15, 0x00,        //     Logical Minimum (0)
    0x25, 0x01,        //     Logical Maximum (1)
    0x75, 0x01,        //     Report Size (1)
    0x95, 0x03,        //     Report Count (3)
    0x81, 0x02,        //     Input (Data,Var,Abs,No Wrap,Linear,Preferred State,No Null Position)
    0x75, 0x05,        //     Report Size (5)
    0x95, 0x01,        //     Report Count (1)
    0x81, 0x01,        //     Input (Const,Array,Abs,No Wrap,Linear,Preferred State,No Null Position)
    0x05, 0x01,        //     Usage Page (Generic Desktop Ctrls)
    0x09, 0x30,        //     Usage (X)
    0x09, 0x31,        //     Usage (Y)
    0x09, 0x38,        //     Usage (Wheel)
    0x15, 0x81,        //     Logical Minimum (-127)
    0x25, 0x7F,        //     Logical Maximum (127)
    0x75, 0x08,        //     Report Size (8)
    0x95, 0x03,        //     Report Count (3)
    0x81, 0x06,        //     Input (Data,Var,Rel,No Wrap,Linear,Preferred State,No Null Position)
    0xC0,              //   End Collection
    0xC0,              // End Collection
};

static bool hash_identity(const char *path, uint64_t *hash) {
    FILE *file = fopen(path, "rb");
    uint64_t h = UINT64_C(14695981039346656037);
    bool have_data = false;
    int ch;

    if (!file) return false;

    while ((ch = fgetc(file)) != EOF && ch != '\0' && ch != '\n') {
        h ^= (unsigned char)ch;
        h *= UINT64_C(1099511628211);
        have_data = true;
    }

    bool ok = have_data && !ferror(file);
    fclose(file);
    if (ok) *hash = h;
    return ok;
}

static void network_addresses(struct usbg_f_net_attrs *attrs) {
    uint64_t h;

    if (hash_identity("/proc/device-tree/serial-number", &h) ||
            hash_identity("/etc/machine-id", &h)) {
        attrs->dev_addr.ether_addr_octet[0] = (h & 0xfc) | 0x02;
        for (int x = 1; x < 6; x++) {
            attrs->dev_addr.ether_addr_octet[x] = (h >> (8 * x)) & 0xff;
        }
        attrs->dev_addr.ether_addr_octet[5] &= 0xf0;
    } else {
        const struct ether_addr fallback = {
            .ether_addr_octet = {0x02, 0x50, 0x34, 0x30, 0x30, 0x00}
        };
        attrs->dev_addr = fallback;
        printf("Warning: cannot read Pi serial or machine-id; using fixed network MACs\n");
    }

    attrs->host_addr = attrs->dev_addr;
    attrs->host_addr.ether_addr_octet[5] ^= 0x01;
}

int initUSB(int net_mode) {
    int usbg_ret = -EINVAL;

    struct usbg_gadget_attrs g_attrs = {
        .bcdUSB = 0x0200,
        .bDeviceClass = USB_CLASS_PER_INTERFACE,
        .bDeviceSubClass = 0x00,
        .bDeviceProtocol = 0x00,
        .bMaxPacketSize0 = 64, /* Max allowed ep0 packet size */
        .idVendor = KEYBOARD_VID,
        .idProduct = KEYBOARD_PID,
        .bcdDevice = 0x0001, /* Verson of device */
    };

    struct usbg_gadget_strs g_strs = {
        .serial = "0123456789",      /* Serial number */
        .manufacturer = "Gadgetoid", /* Manufacturer */
        .product = "Pi400KB"         /* Product string */
    };

    struct usbg_config_strs c_strs = {
        .configuration = net_mode == NET_NONE ? "1xHID" : "1xHID+NET"
    };

    struct usbg_f_hid_attrs f_attrs = {
        .protocol = 1,
        .report_desc = {
            .desc = report_desc,
            .len = sizeof(report_desc),
        },
        .report_length = 16,
        .subclass = 0,
    };

    struct usbg_f_net_attrs net_attrs = {
        .ifname = "", /* read-only in libusbgx; the kernel names it usb0 */
        .qmult = 5,
    };

    if (net_mode != NET_NONE && net_mode != NET_NCM && net_mode != NET_ECM) {
        return USBG_ERROR_INVALID_PARAM;
    }

    if (net_mode != NET_NONE) {
        network_addresses(&net_attrs);
        const unsigned char *host = net_attrs.host_addr.ether_addr_octet;
        const unsigned char *dev = net_attrs.dev_addr.ether_addr_octet;
        printf("USB mode: HID+%s, host MAC %02x:%02x:%02x:%02x:%02x:%02x, dev MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
                net_mode == NET_NCM ? "NCM" : "ECM",
                host[0], host[1], host[2], host[3], host[4], host[5],
                dev[0], dev[1], dev[2], dev[3], dev[4], dev[5]);
    } else {
        printf("USB mode: HID only, host/dev MACs not used\n");
    }

    usbg_ret = usbg_init("/sys/kernel/config", &s);
    if (usbg_ret != USBG_SUCCESS) {
        fprintf(stderr, "Error on usbg init\n");
        fprintf(stderr, "Error: %s : %s\n", usbg_error_name(usbg_ret),
                usbg_strerror(usbg_ret));
        goto out;
    }

    usbg_ret = usbg_create_gadget(s, "g1", &g_attrs, &g_strs, &g);
    if (usbg_ret == USBG_ERROR_EXIST) {
        g = usbg_get_gadget(s, "g1");
        if (!g) {
            usbg_ret = USBG_ERROR_NOT_FOUND;
        } else {
            printf("Removing stale gadget g1\n");
            usbg_disable_gadget(g);
            usbg_ret = usbg_rm_gadget(g, USBG_RM_RECURSE);
            if (usbg_ret == USBG_SUCCESS) {
                g = NULL;
                usbg_ret = usbg_create_gadget(s, "g1", &g_attrs, &g_strs, &g);
            }
        }
    }
    if (usbg_ret != USBG_SUCCESS) {
        fprintf(stderr, "Error creating gadget\n");
        fprintf(stderr, "Error: %s : %s\n", usbg_error_name(usbg_ret),
                usbg_strerror(usbg_ret));
        goto out;
    }

    usbg_ret = usbg_create_function(g, USBG_F_HID, "usb0", &f_attrs, &f_hid);
    if (usbg_ret != USBG_SUCCESS) {
        fprintf(stderr, "Error creating function: USBG_F_HID\n");
        fprintf(stderr, "Error: %s : %s\n", usbg_error_name(usbg_ret),
                usbg_strerror(usbg_ret));
        goto out;
    }

    usbg_ret = usbg_create_config(g, 1, "config", NULL, &c_strs, &c);
    if (usbg_ret != USBG_SUCCESS) {
        fprintf(stderr, "Error creating config\n");
        fprintf(stderr, "Error: %s : %s\n", usbg_error_name(usbg_ret),
                usbg_strerror(usbg_ret));
        goto out;
    }

    usbg_ret = usbg_add_config_function(c, "keyboard", f_hid);
    if (usbg_ret != USBG_SUCCESS) {
        fprintf(stderr, "Error adding function: keyboard\n");
        fprintf(stderr, "Error: %s : %s\n", usbg_error_name(usbg_ret),
                usbg_strerror(usbg_ret));
        goto out;
    }

    if (net_mode != NET_NONE) {
        usbg_ret = usbg_create_function(g,
                net_mode == NET_NCM ? USBG_F_NCM : USBG_F_ECM,
                "usb0", NULL, &f_net);
        if (usbg_ret != USBG_SUCCESS) {
            fprintf(stderr, "Error creating network function\n");
            fprintf(stderr, "Error: %s : %s\n", usbg_error_name(usbg_ret),
                    usbg_strerror(usbg_ret));
            goto out;
        }

        /*
         * Set the addresses one by one. libusbgx's usbg_f_net_set_attrs() reads
         * host_addr through an unaligned 8-byte load (offset 6 in the struct),
         * which is SIGBUS on 32-bit ARM (Pi OS armhf). The single-attribute
         * setters copy the packed ether_addr safely. The interface name is
         * read-only: the kernel picks usb0.
         */
        usbg_f_net *nf = usbg_to_net_function(f_net);
        usbg_ret = usbg_f_net_set_dev_addr(nf, &net_attrs.dev_addr);
        if (usbg_ret == USBG_SUCCESS)
            usbg_ret = usbg_f_net_set_host_addr(nf, &net_attrs.host_addr);
        if (usbg_ret == USBG_SUCCESS)
            usbg_ret = usbg_f_net_set_qmult(nf, net_attrs.qmult);
        if (usbg_ret != USBG_SUCCESS) {
            fprintf(stderr, "Error setting network addresses\n");
            fprintf(stderr, "Error: %s : %s\n", usbg_error_name(usbg_ret),
                    usbg_strerror(usbg_ret));
            goto out;
        }

        /* Bind HID first so it remains the first interface on macOS. */
        usbg_ret = usbg_add_config_function(c, "network", f_net);
        if (usbg_ret != USBG_SUCCESS) {
            fprintf(stderr, "Error adding function: network\n");
            fprintf(stderr, "Error: %s : %s\n", usbg_error_name(usbg_ret),
                    usbg_strerror(usbg_ret));
            goto out;
        }
    }

    usbg_ret = usbg_enable_gadget(g, DEFAULT_UDC);
    if (usbg_ret != USBG_SUCCESS) {
        fprintf(stderr, "Error enabling gadget\n");
        fprintf(stderr, "Error: %s : %s\n", usbg_error_name(usbg_ret),
                usbg_strerror(usbg_ret));
        goto out;
    }

    return USBG_SUCCESS;

out:
    cleanupUSB();
    return usbg_ret;
}

int cleanupUSB() {
    if (g) {
        usbg_disable_gadget(g);
        usbg_rm_gadget(g, USBG_RM_RECURSE);
        g = NULL;
    }
    if (s) {
        usbg_cleanup(s);
        s = NULL;
    }
    c = NULL;
    f_hid = NULL;
    f_net = NULL;
    return 0;
}
