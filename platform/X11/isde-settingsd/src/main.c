#define _POSIX_C_SOURCE 200809L
/*
 * isde-settingsd — ISDE settings daemon
 *
 * Applies every isde.toml setting that lives in the X server and owns the
 * desktop-wide settings protocols:
 *   theme.c      RESOURCE_MANAGER (theme, fonts, cursor, Xft.dpi) + XSETTINGS
 *   input.c      pointer acceleration, keyboard repeat
 *   display.c    RandR output configuration, udev/RandR hotplug
 *   power.c      DPMS, ScreenSaver inhibit, idle suspend, lid action
 *   lock.c       idle screen lock
 *   background.c desktop background
 *
 * Reload triggers: org.isde.Settings.SettingsChanged (by section) and SIGHUP
 * (everything).
 */
#include "settingsd.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
    RELOAD_THEME      = 1 << 0,
    RELOAD_INPUT      = 1 << 1,
    RELOAD_DISPLAY    = 1 << 2,
    RELOAD_POWER      = 1 << 3,
    RELOAD_BACKGROUND = 1 << 4,
    RELOAD_LOCK       = 1 << 5,
    RELOAD_ALL        = 0x3F
};

static volatile sig_atomic_t reload_flag;
static volatile sig_atomic_t quit_flag;
static unsigned pending_reload;

static void on_sighup(int sig)  { (void)sig; reload_flag = 1; }
static void on_sigterm(int sig) { (void)sig; quit_flag = 1; }

long long settingsd_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void settingsd_dm_call(const char *method)
{
    DBusError err;
    dbus_error_init(&err);
    DBusConnection *conn = dbus_bus_get(DBUS_BUS_SYSTEM, &err);
    if (!conn) {
        fprintf(stderr, "isde-settingsd: D-Bus: %s\n",
                err.message ? err.message : "cannot connect");
        dbus_error_free(&err);
        return;
    }

    DBusMessage *msg = dbus_message_new_method_call(
        "org.isde.DisplayManager",
        "/org/isde/DisplayManager",
        "org.isde.DisplayManager",
        method);
    if (msg) {
        dbus_connection_send(conn, msg, NULL);
        dbus_connection_flush(conn);
        dbus_message_unref(msg);
    }
    dbus_connection_unref(conn);
    dbus_error_free(&err);
}

static void on_settings_changed(const char *section, const char *key,
                                void *user_data)
{
    (void)key; (void)user_data;
    if (strcmp(section, "*") == 0) {
        pending_reload |= RELOAD_ALL;
    } else if (strcmp(section, "appearance") == 0 ||
               strcmp(section, "fonts") == 0) {
        pending_reload |= RELOAD_THEME;
    } else if (strcmp(section, "input") == 0 ||
               strcmp(section, "keyboard") == 0) {
        pending_reload |= RELOAD_INPUT;
    } else if (strcmp(section, "display") == 0) {
        pending_reload |= RELOAD_DISPLAY;
    } else if (strcmp(section, "power") == 0) {
        pending_reload |= RELOAD_POWER;
    } else if (strcmp(section, "desktop.background") == 0) {
        pending_reload |= RELOAD_BACKGROUND;
    } else if (strcmp(section, "lock") == 0) {
        pending_reload |= RELOAD_LOCK;
    }
}

/* Publish the theme; when the scale (Xft.dpi) changed, ask the session to
 * restart the WM and panel, which read the scale only at startup. */
static void publish_theme(Settingsd *sd)
{
    if (theme_publish(sd)) {
        fprintf(stderr, "isde-settingsd: scale changed, restarting shell\n");
        isde_dbus_call_method(sd->dbus, ISDE_SESSION_DBUS_SERVICE,
                              ISDE_SESSION_DBUS_PATH,
                              ISDE_SESSION_DBUS_INTERFACE, "RestartShell");
    }
}

static void process_reloads(Settingsd *sd)
{
    unsigned r = pending_reload;
    pending_reload = 0;

    if (r & RELOAD_DISPLAY) {
        display_reload(sd);
    }
    if (r & (RELOAD_THEME | RELOAD_DISPLAY)) {
        publish_theme(sd);
    }
    if (r & RELOAD_INPUT) {
        input_apply(sd);
        if (!(r & (RELOAD_THEME | RELOAD_DISPLAY))) {
            theme_publish_xsettings(sd);
        }
    }
    if (r & RELOAD_POWER) {
        power_apply(sd);
    }
    if (r & RELOAD_BACKGROUND) {
        background_apply(sd);
    }
    if (r & RELOAD_LOCK) {
        lock_apply(sd);
    }
}

static void bus_dispatch(DBusConnection *bus)
{
    if (!bus) return;
    dbus_connection_read_write(bus, 0);
    while (dbus_connection_dispatch(bus) == DBUS_DISPATCH_DATA_REMAINS) {
        /* drain */
    }
}

static int bus_fd(DBusConnection *bus)
{
    int fd = -1;
    if (bus) {
        dbus_connection_get_unix_fd(bus, &fd);
    }
    return fd;
}

static int bus_has_data(DBusConnection *bus)
{
    return bus && dbus_connection_get_dispatch_status(bus) ==
                  DBUS_DISPATCH_DATA_REMAINS;
}

