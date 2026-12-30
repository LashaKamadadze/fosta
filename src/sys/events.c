// What happens to the machine: the network, sleep, the clock.
#include "base/loop.h"
#include "sys/parts.h"
#include "sys/sys.h"
#include <errno.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

typedef struct { void (*fn)(bool, void *); void *user; } NetWatcher;
typedef struct { LoopFn fn; void *user; } Watcher;
typedef Vec(Watcher) Watchers;

static struct {
    Vec(NetWatcher) net;
    int link, settle;       // the netlink socket + 1, a timer
    bool up;
    u64 routes;
    Watchers wake, clock;
    int alarm;              // a timerfd + 1
    double asleep, woke;    // seconds spent sleeping since boot; when we last told of a waking
    Bus *system;
    bool started;
} E;

static void tell(const Watchers *w) { for (int i = 0; i < w->n; i++) w->v[i].fn(w->v[i].user); }

// ── The network ─────────────────────────────────────────────────
// A default route is a way out. Which one it is tells us when we move from one network to another
static u64 default_routes(bool *known) {
    char line[512], dev[32], a[64], b[64], gate[64], flags[16];
    u64 h = 0;
    *known = false;
    FILE *f = fopen("/proc/net/route", "re");
    if (f) {
        *known = true;
        while (fgets(line, sizeof line, f)) { // device, destination, gateway, flags, ..., mask
            if (sscanf(line, "%31s %63s %63s %15s %*s %*s %*s %63s", dev, a, gate, flags, b) != 5 || strcmp(a, "00000000") || strcmp(b, "00000000")) continue;
            if (strtoul(flags, NULL, 16) & 1 && !(strtoul(flags, NULL, 16) & 0x200)) h += hash_str(dev) ^ hash_str(gate) * 31;
        }
        fclose(f);
    }
    f = fopen("/proc/net/ipv6_route", "re");
    if (f) {
        *known = true;
        while (fgets(line, sizeof line, f)) { // destination, length, source, length, gateway, metric, references, use, flags, device
            if (sscanf(line, "%63s %15s %*s %*s %63s %*s %*s %*s %15s %31s", a, b, gate, flags, dev) != 5 || strcmp(b, "00") || !strcmp(dev, "lo")) continue;
            if (strspn(a, "0") == 32 && strtoul(flags, NULL, 16) & 1) h += hash_str(dev) ^ hash_str(gate) * 37;
        }
        fclose(f);
    }
    return h;
}
bool sys_network_up(void) {
    bool known;
    u64 h = default_routes(&known);
    return h || !known;
}
static void settled(void *user) {
    (void)user;
    bool known;
    u64 h = default_routes(&known);
    E.settle = 0;
    if (!known || h == E.routes) return;
    E.routes = h;
    E.up = h != 0;
    for (int i = 0; i < E.net.n; i++) E.net.v[i].fn(E.up, E.net.v[i].user);
}
static void on_link(int fd, int revents, void *user) {
    (void)revents; (void)user;
    char data[8192];
    ssize_t n;
    while ((n = recv(fd, data, sizeof data, MSG_DONTWAIT)) > 0) {} // that something changed is all we need
    if (n < 0 && errno != EAGAIN && errno != EINTR && errno != ENOBUFS) { loop_unwatch(fd); return; }
    if (!E.settle) E.settle = loop_timer(0.4, settled, NULL); // it comes in bursts
}
void sys_on_network(void (*fn)(bool, void *), void *user) {
    vec_push(&E.net, ((NetWatcher){fn, user}));
    if (E.link) return;
    struct sockaddr_nl a = {.nl_family = AF_NETLINK,
        .nl_groups = RTMGRP_LINK | RTMGRP_IPV4_IFADDR | RTMGRP_IPV6_IFADDR | RTMGRP_IPV4_ROUTE | RTMGRP_IPV6_ROUTE};
    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_ROUTE);
    if (fd < 0) return;
    if (bind(fd, (struct sockaddr *)&a, sizeof a)) { close(fd); return; }
    bool known;
    E.link = fd + 1;
    E.routes = default_routes(&known);
    E.up = E.routes != 0;
    loop_watch(fd, POLLIN, on_link, NULL);
}

// ── Sleep and the clock ─────────────────────────────────────────
static double clock_at(clockid_t c) {
    struct timespec t;
    clock_gettime(c, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}
static double slept(void) { return clock_at(CLOCK_BOOTTIME) - clock_at(CLOCK_MONOTONIC); }
static void woke(void) { // told by logind, by the clock, or by both
    if (E.woke && clock_at(CLOCK_BOOTTIME) - E.woke < 5) return;
    E.woke = clock_at(CLOCK_BOOTTIME);
    tell(&E.wake);
}
// A timer that never ends, but is cancelled when the clock is set, which the kernel also does on waking up
static void arm(int fd) {
    struct itimerspec far = {.it_value = {.tv_sec = time(NULL) + 10 * 365 * 86400LL}};
    timerfd_settime(fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &far, NULL);
}
static void on_clock_set(int fd, int revents, void *user) {
    (void)revents; (void)user;
    u64 n;
    if (read(fd, &n, sizeof n) < 0 && errno == EAGAIN) return;
    arm(fd);
    double s = slept();
    bool sleeping = s - E.asleep > 1;
    E.asleep = s;
    if (sleeping) woke();
    tell(&E.clock);
}
static void on_sleep(Bus *b, const Msg *m, void *user) {
    (void)b; (void)user;
    Rd r = msg_read(m);
    bool going;
    if (rd_get(&r, "b", &going) && !going) woke();
}
static void on_zone(Bus *b, const Msg *m, void *user) {
    (void)b; (void)user;
    Rd r = msg_read(m), props, v;
    if (!rd_get(&r, "s", NULL) || !rd_into(&r, &props) || !rd_find(props, "Timezone", &v)) return;
    tzset();
    tell(&E.clock);
}
static void start(void) {
    if (E.started) return;
    E.started = true;
    E.asleep = slept();
    int fd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC | TFD_NONBLOCK);
    if (fd >= 0) {
        E.alarm = fd + 1;
        arm(fd);
        loop_watch(fd, POLLIN, on_clock_set, NULL);
    }
    char *address = dbus_system_address();
    E.system = bus_open(address, true);
    free(address);
    if (!E.system) return;
    bus_match(E.system, "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "PrepareForSleep", on_sleep, NULL);
    bus_match(E.system, "org.freedesktop.timedate1", "/org/freedesktop/timedate1", "org.freedesktop.DBus.Properties", "PropertiesChanged", on_zone, NULL);
}
void sys_on_wake(LoopFn fn, void *user) { vec_push(&E.wake, ((Watcher){fn, user})); start(); }
void sys_on_clock(LoopFn fn, void *user) { vec_push(&E.clock, ((Watcher){fn, user})); start(); }

void events_end(void) {
    int fds[2] = {E.link, E.alarm};
    for (int i = 0; i < 2; i++) if (fds[i]) loop_unwatch(fds[i] - 1), close(fds[i] - 1);
    loop_cancel(E.settle);
    bus_close(E.system);
    vec_free(&E.net); vec_free(&E.wake); vec_free(&E.clock);
    memset(&E, 0, sizeof E);
}
