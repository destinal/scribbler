/*
 * What the Raspberry Pi's VideoCore firmware (start.elf) does to the device tree before Linux
 * starts, for raspi3b_scribbler.c.  The firmware itself is not run (QEMU has no VideoCore); the
 * launcher reads config.txt and cmdline.txt from the card's boot partition at every start
 * (host/core/src/rpiboot.rs) and hands the machine its plan (boot-plan=FILE); this file carries
 * the plan out on the board's device tree with libfdt:
 *
 *   - overlays (dtoverlay=NAME,param=value...), each with its parameters set first in the
 *     overlay's own __overrides__ node, then merged into the tree (fdt_overlay_apply, which
 *     resolves __fixups__ against the base's __symbols__);
 *   - the base tree's parameters (dtparam=spi=on ...), in the base's __overrides__;
 *   - the firmware's own entries: /system linux,serial and linux,revision, /serial-number,
 *     /model ("Raspberry Pi 3 Model B Rev 1.2"), the Ethernet chip's local-mac-address and
 *     mac-address, the Bluetooth chip's local-bd-address;
 *   - in the kernel's command line, console=serial0 / serial1 turned into the name of the UART
 *     that alias leads to (ttyAMA0 for the PL011, ttyS0 for the mini UART), as the firmware does.
 *
 * Parameters (the Raspberry Pi documentation's "Device Trees, overlays, and parameters"):
 * an __overrides__ property is a list of declarations, each a phandle and a string:
 *   <&node>,"prop"        the value as a string ("status": on/off... become "okay"/"disabled")
 *   <&node>,"prop:N"      a 32-bit number at byte N of the property (".N" 8-bit, "#N" 16-bit,
 *                         ";N" 64-bit)
 *   <&node>,"prop?"       a boolean: the property is there (true) or not ("prop!": the reverse)
 *   <&node>,"prop=text"   the property set to that text, whatever the value
 *   <0>,"+N-M=K!L"        fragments: +N switch on, -N off, =N on when the value is true, !N on
 *                         when it is false (a fragment is on when its content is __overlay__,
 *                         off when __dormant__)
 * Values: numbers in decimal or 0x hex; booleans on/off, true/false, yes/no, y/n, 1/0, okay/
 * disabled; no value at all is true.
 * Not done: a parameter changing a fragment's target, overlay_map.dtb's renames, the firmware's
 * HAT EEPROM and camera/display probing.
 *
 * Stand-alone test (system libfdt):
 *   cc -DRASPI_FIRMWARE_TEST -x c -o /tmp/rfw raspi_firmware.c.inc -lfdt && /tmp/rfw
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifdef RASPI_FIRMWARE_TEST
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libfdt.h>
#endif

#define RFW_ERR 256

static bool rfw_bool(const char *v, bool *out)
{
    static const char *const yes[] = { "", "on", "true", "yes", "y", "1", "okay", NULL };
    static const char *const no[] = { "off", "false", "no", "n", "0", "disabled", NULL };

    for (int i = 0; yes[i]; i++) {
        if (!strcasecmp(v, yes[i])) {
            *out = true;
            return true;
        }
    }
    for (int i = 0; no[i]; i++) {
        if (!strcasecmp(v, no[i])) {
            *out = false;
            return true;
        }
    }
    return false;
}

/* a top-level fragment by its number: its node, or < 0 */
static int rfw_fragment(const void *fdt, int n)
{
    char a[32], b[32];
    int node;

    snprintf(a, sizeof(a), "fragment@%d", n);
    snprintf(b, sizeof(b), "fragment-%d", n);
    fdt_for_each_subnode(node, fdt, 0) {
        const char *name = fdt_get_name(fdt, node, NULL);

        if (name && (!strcmp(name, a) || !strcmp(name, b))) {
            return node;
        }
    }
    return -FDT_ERR_NOTFOUND;
}

/* switches fragment n on (its content named __overlay__) or off (__dormant__) */
static int rfw_fragment_set(void *fdt, int n, bool on)
{
    int frag = rfw_fragment(fdt, n), sub;

    if (frag < 0) {
        return frag;
    }
    sub = fdt_subnode_offset(fdt, frag, on ? "__dormant__" : "__overlay__");
    if (sub < 0) {
        return 0;       /* already so */
    }
    return fdt_set_name(fdt, sub, on ? "__overlay__" : "__dormant__");
}

