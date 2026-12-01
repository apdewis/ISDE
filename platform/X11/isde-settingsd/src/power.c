#define _POSIX_C_SOURCE 200809L
/*
 * power.c — DPMS/screen-saver timeouts, org.freedesktop.ScreenSaver inhibit,
 * idle lock/suspend, and lid-close action
 */
#include "settingsd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xcb/screensaver.h>

#include "isde-config.h"
#include "dpms.h"

#define SCREENSAVER_DBUS_IFACE "org.freedesktop.ScreenSaver"
#define SCREENSAVER_DBUS_PATH  "/org/freedesktop/ScreenSaver"
#define SCREENSAVER_DBUS_NAME  "org.freedesktop.ScreenSaver"

/* ---------- DM D-Bus helper ---------- */

static void dm_dbus_call(const char *method)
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

/* ---------- apply power settings from config ---------- */

static LidAction parse_lid_action(const char *s)
{
    if (strcmp(s, "hibernate") == 0) { return LID_ACTION_HIBERNATE; }
    if (strcmp(s, "lock") == 0)      { return LID_ACTION_LOCK; }
    if (strcmp(s, "nothing") == 0)   { return LID_ACTION_NOTHING; }
    return LID_ACTION_SUSPEND;
}

/* Apply screen-blanking state based on active inhibitors.  With one or more
 * inhibitors held (e.g. a browser playing video) both DPMS and the X built-in
 * screen saver are disabled; otherwise the configured screen_off timeout is
 * restored. */
static void update_blanking_inhibit(Settingsd *sd)
{
    xcb_connection_t *conn = sd->conn;

    if (sd->inhibit_count > 0) {
        isde_dpms_set_timeouts(conn, 0, 0, 0);
        xcb_set_screen_saver(conn, 0, 0,
                             XCB_BLANKING_DEFAULT, XCB_EXPOSURES_DEFAULT);
    } else {
        isde_dpms_set_timeouts(conn, sd->screen_off_sec,
                               sd->screen_off_sec, sd->screen_off_sec);
        xcb_set_screen_saver(conn, -1, 0,
                             XCB_BLANKING_DEFAULT, XCB_EXPOSURES_DEFAULT);
    }
    xcb_flush(conn);
}

void power_apply(Settingsd *sd)
{
    char errbuf[256];
    IsdeConfig *cfg = isde_config_load_xdg("isde.toml", errbuf, sizeof(errbuf));
    if (!cfg) { return; }

    IsdeConfigTable *root = isde_config_root(cfg);

    IsdeConfigTable *sess = isde_config_table(root, "session");
    sd->idle_lock_sec = (int)isde_config_int(sess, "lock_timeout", 0);

    IsdeConfigTable *power = isde_config_table(root, "power");
    if (power) {
        sd->screen_off_sec = (int)isde_config_int(power, "screen_off_sec", 600);
        sd->idle_suspend_sec = (int)isde_config_int(power, "idle_suspend_sec", 0);
        const char *la = isde_config_string(power, "lid_action", "suspend");
        sd->lid_action = parse_lid_action(la);
    }

    isde_config_free(cfg);

    if (power) {
        isde_dpms_set_timeouts(sd->conn, sd->screen_off_sec,
                               sd->screen_off_sec, sd->screen_off_sec);
        xcb_flush(sd->conn);
    }

    /* Idle timer (polls every 10s) — lock and/or suspend */
    if (sd->idle_lock_sec > 0 || sd->idle_suspend_sec > 0) {
        if (sd->idle_deadline_ms == 0) {
            sd->idle_deadline_ms = settingsd_now_ms() + 10000;
        }
    } else {
        sd->idle_deadline_ms = 0;
    }

    fprintf(stderr, "isde-settingsd: power: screen_off=%d idle_suspend=%d "
            "idle_lock=%d lid_action=%d\n", sd->screen_off_sec,
            sd->idle_suspend_sec, sd->idle_lock_sec, (int)sd->lid_action);
}

/* ---------- idle lock/suspend timer ---------- */

void power_idle_fire(Settingsd *sd)
{
    xcb_connection_t *conn = sd->conn;
    sd->idle_deadline_ms = settingsd_now_ms() + 10000;  /* re-arm: poll every 10s */

    if (sd->inhibit_count > 0) {
        return;
    }

    if (sd->idle_lock_sec > 0 || sd->idle_suspend_sec > 0) {
        xcb_screensaver_query_info_cookie_t cookie =
            xcb_screensaver_query_info(conn, sd->root);
        xcb_screensaver_query_info_reply_t *reply =
            xcb_screensaver_query_info_reply(conn, cookie, NULL);
        if (reply) {
            int idle_sec = reply->ms_since_user_input / 1000;
            free(reply);
            if (sd->idle_lock_sec > 0 && idle_sec >= sd->idle_lock_sec) {
                dm_dbus_call("Lock");
            }
            if (sd->idle_suspend_sec > 0 && idle_sec >= sd->idle_suspend_sec) {
                fprintf(stderr, "isde-settingsd: idle %ds >= %ds, suspending\n",
                        idle_sec, sd->idle_suspend_sec);
                dm_dbus_call("Suspend");
            }
        }
    }
}

