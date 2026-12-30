// A keyboard, a mouse and an input method for wlroots compositors, driven by
// lines on standard input: what a user would do, for wl_sway.sh.
// wl_input KEYMAP_FILE [SEAT_NAME]
#include "base/loop.h"
#include "wl/plat.h"
#include "wl/wire.h"
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

static u32 registry, seat, vk_manager, vp_manager, im_manager, keyboard, pointer, method, dones;
static bool synced;

static void ignore(u32 id UNUSED, int op UNUSED, Msg *m UNUSED, void *user UNUSED) {}
static u32 bind(u32 name, const char *iface, u32 version) {
    u32 id = wire_new(ignore, NULL, -1);
    wire_send(registry, 0, "usun", name, iface, version, id);
    return id;
}
static u32 found[8];
static int nfound;
static const char *seat_name;
static void on_seat(u32 id, int op, Msg *m, void *user UNUSED) {
    if (op == 1 && (!seat || (seat_name && !strcmp(msg_str(m), seat_name)))) seat = id;
}
static void on_registry(u32 id UNUSED, int op, Msg *m, void *user UNUSED) {
    if (op) return;
    u32 name = msg_u32(m);
    const char *iface = msg_str(m);
    if (!strcmp(iface, "wl_seat")) {
        u32 *this = &found[nfound < COUNT(found) ? nfound++ : 0];
        *this = wire_new(on_seat, NULL, -1);
        wire_send(registry, 0, "usun", name, iface, 2u, *this);
    }
    if (!strcmp(iface, "zwp_virtual_keyboard_manager_v1")) vk_manager = bind(name, iface, 1);
    if (!strcmp(iface, "zwlr_virtual_pointer_manager_v1")) vp_manager = bind(name, iface, 1);
    if (!strcmp(iface, "zwp_input_method_manager_v2")) im_manager = bind(name, iface, 1);
}
static void on_method(u32 id UNUSED, int op, Msg *m, void *user UNUSED) {
    if (op == 0) puts("method activate");
    if (op == 1) puts("method deactivate");
    if (op == 2) { const char *s = msg_str(m); u32 cursor = msg_u32(m); printf("method around [%s] %u\n", s, cursor); }
    if (op == 5) dones++;
    if (op == 6) puts("method unavailable");
    fflush(stdout);
}
static void on_sync(u32 id, int op UNUSED, Msg *m UNUSED, void *user UNUSED) { synced = true; wire_dead(id); }
static void roundtrip(void) {
    synced = false;
    wire_send(1, 0, "n", wire_new(on_sync, NULL, -1));
    while (!synced) if (!wire_wait(5)) die("no answer");
}
static u32 ms(void) { return (u32)(now_s() * 1000); }

static void line(const char *s) {
    unsigned a, b, c, d;
    double x, y;
    char text[256];
    if (sscanf(s, "key %u %u", &a, &b) == 2) wire_send(keyboard, 1, "uuu", ms(), a, b);
    else if (sscanf(s, "tap %u", &a) == 1) { wire_send(keyboard, 1, "uuu", ms(), a, 1u); wire_send(keyboard, 1, "uuu", ms(), a, 0u); }
    else if (sscanf(s, "mods %u %u %u %u", &a, &b, &c, &d) == 4) wire_send(keyboard, 2, "uuuu", a, b, c, d);
    else if (sscanf(s, "move %lf %lf", &x, &y) == 2) { wire_send(pointer, 0, "uff", ms(), x, y); wire_send(pointer, 4, ""); }
    else if (sscanf(s, "at %u %u %u %u", &a, &b, &c, &d) == 4) { wire_send(pointer, 1, "uuuuu", ms(), a, b, c, d); wire_send(pointer, 4, ""); }
    else if (sscanf(s, "button %u %u", &a, &b) == 2) { wire_send(pointer, 2, "uuu", ms(), a, b); wire_send(pointer, 4, ""); }
    else if (sscanf(s, "wheel %lf", &x) == 1) {
        wire_send(pointer, 5, "u", 0u);
        wire_send(pointer, 7, "uufi", ms(), 0u, x * 15, (int)x);
        wire_send(pointer, 4, "");
    } else if (sscanf(s, "finger %lf %lf", &x, &y) == 2) {
        wire_send(pointer, 5, "u", 1u);
        if (x != 0) wire_send(pointer, 3, "uuf", ms(), 1u, x);
        if (y != 0) wire_send(pointer, 3, "uuf", ms(), 0u, y);
        if (x == 0 && y == 0) wire_send(pointer, 6, "uu", ms(), 0u);
        wire_send(pointer, 4, "");
    } else if (sscanf(s, "commit %255[^\n]", text) == 1) { wire_send(method, 0, "s", text); wire_send(method, 3, "u", dones); }
    else if (sscanf(s, "preedit %255[^\n]", text) == 1) { wire_send(method, 1, "sii", text, (int)strlen(text), (int)strlen(text)); wire_send(method, 3, "u", dones); }
    else if (sscanf(s, "erase %u %u", &a, &b) == 2) { wire_send(method, 2, "uu", a, b); wire_send(method, 3, "u", dones); }
    else if (!strcmp(s, "method") && im_manager) { method = wire_new(on_method, NULL, -1); wire_send(im_manager, 0, "on", seat, method); }
    else printf("unknown %s\n", s);
    roundtrip();
    puts("ok");
    fflush(stdout);
}
static void on_stdin(int fd, int ev UNUSED, void *user UNUSED) {
    static char buf[4096];
    static size_t n;
    ssize_t r = read(fd, buf + n, sizeof buf - n - 1);
    if (r <= 0) { loop_quit(); return; }
    n += (size_t)r;
    buf[n] = 0;
    for (char *nl; (nl = strchr(buf, '\n'));) {
        *nl = 0;
        line(buf);
        n -= (size_t)(nl + 1 - buf);
        memmove(buf, nl + 1, n + 1);
    }
}
static void flush(void *user UNUSED) { wire_flush(); }

int main(int argc, char **argv) {
    Buf map = {0};
    if (argc > 2) seat_name = argv[2];
    if (argc < 2 || !read_file(argv[1], &map)) die("usage: wl_input KEYMAP_FILE");
    loop_init();
    if (!wire_connect()) die("no compositor");
    registry = wire_new(on_registry, NULL, -1);
    wire_send(1, 1, "n", registry);
    roundtrip();
    roundtrip();
    if (!vk_manager || !vp_manager) die("no virtual input here");
    keyboard = wire_new(ignore, NULL, -1);
    wire_send(vk_manager, 0, "on", seat, keyboard);
    int fd = memfd_create("keymap", MFD_CLOEXEC);
    if (write(fd, map.p, map.n + 1) < 0) die("memfd");
    wire_send(keyboard, 0, "uhu", 1u, fd, (u32)map.n + 1);
    pointer = wire_new(ignore, NULL, -1);
    wire_send(vp_manager, 0, "on", seat, pointer);
    roundtrip();
    puts("ready");
    fflush(stdout);
    loop_watch(0, POLLIN, on_stdin, NULL);
    loop_before_sleep(flush, NULL);
    loop_run();
    return 0;
}