static int rfw_fragment_ctl(void *fdt, const char *ctl, bool value, char *err)
{
    const char *p = ctl;

    while (*p) {
        char op = *p++;
        char *end;
        long n = strtol(p, &end, 10);
        bool on;
        int r;

        if (end == p || !strchr("+-=!", op)) {
            snprintf(err, RFW_ERR, "fragment control \"%s\" not understood", ctl);
            return -1;
        }
        p = end;
        on = op == '+' || (op == '=' && value) || (op == '!' && !value);
        r = rfw_fragment_set(fdt, (int)n, on);
        if (r < 0) {
            snprintf(err, RFW_ERR, "fragment %ld: %s", n, fdt_strerror(r));
            return -1;
        }
    }
    return 0;
}

/* a number of `bytes` bytes (big-endian, as the tree keeps them) at byte `off` of the property */
static int rfw_set_number(void *fdt, int node, const char *prop, int off, int bytes, uint64_t v)
{
    int len = 0;
    const uint8_t *old = fdt_getprop(fdt, node, prop, &len);
    int size = old ? len : 0;
    uint8_t *buf;
    int r;

    if (off + bytes > size) {
        size = off + bytes;
    }
    buf = calloc(1, size);
    if (old) {
        memcpy(buf, old, len);
    }
    for (int i = 0; i < bytes; i++) {
        buf[off + i] = (uint8_t)(v >> (8 * (bytes - 1 - i)));
    }
    r = fdt_setprop(fdt, node, prop, buf, size);
    free(buf);
    return r;
}

/* one declaration "prop..." on `node` with the parameter's value */
static int rfw_declaration(void *fdt, int node, const char *decl, const char *value, char *err)
{
    char prop[128];
    const char *eq = strchr(decl, '=');
    size_t n = strcspn(decl, ":;.#?!=");
    char type = decl[n];
    int r = 0;
    bool b;

    if (n == 0 || n >= sizeof(prop)) {
        snprintf(err, RFW_ERR, "declaration \"%s\" not understood", decl);
        return -1;
    }
    memcpy(prop, decl, n);
    prop[n] = 0;
    if (type == '=' && eq) {
        r = fdt_setprop_string(fdt, node, prop, eq + 1);
    } else if (type == '?' || type == '!') {
        if (!rfw_bool(value, &b)) {
            snprintf(err, RFW_ERR, "\"%s\" is not a yes or no (for %s)", value, prop);
            return -1;
        }
        if (type == '!') {
            b = !b;
        }
        if (b) {
            r = fdt_setprop(fdt, node, prop, NULL, 0);
        } else {
            r = fdt_delprop(fdt, node, prop);
            if (r == -FDT_ERR_NOTFOUND) {
                r = 0;
            }
        }
    } else if (type == ':' || type == ';' || type == '.' || type == '#') {
        int bytes = type == ':' ? 4 : type == ';' ? 8 : type == '.' ? 1 : 2;
        char *end;
        long off = strtol(decl + n + 1, &end, 10);
        unsigned long long v;

        if (end == decl + n + 1 || off < 0) {
            snprintf(err, RFW_ERR, "declaration \"%s\": no offset", decl);
            return -1;
        }
        if (rfw_bool(value, &b) && !isdigit((unsigned char)value[0])) {
            v = b;      /* on/off as 1/0 */
        } else {
            v = strtoull(value, &end, 0);
            if (end == value || *end) {
                snprintf(err, RFW_ERR, "\"%s\" is not a number (for %s)", value, prop);
                return -1;
            }
        }
        r = rfw_set_number(fdt, node, prop, (int)off, bytes, v);
    } else if (type == 0) {
        if (!strcmp(prop, "status") && rfw_bool(value, &b)) {
            r = fdt_setprop_string(fdt, node, prop, b ? "okay" : "disabled");
        } else {
            r = fdt_setprop_string(fdt, node, prop, value);
        }
    } else {
        snprintf(err, RFW_ERR, "declaration \"%s\" not understood", decl);
        return -1;
    }
    if (r < 0) {
        snprintf(err, RFW_ERR, "setting %s: %s", prop, fdt_strerror(r));
        return -1;
    }
    return 0;
}

/*
 * Sets parameter `name` to `value` in `fdt` (an overlay before it is merged, or the base tree)
 * by its /__overrides__.  0: done; -1: an error (in err); 1: the tree has no such parameter.
 */
