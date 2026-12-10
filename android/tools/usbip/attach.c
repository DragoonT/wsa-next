// SPDX-License-Identifier: GPL-2.0-only
// One usbipd-win session over an ADB reverse abstract Unix socket.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/xattr.h>
#include <unistd.h>

#define VHCI "/sys/devices/platform/vhci_hcd.0/"
#define HEX "0123456789abcdefABCDEF"
enum { FREE = 4, USED = 6, INFO_LEN = 312 };

struct target {
    char busid[32];
    unsigned bus, port, vendor, product;
};

static void require(int ok, const char *message) {
    if (!ok) {
        fprintf(stderr, "%s\n", message);
        exit(1);
    }
}

static void check(int ok, const char *message) {
    if (!ok) {
        perror(message);
        exit(1);
    }
}

static unsigned be32(const unsigned char *p) {
    return ((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) | ((unsigned)p[2] << 8) | p[3];
}

static struct target parse_target(const char *busid, const char *vidpid) {
    struct target t = {0};
    require(sscanf(busid, "%2u-%2u", &t.bus, &t.port) == 2 && t.bus && t.bus <= 99 &&
            t.port && t.port <= 99, "invalid bus ID");
    snprintf(t.busid, sizeof(t.busid), "%u-%u", t.bus, t.port);
    require(!strcmp(busid, t.busid), "noncanonical bus ID");
    require(strlen(vidpid) == 9 && vidpid[4] == ':' && strspn(vidpid, HEX) == 4 &&
            strspn(vidpid + 5, HEX) == 4, "invalid VID:PID");
    t.vendor = strtoul(vidpid, NULL, 16);
    t.product = strtoul(vidpid + 5, NULL, 16);
    return t;
}

// Refuse concurrent imports. Never detach a port whose identity cannot be checked:
// Linux shows devid=0 while a device is still being enumerated (state 005).
static int port_for(FILE *fp, unsigned speed, unsigned wanted, unsigned devid) {
    char line[256], hub[3];
    int selected = -1;
    require(fgets(line, sizeof(line), fp) && strstr(line, "port"), "bad VHCI status header");
    while (fgets(line, sizeof(line), fp)) {
        unsigned port, state, spd, id;
        require(sscanf(line, "%2s %u %u %u %x", hub, &port, &state, &spd, &id) == 5 &&
                port <= 65535 && (!strcmp(hub, "hs") || !strcmp(hub, "ss")),
                "bad VHCI status");
        if (speed) {
            require(state == FREE, "VHCI already in use");
            if (selected < 0 && !strcmp(hub, speed >= 5 ? "ss" : "hs"))
                selected = (int)port;
        } else if (port == wanted) {
            if (state == FREE) return -1;
            require(state == USED && id == devid, "VHCI device not owned by this session");
            return (int)port;
        }
    }
    require(!ferror(fp) && selected >= 0, "no matching VHCI port");
    return selected;
}

static int status(unsigned speed, unsigned wanted, unsigned devid) {
    FILE *fp = fopen(VHCI "status", "r");
    check(fp != NULL, "open VHCI status");
    int port = port_for(fp, speed, wanted, devid);
    fclose(fp);
    return port;
}

static void detach(const char *p, const char *id) {
    require(*p && strlen(p) <= 5 && strspn(p, "0123456789") == strlen(p) &&
            strlen(id) == 8 && strspn(id, HEX) == 8, "invalid port or device ID");
    unsigned port = strtoul(p, NULL, 10), devid = strtoul(id, NULL, 16);
    require(port <= 65535 && (devid >> 16) && (devid & 65535), "invalid detach target");
    if (status(0, port, devid) < 0) return;
    int fd = open(VHCI "detach", O_WRONLY | O_CLOEXEC);
    check(fd >= 0, "open VHCI detach");
    check(write(fd, p, strlen(p)) == (ssize_t)strlen(p), "VHCI detach");
    close(fd);
}

static unsigned number(const char *name) {
    char path[180];
    unsigned n = 0;
    snprintf(path, sizeof(path), "/sys/fs/selinux/class/unix_stream_socket/%s", name);
    FILE *f = fopen(path, "r");
    require(f && fscanf(f, "%u", &n) == 1 && n && n <= 65535, "invalid SELinux class");
    fclose(f);
    return n;
}

static void policy(int s) {
    char ctx[128] = {0}, tx[240], rx[256] = {0};
    check(fgetxattr(s, "security.selinux", ctx, sizeof(ctx) - 1) > 0, "socket context");
    unsigned cl = number("index"), r = number("perms/read"), w = number("perms/write");
    require(r <= 32 && w <= 32, "invalid permission width");
    int fd = open("/sys/fs/selinux/access", O_RDWR | O_CLOEXEC);
    int len = snprintf(tx, sizeof(tx), "u:r:kernel:s0 %s %u", ctx, cl);
    check(fd >= 0 && write(fd, tx, len) == len && read(fd, rx, sizeof(rx) - 1) > 0,
          "SELinux policy query");
    close(fd);
    unsigned allowed, flags;
    require(sscanf(rx, "%x %*x %*x %*x %*u %x", &allowed, &flags) == 2, "bad access vector");
    unsigned need = (1u << (r - 1)) | (1u << (w - 1));
    require((allowed & need) == need && !(flags & 1), "kernel needs enforcing socket read/write");
}

static void exact(int s, void *buf, size_t size, int tx) {
    unsigned char *p = buf;
    while (size) {
        ssize_t n = tx ? send(s, p, size, MSG_NOSIGNAL) : recv(s, p, size, 0);
        if (n < 0 && errno == EINTR) continue;
        require(n > 0, "USB/IP stream closed");
        p += n;
        size -= n;
    }
}

static void read_token(unsigned char token[64]) {
    size_t done = 0;
    while (done < 64) {
        ssize_t n = read(STDIN_FILENO, token + done, 64 - done);
        if (n < 0 && errno == EINTR) continue;
        require(n > 0, "missing session token");
        done += n;
    }
    for (unsigned i = 0; i < 64; i++) {
        unsigned c = token[i];
        require((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'), "invalid session token");
    }
}

static int open_peer(const char *name) {
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    const size_t len = strlen(name);
    require(len == 25 && !strncmp(name, "wsa_fido_", 9) &&
            strspn(name + 9, "0123456789abcdef") == 16, "invalid abstract socket name");
    memcpy(addr.sun_path + 1, name, len);
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    check(s >= 0 && !connect(s, (void *)&addr, offsetof(struct sockaddr_un, sun_path) + 1 + len),
          "ADB localabstract");
    return s;
}

// The local exporter consumes a single-use session proof before each USB/IP 1.1.1 request.
static unsigned exchange(int s, const struct target *t, int importing, unsigned char *device,
                         unsigned char token[64]) {
    unsigned char req[40] = {1, 17, 128, importing ? 3 : 5};
    memcpy(req + 8, t->busid, sizeof(t->busid));
    exact(s, token, 64, 1);
    exact(s, req, importing ? 40 : 8, 1);
    unsigned char hdr[8];
    exact(s, hdr, 8, 0);
    require(hdr[0] == 1 && hdr[1] == 17 && !hdr[2] && hdr[3] == req[3], "bad USB/IP reply");
    if (be32(hdr + 4)) {
        fprintf(stderr, "USB/IP %s rejected: status=%u\n", importing ? "IMPORT" : "DEVLIST",
                be32(hdr + 4));
        exit(1);
    }
    if (!importing) {
        unsigned char count[4];
        exact(s, count, 4, 0);
        require(be32(count) == 1, "expected exactly one exported device");
    }
    exact(s, device, INFO_LEN, 0);
    unsigned speed = be32(device + 296);
    require(!memcmp(device + 256, t->busid, sizeof(t->busid)) &&
            be32(device + 288) == t->bus && be32(device + 292) == t->port &&
            be32(device + 300) == ((t->vendor << 16) | t->product), "unexpected device");
    require(speed == 1 || speed == 2 || speed == 3 || speed == 5 || speed == 6,
            "unsupported USB speed");
    require(device[306] != 9, "USB hubs are not supported");
    if (!importing) {
        unsigned char iface[4];
        for (unsigned i = 0; i < device[311]; i++) {
            exact(s, iface, sizeof(iface), 0);
            require(iface[0] != 9, "USB hub interface is not supported");
        }
    }
    return speed;
}

static int same_device(const unsigned char *listed, const unsigned char *imported) {
    // usbipd-win queries the active configuration (309) and optional interface
    // list (311) separately. Neither is stable between DEVLIST and IMPORT.
    // Keep the opaque Windows path (it may include a serial) and bNumConfigurations.
    return !memcmp(listed, imported, 309) && listed[310] == imported[310];
}

int main(int argc, char **argv) {
    alarm(25);
    require(argc == 4, "usage: attach <socket> <bus-port> <vid:pid> | attach detach <port> <devid>");
    if (!strcmp(argv[1], "detach")) {
        detach(argv[2], argv[3]);
        return 0;
    }
    struct target t = parse_target(argv[2], argv[3]);
    unsigned char token[64];
    read_token(token);
    FILE *mode = fopen("/sys/fs/selinux/enforce", "r");
    require(mode && fgetc(mode) == '1', "SELinux Enforcing required");
    fclose(mode);
    int ctl = open(VHCI "attach", O_WRONLY | O_CLOEXEC);
    check(ctl >= 0, "open VHCI");
    unsigned char listed[INFO_LEN], imported[INFO_LEN];
    int listing = open_peer(argv[1]);
    unsigned speed = exchange(listing, &t, 0, listed, token);
    close(listing);
    int port = status(speed, 0, 0);
    int s = open_peer(argv[1]);
    policy(s);
    exchange(s, &t, 1, imported, token);
    for (size_t i = 0; i < sizeof(token); i++) ((volatile unsigned char *)token)[i] = 0;
    require(same_device(listed, imported), "device identity changed during import");
    require(port == status(speed, 0, 0), "VHCI changed during import");
    unsigned devid = (t.bus << 16) | t.port;
    char line[80];
    int n = snprintf(line, sizeof(line), "%d %d %u %u\n", port, s, devid, speed);
    check(write(ctl, line, n) == n, "VHCI attach");
    close(ctl);
    close(s);
    printf("ATTACHED %d %08x\n", port, devid);
    return 0;
}