int main(int argc, char *argv[])
{
    (void)argc; (void)argv;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_sighup;
    sigaction(SIGHUP, &sa, NULL);
    sa.sa_handler = on_sigterm;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    setlinebuf(stdout);

    static Settingsd sd;
    sd.dpi = -1;

    sd.conn = xcb_connect(getenv("DISPLAY"), &sd.screen_num);
    if (xcb_connection_has_error(sd.conn)) {
        fprintf(stderr, "isde-settingsd: cannot connect to X\n");
        return 1;
    }

    xcb_screen_iterator_t sit =
        xcb_setup_roots_iterator(xcb_get_setup(sd.conn));
    for (int i = 0; i < sd.screen_num; i++) xcb_screen_next(&sit);
    sd.screen = sit.data;
    sd.root = sd.screen->root;

    sd.dbus = isde_dbus_init();
    if (sd.dbus) {
        isde_dbus_settings_subscribe(sd.dbus, on_settings_changed, &sd);
    }

    /* Theme and input first: the session waits for the XSETTINGS selection
     * before starting the WM and panel, so RESOURCE_MANAGER must be
     * published by the time it is claimed. */
    sd.xsettings = xsettings_new(sd.conn, sd.screen, sd.screen_num);
    theme_publish(&sd);
    input_apply(&sd);
    xsettings_claim(sd.xsettings);

    display_init(&sd);
    power_init(&sd);
    lock_apply(&sd);
    background_apply(&sd);

    int xcb_fd  = xcb_get_file_descriptor(sd.conn);
    int dbus_fd = isde_dbus_get_fd(sd.dbus);
    int sess_fd = bus_fd(sd.session_bus);
    int sys_fd  = bus_fd(sd.system_bus);
    int udev_fd = display_udev_fd(&sd);

    while (!quit_flag) {
        struct pollfd pfds[5];
        int nfds = 0;
        pfds[nfds++] = (struct pollfd){ .fd = xcb_fd, .events = POLLIN };
        if (dbus_fd >= 0)
            pfds[nfds++] = (struct pollfd){ .fd = dbus_fd, .events = POLLIN };
        if (sess_fd >= 0)
            pfds[nfds++] = (struct pollfd){ .fd = sess_fd, .events = POLLIN };
        if (sys_fd >= 0)
            pfds[nfds++] = (struct pollfd){ .fd = sys_fd, .events = POLLIN };
        if (udev_fd >= 0)
            pfds[nfds++] = (struct pollfd){ .fd = udev_fd, .events = POLLIN };

        /* Timeout from the idle suspend/lock timers and the no-outputs probe.
         * libdbus may hold buffered messages that won't re-trigger fd
         * readability, so poll with no wait when a bus still has data to
         * dispatch. */
        int timeout = sd.no_outputs ? 1000 : -1;
        if (sd.idle_deadline_ms > 0) {
            long long left = sd.idle_deadline_ms - settingsd_now_ms();
            if (left < 0) left = 0;
            if (timeout < 0 || left < timeout) timeout = (int)left;
        }
        if (sd.lock_deadline_ms > 0) {
            long long left = sd.lock_deadline_ms - settingsd_now_ms();
            if (left < 0) left = 0;
            if (timeout < 0 || left < timeout) timeout = (int)left;
        }
        if (bus_has_data(sd.session_bus) || bus_has_data(sd.system_bus)) {
            timeout = 0;
        }

        if (poll(pfds, nfds, timeout) < 0 && errno != EINTR) {
            perror("isde-settingsd: poll");
            break;
        }

        isde_dbus_dispatch(sd.dbus);
        bus_dispatch(sd.session_bus);
        bus_dispatch(sd.system_bus);

        if (reload_flag) {
            reload_flag = 0;
            fprintf(stderr, "isde-settingsd: SIGHUP, reloading all settings\n");
            pending_reload |= RELOAD_ALL;
        }
        if (pending_reload) {
            process_reloads(&sd);
        }

        int got_hotplug = display_udev_pending(&sd);

        int got_randr = 0;
        xcb_generic_event_t *ev;
        while ((ev = xcb_poll_for_event(sd.conn))) {
            if (display_is_randr_event(&sd, ev)) {
                got_randr = 1;
            } else {
                xsettings_handle_event(sd.xsettings, ev);
            }
            free(ev);
        }

        if (xcb_connection_has_error(sd.conn)) {
            fprintf(stderr, "isde-settingsd: X connection lost\n");
            break;
        }

        if (got_randr || got_hotplug) {
            display_hotplug(&sd, got_randr, got_hotplug);
        } else if (sd.no_outputs) {
            display_probe(&sd);
        }

        if (sd.idle_deadline_ms > 0 &&
            settingsd_now_ms() >= sd.idle_deadline_ms) {
            power_idle_fire(&sd);
        }
        if (sd.lock_deadline_ms > 0 &&
            settingsd_now_ms() >= sd.lock_deadline_ms) {
            lock_idle_fire(&sd);
        }
    }

    power_cleanup(&sd);
    display_cleanup(&sd);
    background_cleanup(&sd);
    xsettings_free(sd.xsettings);
    isde_dbus_free(sd.dbus);
    xcb_disconnect(sd.conn);
    return 0;
}