static int rfw_param(void *fdt, const char *name, const char *value, char *err)
{
    int ovr = fdt_path_offset(fdt, "/__overrides__");
    int len = 0;
    const char *p, *end;
    const void *data;
    bool b;

    if (ovr < 0) {
        return 1;
    }
    data = fdt_getprop(fdt, ovr, name, &len);
    if (!data) {
        return 1;
    }
    /* the property moves as the tree changes: work on a copy */
    char *copy = malloc(len + 1);
    memcpy(copy, data, len);
    copy[len] = 0;
    p = copy;
    end = copy + len;
    while (p + 4 <= end) {
        uint32_t ph = ((uint32_t)(uint8_t)p[0] << 24) | ((uint32_t)(uint8_t)p[1] << 16) |
                      ((uint32_t)(uint8_t)p[2] << 8) | (uint8_t)p[3];
        const char *decl = p + 4;
        size_t dl = strnlen(decl, end - decl);
        int r;

        if (decl + dl >= end) {
            snprintf(err, RFW_ERR, "parameter %s: a declaration without its end", name);
            free(copy);
            return -1;
        }
        if (ph == 0) {
            if (!rfw_bool(value, &b)) {
                b = true;
            }
            r = rfw_fragment_ctl(fdt, decl, b, err);
        } else {
            int node = fdt_node_offset_by_phandle(fdt, ph);

            if (node < 0) {
                snprintf(err, RFW_ERR, "parameter %s: no node of phandle %u", name, ph);
                free(copy);
                return -1;
            }
            r = rfw_declaration(fdt, node, decl, value, err);
        }
        if (r < 0) {
            free(copy);
            return -1;
        }
        p = decl + dl + 1;
    }
    free(copy);
    return 0;
}

/* where an alias leads (a path), or NULL */
static const char *rfw_alias(const void *fdt, const char *alias)
{
    int a = fdt_path_offset(fdt, "/aliases");

    return a < 0 ? NULL : fdt_getprop(fdt, a, alias, NULL);
}

/* the tty Linux gives the UART at that alias: "ttyAMA0" (PL011), "ttyS0" (mini UART), or NULL */
static const char *rfw_serial_tty(const void *fdt, const char *alias)
{
    const char *path = rfw_alias(fdt, alias);
    int node = path ? fdt_path_offset(fdt, path) : -1;

    if (node < 0) {
        return NULL;
    }
    if (fdt_node_check_compatible(fdt, node, "arm,pl011") == 0) {
        return "ttyAMA0";
    }
    if (fdt_node_check_compatible(fdt, node, "brcm,bcm2835-aux-uart") == 0) {
        return "ttyS0";
    }
    return NULL;
}

/* the command line with console=serial0/serial1 named as the firmware names them (a new string) */
static char *rfw_cmdline(const void *fdt, const char *cmdline)
{
    size_t cap = strlen(cmdline) * 2 + 16;
    char *out = malloc(cap);
    const char *p = cmdline;
    size_t o = 0;

    while (*p) {
        if (!strncmp(p, "console=serial", 14) && (p == cmdline || p[-1] == ' ') &&
            (p[14] == '0' || p[14] == '1') && (p[15] == 0 || p[15] == ',' || p[15] == ' ')) {
            char alias[8] = "serial0";
            const char *tty;

            alias[6] = p[14];
            tty = rfw_serial_tty(fdt, alias);
            if (tty) {
                o += snprintf(out + o, cap - o, "console=%s", tty);
                p += 15;
                continue;
            }
        }
        out[o++] = *p++;
    }
    out[o] = 0;
    return out;
}