/* ---------- org.freedesktop.ScreenSaver inhibit ---------- */

static DBusHandlerResult
screensaver_message_handler(DBusConnection *conn, DBusMessage *msg,
                            void *user_data)
{
    Settingsd *sd = (Settingsd *)user_data;

    if (dbus_message_is_method_call(msg, SCREENSAVER_DBUS_IFACE, "Inhibit")) {
        const char *app = NULL;
        const char *reason = NULL;
        if (!dbus_message_get_args(msg, NULL,
                                   DBUS_TYPE_STRING, &app,
                                   DBUS_TYPE_STRING, &reason,
                                   DBUS_TYPE_INVALID)) {
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }
        if (sd->inhibit_count >= 32) {
            DBusMessage *err = dbus_message_new_error(msg,
                DBUS_ERROR_LIMITS_EXCEEDED, "too many inhibitors");
            dbus_connection_send(conn, err, NULL);
            dbus_message_unref(err);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        uint32_t cookie = ++sd->next_cookie;
        const char *sender = dbus_message_get_sender(msg);
        int idx = sd->inhibit_count++;
        sd->inhibit_cookies[idx] = cookie;
        snprintf(sd->inhibit_owners[idx], sizeof(sd->inhibit_owners[idx]),
                 "%s", sender ? sender : "");
        fprintf(stderr, "isde-settingsd: screensaver inhibit by '%s': %s "
                "(cookie %u, active %d)\n", app, reason, cookie,
                sd->inhibit_count);
        update_blanking_inhibit(sd);

        DBusMessage *reply = dbus_message_new_method_return(msg);
        dbus_message_append_args(reply,
                                 DBUS_TYPE_UINT32, &cookie,
                                 DBUS_TYPE_INVALID);
        dbus_connection_send(conn, reply, NULL);
        dbus_message_unref(reply);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (dbus_message_is_method_call(msg, SCREENSAVER_DBUS_IFACE, "UnInhibit")) {
        uint32_t cookie = 0;
        if (!dbus_message_get_args(msg, NULL,
                                   DBUS_TYPE_UINT32, &cookie,
                                   DBUS_TYPE_INVALID)) {
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }
        for (int i = 0; i < sd->inhibit_count; i++) {
            if (sd->inhibit_cookies[i] == cookie) {
                int last = --sd->inhibit_count;
                sd->inhibit_cookies[i] = sd->inhibit_cookies[last];
                memcpy(sd->inhibit_owners[i], sd->inhibit_owners[last],
                       sizeof(sd->inhibit_owners[i]));
                fprintf(stderr, "isde-settingsd: screensaver uninhibit "
                        "cookie %u (active %d)\n", cookie,
                        sd->inhibit_count);
                update_blanking_inhibit(sd);
                break;
            }
        }
        DBusMessage *reply = dbus_message_new_method_return(msg);
        dbus_connection_send(conn, reply, NULL);
        dbus_message_unref(reply);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

static const DBusObjectPathVTable screensaver_vtable = {
    .message_function = screensaver_message_handler
};

/* Drop any inhibitors held by a bus name that has vanished (e.g. a browser
 * that crashed without calling UnInhibit), so blanking is not wedged off. */
static DBusHandlerResult
session_bus_filter(DBusConnection *conn, DBusMessage *msg, void *user_data)
{
    (void)conn;
    Settingsd *sd = (Settingsd *)user_data;

    if (dbus_message_is_signal(msg, DBUS_INTERFACE_DBUS, "NameOwnerChanged")) {
        const char *name = NULL;
        const char *old_owner = NULL;
        const char *new_owner = NULL;
        if (!dbus_message_get_args(msg, NULL,
                                   DBUS_TYPE_STRING, &name,
                                   DBUS_TYPE_STRING, &old_owner,
                                   DBUS_TYPE_STRING, &new_owner,
                                   DBUS_TYPE_INVALID)) {
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }
        if (new_owner && new_owner[0] != '\0') {
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;  /* name acquired */
        }

        int removed = 0;
        for (int i = 0; i < sd->inhibit_count; ) {
            if (name && strcmp(sd->inhibit_owners[i], name) == 0) {
                fprintf(stderr, "isde-settingsd: dropping inhibitor cookie %u "
                        "(owner '%s' gone)\n", sd->inhibit_cookies[i], name);
                int last = --sd->inhibit_count;
                sd->inhibit_cookies[i] = sd->inhibit_cookies[last];
                memcpy(sd->inhibit_owners[i], sd->inhibit_owners[last],
                       sizeof(sd->inhibit_owners[i]));
                removed = 1;
            } else {
                i++;
            }
        }
        if (removed) {
            update_blanking_inhibit(sd);
        }
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

static void init_screensaver_service(Settingsd *sd)
{
    DBusError err;
    dbus_error_init(&err);
    DBusConnection *conn = dbus_bus_get(DBUS_BUS_SESSION, &err);
    if (!conn) {
        fprintf(stderr, "isde-settingsd: screensaver service: %s\n",
                err.message ? err.message : "cannot connect");
        dbus_error_free(&err);
        return;
    }

    int ret = dbus_bus_request_name(conn, SCREENSAVER_DBUS_NAME,
                                    DBUS_NAME_FLAG_DO_NOT_QUEUE, &err);
    if (ret != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        fprintf(stderr, "isde-settingsd: cannot own %s: %s\n",
                SCREENSAVER_DBUS_NAME,
                dbus_error_is_set(&err) ? err.message : "already owned");
        dbus_error_free(&err);
        dbus_connection_unref(conn);
        return;
    }

    dbus_connection_set_exit_on_disconnect(conn, FALSE);

    dbus_connection_register_object_path(conn, SCREENSAVER_DBUS_PATH,
                                         &screensaver_vtable, sd);
    dbus_connection_register_object_path(conn, "/ScreenSaver",
                                         &screensaver_vtable, sd);

    /* Watch for inhibitor owners disconnecting (name-lost only). */
    dbus_connection_add_filter(conn, session_bus_filter, sd, NULL);
    dbus_bus_add_match(conn,
        "type='signal',"
        "interface='" DBUS_INTERFACE_DBUS "',"
        "member='NameOwnerChanged',"
        "arg2=''",
        &err);
    if (dbus_error_is_set(&err)) {
        fprintf(stderr, "isde-settingsd: D-Bus match (owner): %s\n",
                err.message);
        dbus_error_free(&err);
    }

    sd->session_bus = conn;
    fprintf(stderr, "isde-settingsd: screensaver inhibit service active\n");
}

/* ---------- System bus: LidSwitchChanged signal ---------- */

static DBusHandlerResult
system_bus_filter(DBusConnection *conn, DBusMessage *msg, void *user_data)
{
    (void)conn;
    Settingsd *sd = (Settingsd *)user_data;

    if (dbus_message_is_signal(msg, "org.isde.DisplayManager",
                               "LidSwitchChanged")) {
        dbus_bool_t closed = FALSE;
        if (dbus_message_get_args(msg, NULL,
                                  DBUS_TYPE_BOOLEAN, &closed,
                                  DBUS_TYPE_INVALID) && closed) {
            fprintf(stderr, "isde-settingsd: lid closed, action=%d\n",
                    (int)sd->lid_action);
            switch (sd->lid_action) {
            case LID_ACTION_SUSPEND:
                dm_dbus_call("Suspend");
                break;
            case LID_ACTION_HIBERNATE:
                dm_dbus_call("Suspend");
                break;
            case LID_ACTION_LOCK:
                dm_dbus_call("Lock");
                break;
            case LID_ACTION_NOTHING:
                break;
            }
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

static void init_system_bus(Settingsd *sd)
{
    DBusError err;
    dbus_error_init(&err);
    sd->system_bus = dbus_bus_get(DBUS_BUS_SYSTEM, &err);
    if (!sd->system_bus) {
        fprintf(stderr, "isde-settingsd: system bus: %s\n",
                err.message ? err.message : "cannot connect");
        dbus_error_free(&err);
        return;
    }

    dbus_connection_set_exit_on_disconnect(sd->system_bus, FALSE);

    /* Subscribe to LidSwitchChanged signals from the DM */
    dbus_bus_add_match(sd->system_bus,
        "type='signal',"
        "interface='org.isde.DisplayManager',"
        "member='LidSwitchChanged'",
        &err);
    if (dbus_error_is_set(&err)) {
        fprintf(stderr, "isde-settingsd: D-Bus match (lid): %s\n",
                err.message);
        dbus_error_free(&err);
    }

    dbus_connection_add_filter(sd->system_bus, system_bus_filter, sd, NULL);
    dbus_error_free(&err);
}

/* ---------- public API ---------- */

void power_init(Settingsd *sd)
{
    init_system_bus(sd);
    init_screensaver_service(sd);
    power_apply(sd);
}

void power_cleanup(Settingsd *sd)
{
    if (sd->system_bus) {
        dbus_connection_remove_filter(sd->system_bus, system_bus_filter, sd);
        dbus_connection_unref(sd->system_bus);
        sd->system_bus = NULL;
    }
    if (sd->session_bus) {
        dbus_connection_remove_filter(sd->session_bus, session_bus_filter, sd);
        dbus_connection_unref(sd->session_bus);
        sd->session_bus = NULL;
    }
}
