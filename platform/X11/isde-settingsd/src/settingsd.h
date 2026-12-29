/*
 * settingsd.h — isde-settingsd internal header
 */
#ifndef ISDE_SETTINGSD_H
#define ISDE_SETTINGSD_H

#include <stdint.h>
#include <xcb/xcb.h>
#include <dbus/dbus.h>

#include "dbus.h"
#include "xsettings.h"

#ifdef ISDE_HAVE_UDEV
struct udev;
struct udev_monitor;
#endif

/* Lid close action */
typedef enum LidAction {
    LID_ACTION_SUSPEND,
    LID_ACTION_HIBERNATE,
    LID_ACTION_LOCK,
    LID_ACTION_NOTHING
} LidAction;

/* Desktop background mode */
typedef enum BgMode {
    BG_MODE_SOLID,
    BG_MODE_IMAGE
} BgMode;

typedef struct Settingsd {
    xcb_connection_t *conn;
    int               screen_num;
    xcb_screen_t     *screen;
    xcb_window_t      root;

    /* D-Bus */
    IsdeDBus         *dbus;           /* SettingsChanged subscription */
    DBusConnection   *session_bus;    /* org.freedesktop.ScreenSaver service */
    DBusConnection   *system_bus;     /* DM LidSwitchChanged signal */

    /* XSETTINGS manager */
    XSettings        *xsettings;

    /* Xft.dpi last published (0 = scale not configured, -1 = never) */
    int               dpi;

    /* Display (RandR + udev hotplug) */
    int               randr_ok;
    uint8_t           randr_event_base;
#ifdef ISDE_HAVE_UDEV
    struct udev      *udev;
    struct udev_monitor *udev_mon;
#endif
    int               no_outputs;

    /* Power settings (cached from [power] config) */
    int               screen_off_sec;   /* DPMS/screen-saver timeout to restore */
    int               idle_suspend_sec;
    LidAction         lid_action;
    long long         idle_deadline_ms; /* CLOCK_MONOTONIC ms, 0 = disarmed */

    /* Screen lock settings (cached from [lock] config) */
    int               idle_lock_sec;
    long long         lock_deadline_ms; /* CLOCK_MONOTONIC ms, 0 = disarmed */

    /* Screensaver inhibit (org.freedesktop.ScreenSaver) */
    uint32_t          inhibit_cookies[32];
    char              inhibit_owners[32][64];  /* bus name that holds each cookie */
    int               inhibit_count;
    uint32_t          next_cookie;

    /* Desktop background */
    BgMode            bg_mode;
    uint32_t          bg_color;       /* 0xRRGGBB */
    char             *bg_image_path;
} Settingsd;

/* ---------- main.c ---------- */
long long settingsd_now_ms(void);
/* Call a method on org.isde.DisplayManager (system bus), fire-and-forget. */
void settingsd_dm_call(const char *method);

/* ---------- theme.c ---------- */
/* Reload the theme and publish RESOURCE_MANAGER and XSETTINGS.
 * Returns 1 if the published Xft.dpi changed from a previous publish. */
int  theme_publish(Settingsd *sd);
/* Publish XSETTINGS only (settings that are not X resources). */
void theme_publish_xsettings(Settingsd *sd);

/* ---------- input.c ---------- */
void input_apply(Settingsd *sd);

/* ---------- display.c ---------- */
int  display_init(Settingsd *sd);
void display_cleanup(Settingsd *sd);
int  display_udev_fd(Settingsd *sd);
void display_reload(Settingsd *sd);
int  display_is_randr_event(Settingsd *sd, xcb_generic_event_t *ev);
int  display_udev_pending(Settingsd *sd);
void display_hotplug(Settingsd *sd, int got_randr, int got_hotplug);
void display_probe(Settingsd *sd);

/* ---------- power.c ---------- */
void power_init(Settingsd *sd);
void power_cleanup(Settingsd *sd);
void power_apply(Settingsd *sd);
void power_idle_fire(Settingsd *sd);

/* ---------- lock.c ---------- */
void lock_apply(Settingsd *sd);
void lock_idle_fire(Settingsd *sd);

/* ---------- background.c ---------- */
void background_apply(Settingsd *sd);
void background_cleanup(Settingsd *sd);

#endif /* ISDE_SETTINGSD_H */