/* the firmware's own entries (see the top); mac: 6 bytes */
static int rfw_fixups(void *fdt, uint64_t serial, uint32_t revision, const char *model,
                      const uint8_t *mac, char *err)
{
    int sys, root = 0, r;
    char sn[24], eth[256] = "", btp[256] = "";
    const char *path;
    int sy = fdt_path_offset(fdt, "/__symbols__");

    /* (paths copied first: a string inside the tree moves as the tree changes) */
    path = rfw_alias(fdt, "ethernet0");
    if (!path && sy >= 0) {
        path = fdt_getprop(fdt, sy, "ethernet", NULL);
    }
    if (path) {
        snprintf(eth, sizeof(eth), "%s", path);
    }
    path = sy < 0 ? NULL : fdt_getprop(fdt, sy, "bt", NULL);
    if (path) {
        snprintf(btp, sizeof(btp), "%s", path);
    }

    sys = fdt_path_offset(fdt, "/system");
    if (sys < 0) {
        sys = fdt_add_subnode(fdt, root, "system");
    }
    if (sys < 0) {
        snprintf(err, RFW_ERR, "/system: %s", fdt_strerror(sys));
        return -1;
    }
    r = fdt_setprop_u64(fdt, sys, "linux,serial", serial);
    if (!r) {
        r = fdt_setprop_u32(fdt, sys, "linux,revision", revision);
    }
    snprintf(sn, sizeof(sn), "%016llx", (unsigned long long)serial);
    if (!r) {
        r = fdt_setprop_string(fdt, root, "serial-number", sn);
    }
    if (!r && model && *model) {
        r = fdt_setprop_string(fdt, root, "model", model);
    }
    if (r < 0) {
        snprintf(err, RFW_ERR, "fixups: %s", fdt_strerror(r));
        return -1;
    }
    /* the Ethernet chip on the USB hub (&ethernet), and Bluetooth (&bt): its address after the MAC's */
    if (mac && *eth && fdt_path_offset(fdt, eth) >= 0) {
        int node = fdt_path_offset(fdt, eth);

        r = fdt_setprop(fdt, node, "local-mac-address", mac, 6);
        if (!r) {
            node = fdt_path_offset(fdt, eth);
            r = fdt_setprop(fdt, node, "mac-address", mac, 6);
        }
        if (r < 0) {
            snprintf(err, RFW_ERR, "the Ethernet's address: %s", fdt_strerror(r));
            return -1;
        }
    }
    {
        int node = *btp ? fdt_path_offset(fdt, btp) : -1;

        if (mac && node >= 0) {
            uint8_t bd[6];
            uint32_t low = ((uint32_t)mac[3] << 16 | mac[4] << 8 | mac[5]) + 1;

            /* local-bd-address is little-endian: the last byte first */
            bd[0] = low & 0xff;
            bd[1] = (low >> 8) & 0xff;
            bd[2] = (low >> 16) & 0xff;
            bd[3] = mac[2];
            bd[4] = mac[1];
            bd[5] = mac[0];
            r = fdt_setprop(fdt, node, "local-bd-address", bd, 6);
            if (r < 0) {
                snprintf(err, RFW_ERR, "the Bluetooth address: %s", fdt_strerror(r));
                return -1;
            }
        }
    }
    return 0;
}

#ifdef RASPI_FIRMWARE_TEST
static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void be32(char *p, uint32_t v)
{
    p[0] = v >> 24;
    p[1] = v >> 16;
    p[2] = v >> 8;
    p[3] = v;
}

/* a declaration list: phandle, string, phandle, string ... (NULL ends) */
static int decls(char *out, uint32_t ph1, const char *s1, uint32_t ph2, const char *s2)
{
    int n = 0;

    be32(out + n, ph1);
    n += 4;
    strcpy(out + n, s1);
    n += strlen(s1) + 1;
    if (s2) {
        be32(out + n, ph2);
        n += 4;
        strcpy(out + n, s2);
        n += strlen(s2) + 1;
    }
    return n;
}

/* a base like the Pi 3's: /soc/spi (phandle 1, status disabled), /soc/uart0 pl011 (2), /soc/aux mini (3),
 * /soc/usb/usb1@1/ethernet@1 (4), /soc/bt (5), aliases, __symbols__, __overrides__ */
