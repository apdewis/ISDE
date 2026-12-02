#define _POSIX_C_SOURCE 200809L
/*
 * lock.c — idle screen lock
 */
#include "settingsd.h"

#include <stdio.h>
#include <stdlib.h>
#include <xcb/screensaver.h>

#include "isde-config.h"

/* ---------- apply lock settings from config ---------- */

void lock_apply(Settingsd *sd)
{
    char errbuf[256];
    IsdeConfig *cfg = isde_config_load_xdg("isde.toml", errbuf, sizeof(errbuf));
    if (!cfg) { return; }

    IsdeConfigTable *root = isde_config_root(cfg);
    IsdeConfigTable *lock = isde_config_table(root, "lock");
    sd->idle_lock_sec = (int)isde_config_int(lock, "idle_lock_sec", 0);

    isde_config_free(cfg);

    /* Idle lock timer (polls every 10s) */
    if (sd->idle_lock_sec > 0) {
        if (sd->lock_deadline_ms == 0) {
            sd->lock_deadline_ms = settingsd_now_ms() + 10000;
        }
    } else {
        sd->lock_deadline_ms = 0;
    }

    fprintf(stderr, "isde-settingsd: lock: idle_lock=%d\n", sd->idle_lock_sec);
}

/* ---------- idle lock timer ---------- */

void lock_idle_fire(Settingsd *sd)
{
    xcb_connection_t *conn = sd->conn;
    sd->lock_deadline_ms = settingsd_now_ms() + 10000;  /* re-arm: poll every 10s */

    if (sd->inhibit_count > 0 || sd->idle_lock_sec <= 0) {
        return;
    }

    xcb_screensaver_query_info_cookie_t cookie =
        xcb_screensaver_query_info(conn, sd->root);
    xcb_screensaver_query_info_reply_t *reply =
        xcb_screensaver_query_info_reply(conn, cookie, NULL);
    if (!reply) {
        return;
    }

    int idle_sec = reply->ms_since_user_input / 1000;
    free(reply);
    if (idle_sec >= sd->idle_lock_sec) {
        settingsd_dm_call("Lock");
    }
}
