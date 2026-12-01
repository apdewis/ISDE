#define _POSIX_C_SOURCE 200809L
/*
 * input.c — pointer acceleration and keyboard repeat from [input]/[keyboard]
 */
#include "settingsd.h"

#include <stdio.h>
#include <string.h>
#include <xcb/xkb.h>

#include "isde-config.h"

void input_apply(Settingsd *sd)
{
    char errbuf[256];

    IsdeConfig *cfg = isde_config_load_xdg("isde.toml", errbuf, sizeof(errbuf));
    if (!cfg) { return; }

    IsdeConfigTable *root = isde_config_root(cfg);
    IsdeConfigTable *input = isde_config_table(root, "input");
    if (!input) { isde_config_free(cfg); return; }

    int accel     = (int)isde_config_int(input, "mouse_acceleration", -1);
    int threshold = (int)isde_config_int(input, "mouse_threshold", -1);

    IsdeConfigTable *kb = isde_config_table(root, "keyboard");
    int rep_delay = kb ? (int)isde_config_int(kb, "repeat_delay", -1) : -1;
    int rep_int   = kb ? (int)isde_config_int(kb, "repeat_interval", -1) : -1;
    isde_config_free(cfg);

    xcb_connection_t *conn = sd->conn;

    /* Mouse acceleration and threshold */
    if (accel > 0 || threshold > 0) {
        xcb_change_pointer_control(conn,
            accel > 0 ? accel : 2,   /* numerator */
            1,                        /* denominator */
            threshold > 0 ? threshold : 4,
            accel > 0,
            threshold > 0);
        fprintf(stderr, "isde-settingsd: mouse accel=%d threshold=%d\n",
                accel, threshold);
    }

    /* Keyboard repeat */
    if (rep_delay > 0 || rep_int > 0) {
        /* Initialize XKB extension */
        xcb_xkb_use_extension(conn, 1, 0);

        uint8_t per_key_repeat[32];
        memset(per_key_repeat, 0xFF, sizeof(per_key_repeat));

        xcb_xkb_set_controls(conn,
            XCB_XKB_ID_USE_CORE_KBD,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            rep_delay > 0 ? rep_delay : 300,
            rep_int > 0 ? rep_int : 30,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            XCB_XKB_BOOL_CTRL_REPEAT_KEYS,
            0,
            per_key_repeat);
        fprintf(stderr, "isde-settingsd: keyboard repeat delay=%d "
                "interval=%d\n", rep_delay, rep_int);
    }

    xcb_flush(conn);
}