static void *make_base(void)
{
    static char buf[16384];
    char d[256];
    int n;

    fdt_create(buf, sizeof(buf));
    fdt_finish_reservemap(buf);
    fdt_begin_node(buf, "");
    fdt_property_string(buf, "model", "Raspberry Pi 3 Model B");
    fdt_begin_node(buf, "aliases");
    fdt_property_string(buf, "serial0", "/soc/serial@7e215040");
    fdt_property_string(buf, "serial1", "/soc/serial@7e201000");
    fdt_end_node(buf);
    fdt_begin_node(buf, "soc");
    fdt_begin_node(buf, "spi@7e204000");
    fdt_property_string(buf, "status", "disabled");
    fdt_property_u32(buf, "phandle", 1);
    fdt_end_node(buf);
    fdt_begin_node(buf, "serial@7e201000");
    fdt_property_string(buf, "compatible", "arm,pl011");
    fdt_property_u32(buf, "phandle", 2);
    fdt_begin_node(buf, "bluetooth");
    fdt_property_u32(buf, "phandle", 5);
    fdt_end_node(buf);
    fdt_end_node(buf);
    fdt_begin_node(buf, "serial@7e215040");
    fdt_property_string(buf, "compatible", "brcm,bcm2835-aux-uart");
    fdt_property_u32(buf, "phandle", 3);
    fdt_property_u32(buf, "clock-frequency", 0);
    fdt_end_node(buf);
    fdt_begin_node(buf, "usb@7e980000");
    fdt_begin_node(buf, "usb1@1");
    fdt_begin_node(buf, "ethernet@1");
    fdt_property_u32(buf, "phandle", 4);
    fdt_end_node(buf);
    fdt_end_node(buf);
    fdt_end_node(buf);
    fdt_end_node(buf);
    fdt_begin_node(buf, "__symbols__");
    fdt_property_string(buf, "spi0", "/soc/spi@7e204000");
    fdt_property_string(buf, "uart0", "/soc/serial@7e201000");
    fdt_property_string(buf, "uart1", "/soc/serial@7e215040");
    fdt_property_string(buf, "ethernet", "/soc/usb@7e980000/usb1@1/ethernet@1");
    fdt_property_string(buf, "bt", "/soc/serial@7e201000/bluetooth");
    fdt_end_node(buf);
    fdt_begin_node(buf, "__overrides__");
    n = decls(d, 1, "status", 0, NULL);
    fdt_property(buf, "spi", d, n);
    n = decls(d, 3, "clock-frequency:0", 0, NULL);
    fdt_property(buf, "uart1_clk", d, n);
    n = decls(d, 1, "cs-high?", 1, "label=spidev");
    fdt_property(buf, "spi_csh", d, n);
    fdt_end_node(buf);
    fdt_end_node(buf);
    fdt_finish(buf);
    void *big = malloc(65536);
    fdt_open_into(buf, big, 65536);
    return big;
}

/* an overlay like disable-bt: fragment@0 target-path /aliases (serial0 -> pl011), fragment@1 dormant
 * that would disable the pl011's bluetooth (target via __fixups__ "uart0"), a node of its own with
 * phandle 1 and a parameter */
static void *make_overlay(void)
{
    static char buf[8192];
    char d[256];
    int n;

    fdt_create(buf, sizeof(buf));
    fdt_finish_reservemap(buf);
    fdt_begin_node(buf, "");
    fdt_begin_node(buf, "fragment@0");
    fdt_property_string(buf, "target-path", "/aliases");
    fdt_begin_node(buf, "__overlay__");
    fdt_property_string(buf, "serial0", "/soc/serial@7e201000");
    fdt_property_string(buf, "serial1", "/soc/serial@7e215040");
    fdt_end_node(buf);
    fdt_end_node(buf);
    fdt_begin_node(buf, "fragment@1");
    fdt_property_u32(buf, "target", 0xffffffff);
    fdt_begin_node(buf, "__dormant__");
    fdt_property_string(buf, "status", "disabled");
    fdt_end_node(buf);
    fdt_end_node(buf);
    fdt_begin_node(buf, "fragment@2");
    fdt_property_string(buf, "target-path", "/soc");
    fdt_begin_node(buf, "__overlay__");
    fdt_begin_node(buf, "thing");
    fdt_property_string(buf, "dr_mode", "otg");
    fdt_property_u32(buf, "phandle", 1);
    fdt_end_node(buf);
    fdt_end_node(buf);
    fdt_end_node(buf);
    fdt_begin_node(buf, "__fixups__");
    fdt_property_string(buf, "uart0", "/fragment@1:target:0");
    fdt_end_node(buf);
    fdt_begin_node(buf, "__overrides__");
    n = decls(d, 1, "dr_mode", 0, NULL);
    fdt_property(buf, "dr_mode", d, n);
    n = decls(d, 0, "=1", 0, NULL);
    fdt_property(buf, "nobt", d, n);
    fdt_end_node(buf);
    fdt_end_node(buf);
    fdt_finish(buf);
    void *big = malloc(16384);
    fdt_open_into(buf, big, 16384);
    return big;
}

static const char *str(const void *fdt, const char *path, const char *prop)
{
    int node = fdt_path_offset(fdt, path);
    const char *v = node < 0 ? NULL : fdt_getprop(fdt, node, prop, NULL);

    return v ? v : "(none)";
}

int main(void)
{
    char err[RFW_ERR] = "";
    void *base = make_base(), *ov = make_overlay();
    const uint8_t mac[6] = { 0xb8, 0x27, 0xeb, 0x12, 0x34, 0x56 };
    int len;
    char *c;

    CHECK(rfw_param(base, "spi", "on", err) == 0 && !strcmp(str(base, "/soc/spi@7e204000", "status"), "okay"),
          "dtparam=spi=on: %s %s", err, str(base, "/soc/spi@7e204000", "status"));
    CHECK(rfw_param(base, "spi", "off", err) == 0 && !strcmp(str(base, "/soc/spi@7e204000", "status"), "disabled"),
          "spi=off");
    CHECK(rfw_param(base, "spi", "", err) == 0 && !strcmp(str(base, "/soc/spi@7e204000", "status"), "okay"),
          "dtparam=spi alone is on");
    CHECK(rfw_param(base, "nosuch", "1", err) == 1, "unknown parameter");
    CHECK(rfw_param(base, "uart1_clk", "0x2faf080", err) == 0, "number: %s", err);
    {
        int node = fdt_path_offset(base, "/soc/serial@7e215040");
        const fdt32_t *v = fdt_getprop(base, node, "clock-frequency", &len);
        CHECK(v && len == 4 && fdt32_to_cpu(*v) == 50000000, "32-bit at 0");
    }
    CHECK(rfw_param(base, "uart1_clk", "pears", err) == -1, "not a number refused");
    CHECK(rfw_param(base, "spi_csh", "on", err) == 0, "bool + literal: %s", err);
    {
        int node = fdt_path_offset(base, "/soc/spi@7e204000");
        CHECK(fdt_getprop(base, node, "cs-high", &len) && len == 0, "boolean there");
        CHECK(!strcmp(str(base, "/soc/spi@7e204000", "label"), "spidev"), "literal");
        rfw_param(base, "spi_csh", "off", err);
        node = fdt_path_offset(base, "/soc/spi@7e204000");
        CHECK(!fdt_getprop(base, node, "cs-high", &len), "boolean gone");
    }

    /* an overlay: its own parameter first, a fragment switched on, then merged */
    CHECK(rfw_param(ov, "dr_mode", "host", err) == 0, "overlay parameter: %s", err);
    CHECK(rfw_param(ov, "nobt", "on", err) == 0 && fdt_subnode_offset(ov, rfw_fragment(ov, 1), "__overlay__") >= 0,
          "fragment control =1: %s", err);
    CHECK(fdt_overlay_apply(base, ov) == 0, "merged");
    CHECK(!strcmp(str(base, "/soc/thing", "dr_mode"), "host"), "overlay's node with its parameter: %s",
          str(base, "/soc/thing", "dr_mode"));
    CHECK(!strcmp(str(base, "/soc/serial@7e201000", "status"), "disabled"), "fixup target reached");
    CHECK(!strcmp(rfw_alias(base, "serial0"), "/soc/serial@7e201000"), "aliases swapped");

    /* console=serial0 named as the firmware does */
    c = rfw_cmdline(base, "console=serial0,115200 console=tty1 root=/dev/x xconsole=serial0");
    CHECK(!strcmp(c, "console=ttyAMA0,115200 console=tty1 root=/dev/x xconsole=serial0"), "cmdline: %s", c);
    free(c);
    c = rfw_cmdline(base, "console=serial1");
    CHECK(!strcmp(c, "console=ttyS0"), "serial1: %s", c);
    free(c);

    /* the firmware's own entries */
    CHECK(rfw_fixups(base, 0x00000000a1b2c3d4ull, 0xa02082, "Raspberry Pi 3 Model B Rev 1.2", mac, err) == 0, "%s", err);
    CHECK(!strcmp(str(base, "/", "serial-number"), "00000000a1b2c3d4"), "serial-number %s", str(base, "/", "serial-number"));
    CHECK(!strcmp(str(base, "/", "model"), "Raspberry Pi 3 Model B Rev 1.2"), "model");
    {
        int node = fdt_path_offset(base, "/soc/usb@7e980000/usb1@1/ethernet@1");
        const uint8_t *m = fdt_getprop(base, node, "local-mac-address", &len);
        CHECK(m && len == 6 && !memcmp(m, mac, 6), "local-mac-address");
        node = fdt_path_offset(base, "/soc/serial@7e201000/bluetooth");
        m = fdt_getprop(base, node, "local-bd-address", &len);
        CHECK(m && len == 6 && m[0] == 0x57 && m[1] == 0x34 && m[5] == 0xb8, "local-bd-address");
        node = fdt_path_offset(base, "/system");
        const fdt32_t *rev = fdt_getprop(base, node, "linux,revision", &len);
        CHECK(rev && fdt32_to_cpu(*rev) == 0xa02082, "revision");
    }
    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails != 0;
}
#endif
