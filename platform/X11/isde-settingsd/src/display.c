#define _POSIX_C_SOURCE 200809L
/*
 * display.c — display auto-configuration
 *
 * Three distinct operations:
 *   disable_disconnected() — release CRTCs for physically absent outputs
 *   enable_connected()     — observe/plan/apply: reconfigure any connected
 *                            output whose current state doesn't match the
 *                            desired mode/geometry (handles reconnect races,
 *                            stale CRTCs, and transient set_crtc_config
 *                            failures via a single retry)
 *   apply_config()         — read isde.toml and set modes/positions/primary
 *
 * Event sources:
 *   udev DRM hotplug  → disable_disconnected, then enable_connected
 *   RandR notify      → disable_disconnected, then enable_connected
 *   D-Bus / SIGHUP    → apply_config (user changed settings)
 *   startup           → apply_config
 */
#include "settingsd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xcb/xcb.h>
#include <xcb/randr.h>
#include <xcb/dpms.h>
#ifdef ISDE_HAVE_UDEV
#include <libudev.h>
#endif

#include "isde-config.h"
#include "isde-xdg.h"
#include "randr.h"

static int hash_cmp(const void *a, const void *b)
{
    return strcmp(*(const char **)a, *(const char **)b);
}

/* Build a profile key from the EDID hashes of all connected outputs.
 * The key is a sorted, comma-separated list of hex hashes.
 * Caller must free() the returned string. Returns NULL on failure. */
static char *build_profile_key(xcb_connection_t *conn, xcb_window_t root)
{
    xcb_randr_get_screen_resources_current_reply_t *res =
        xcb_randr_get_screen_resources_current_reply(conn,
            xcb_randr_get_screen_resources_current(conn, root), NULL);
    if (!res) {
        fprintf(stdout, "isde-settingsd: build_profile_key: "
                "get_screen_resources failed\n");
        return NULL;
    }

    xcb_timestamp_t cfg_ts = res->config_timestamp;
    xcb_randr_output_t *outs =
        xcb_randr_get_screen_resources_current_outputs(res);
    int nouts = xcb_randr_get_screen_resources_current_outputs_length(res);

    fprintf(stdout, "isde-settingsd: build_profile_key: %d outputs\n", nouts);

    char **hashes = malloc(nouts * sizeof(char *));
    int nhashes = 0;

    for (int i = 0; i < nouts; i++) {
        xcb_randr_get_output_info_reply_t *oi =
            xcb_randr_get_output_info_reply(conn,
                xcb_randr_get_output_info(conn, outs[i], cfg_ts), NULL);
        if (!oi) continue;

        int namelen = xcb_randr_get_output_info_name_length(oi);
        char oname[64];
        int cplen = namelen < 63 ? namelen : 63;
        memcpy(oname, xcb_randr_get_output_info_name(oi), cplen);
        oname[cplen] = '\0';

        if (oi->connection != XCB_RANDR_CONNECTION_CONNECTED) {
            fprintf(stdout, "isde-settingsd: build_profile_key: "
                    "%s not connected (status %d)\n",
                    oname, oi->connection);
            free(oi);
            continue;
        }
        char *hash = isde_randr_read_edid_hash(conn, outs[i]);
        if (hash) {
            fprintf(stdout, "isde-settingsd: build_profile_key: "
                    "%s edid=%s\n", oname, hash);
            hashes[nhashes++] = hash;
        } else {
            fprintf(stdout, "isde-settingsd: build_profile_key: "
                    "%s connected but no EDID\n", oname);
        }
        free(oi);
    }
    free(res);

    /* Some FreeBSD Xorg drivers expose connected outputs but do not expose
     * EDID.  Match the settings panel's fallback so display profiles still
     * load and save on those systems. */
    if (nhashes == 0) {
        fprintf(stdout, "isde-settingsd: build_profile_key: "
                "no EDID hashes, falling back to output names\n");
        for (int i = 0; i < nouts; i++) {
            xcb_randr_get_output_info_reply_t *oi =
                xcb_randr_get_output_info_reply(conn,
                    xcb_randr_get_output_info(conn, outs[i], cfg_ts), NULL);
            if (!oi) continue;
            if (oi->connection == XCB_RANDR_CONNECTION_CONNECTED) {
                int namelen = xcb_randr_get_output_info_name_length(oi);
                hashes[nhashes++] = strndup(
                    (char *)xcb_randr_get_output_info_name(oi), namelen);
            }
            free(oi);
        }
        if (nhashes == 0) {
            free(hashes);
            return NULL;
        }
    }

    qsort(hashes, nhashes, sizeof(char *), hash_cmp);

    size_t keylen = 0;
    for (int i = 0; i < nhashes; i++)
        keylen += strlen(hashes[i]) + 1;

    char *key = malloc(keylen);
    key[0] = '\0';
    for (int i = 0; i < nhashes; i++) {
        /* '_' keeps the key a valid bare TOML key (',' is not) */
        if (i > 0) strcat(key, "_");
        strcat(key, hashes[i]);
        free(hashes[i]);
    }
    free(hashes);
    return key;
}

/* ---------- disable_disconnected ----------
 * Release CRTCs for outputs that are no longer physically present. */

static void disable_disconnected(xcb_connection_t *conn, xcb_window_t root)
{
    fprintf(stdout, "isde-settingsd: disable_disconnected: enter\n");

    xcb_randr_get_screen_resources_current_reply_t *res =
        xcb_randr_get_screen_resources_current_reply(conn,
            xcb_randr_get_screen_resources_current(conn, root), NULL);
    if (!res) {
        fprintf(stdout, "isde-settingsd: disable_disconnected: "
                "get_screen_resources failed\n");
        return;
    }

    xcb_timestamp_t cfg_ts = res->config_timestamp;
    xcb_randr_output_t *outs =
        xcb_randr_get_screen_resources_current_outputs(res);
    int nouts = xcb_randr_get_screen_resources_current_outputs_length(res);

    for (int i = 0; i < nouts; i++) {
        xcb_randr_get_output_info_reply_t *oi =
            xcb_randr_get_output_info_reply(conn,
                xcb_randr_get_output_info(conn, outs[i], cfg_ts), NULL);
        if (!oi) continue;

        int namelen = xcb_randr_get_output_info_name_length(oi);
        char *name = strndup((char *)xcb_randr_get_output_info_name(oi),
                             namelen);

        if (oi->connection == XCB_RANDR_CONNECTION_CONNECTED) {
            fprintf(stdout, "isde-settingsd: disable_disconnected: "
                    "%s still connected (crtc=%u), skipping\n",
                    name, (unsigned)oi->crtc);
            free(name);
            free(oi);
            continue;
        }
        if (oi->crtc == XCB_NONE) {
            fprintf(stdout, "isde-settingsd: disable_disconnected: "
                    "%s disconnected, no CRTC assigned\n", name);
            free(name);
            free(oi);
            continue;
        }

        xcb_randr_set_crtc_config(conn, oi->crtc,
            XCB_CURRENT_TIME, cfg_ts,
            0, 0, XCB_NONE,
            XCB_RANDR_ROTATION_ROTATE_0, 0, NULL);
        fprintf(stdout, "isde-settingsd: released CRTC %u for "
                "disconnected %s\n", (unsigned)oi->crtc, name);
        free(name);
        free(oi);
    }

    xcb_flush(conn);
    free(res);
}

/* ---------- enable_connected (refactored) ----------
 * Observe → Plan → Apply, so that a single monitor's
 * disconnect/reconnect cycle is handled robustly:
 *
 *   - Current CRTC state is compared against the desired
 *     configuration before any write, so an output the driver
 *     auto-enabled at the wrong mode is reconfigured instead of
 *     blindly skipped.
 *   - cfg_ts is refreshed once before the apply phase and again
 *     on retry, rather than only after a screen resize.
 *   - set_crtc_config failures (stale timestamp / CRTC
 *     contention) trigger a single retry with a fresh timestamp
 *     and fresh CRTC allocation.
 */

typedef enum {
    PLAN_SKIP,   /* not connected / disabled / no usable mode */
    PLAN_KEEP,   /* already at desired state, no write needed  */
    PLAN_APPLY   /* needs set_crtc_config                       */
} plan_action_t;

typedef struct {
    xcb_randr_output_t  id;
    char                name[64];
    int                 connected;
    xcb_randr_crtc_t    bound_crtc;
    int                 crtc_active;
    xcb_randr_mode_t    active_mode;
    int16_t             active_x, active_y;
    uint16_t            active_w, active_h;
    xcb_randr_get_output_info_reply_t *oi;
} output_state_t;

typedef struct {
    plan_action_t    action;
    xcb_randr_mode_t mode;
    int16_t          x, y;
    uint16_t         w, h;
    double           refresh;
    int              is_primary;
} desired_state_t;

static xcb_timestamp_t refresh_cfg_ts(xcb_connection_t *conn,
                                      xcb_window_t root,
                                      xcb_timestamp_t fallback)
{
    xcb_randr_get_screen_resources_current_reply_t *fresh =
        xcb_randr_get_screen_resources_current_reply(conn,
            xcb_randr_get_screen_resources_current(conn, root), NULL);
    xcb_timestamp_t ts = fallback;
    if (fresh) {
        ts = fresh->config_timestamp;
        free(fresh);
    }
    return ts;
}

static void output_get_state(xcb_connection_t *conn, xcb_randr_output_t id,
                             xcb_timestamp_t cfg_ts, output_state_t *st)
{
    memset(st, 0, sizeof(*st));
    st->id = id;
    st->bound_crtc = XCB_NONE;
    st->active_mode = XCB_NONE;

    xcb_randr_get_output_info_reply_t *oi =
        xcb_randr_get_output_info_reply(conn,
            xcb_randr_get_output_info(conn, id, cfg_ts), NULL);
    if (!oi) return;
    st->oi = oi;
    st->connected = (oi->connection == XCB_RANDR_CONNECTION_CONNECTED);

    int namelen = xcb_randr_get_output_info_name_length(oi);
    int cplen = namelen < 63 ? namelen : 63;
    memcpy(st->name, xcb_randr_get_output_info_name(oi), cplen);
    st->name[cplen] = '\0';

    st->bound_crtc = oi->crtc;

    if (oi->crtc != XCB_NONE) {
        xcb_randr_get_crtc_info_reply_t *ci =
            xcb_randr_get_crtc_info_reply(conn,
                xcb_randr_get_crtc_info(conn, oi->crtc, cfg_ts), NULL);
        if (ci) {
            st->crtc_active = (ci->mode != XCB_NONE);
            st->active_mode = ci->mode;
            st->active_x = ci->x;
            st->active_y = ci->y;
            st->active_w = ci->width;
            st->active_h = ci->height;
            free(ci);
        }
    }
}

static xcb_randr_crtc_t acquire_crtc(xcb_connection_t *conn,
                                     const output_state_t *st,
                                     xcb_timestamp_t cfg_ts)
{
    if (st->bound_crtc != XCB_NONE)
        return st->bound_crtc;
    return isde_randr_find_free_crtc(conn, st->oi, cfg_ts);
}

static void plan_output(const output_state_t *st,
                        IsdeConfigTable *outs_tbl,
                        xcb_randr_mode_info_t *mode_infos,
                        int nmi, desired_state_t *out)
{
    memset(out, 0, sizeof(*out));
    out->action = PLAN_SKIP;
    out->mode = XCB_NONE;

    if (!st->connected) return;

    IsdeConfigTable *mon = outs_tbl ?
        isde_config_table(outs_tbl, st->name) : NULL;

    if (mon && !isde_config_bool(mon, "enabled", 1)) return;

    int want_w = mon ? (int)isde_config_int(mon, "width", 0) : 0;
    int want_h = mon ? (int)isde_config_int(mon, "height", 0) : 0;
    int want_x = mon ? (int)isde_config_int(mon, "x", 0) : 0;
    int want_y = mon ? (int)isde_config_int(mon, "y", 0) : 0;
    out->is_primary = mon ? isde_config_bool(mon, "primary", 0) : 0;

    if (want_w <= 0 || want_h <= 0) {
        xcb_randr_mode_t *pref_modes =
            xcb_randr_get_output_info_modes(st->oi);
        if (xcb_randr_get_output_info_modes_length(st->oi) > 0 &&
            st->oi->num_preferred > 0) {
            for (int k = 0; k < nmi; k++) {
                if (mode_infos[k].id == pref_modes[0]) {
                    want_w = mode_infos[k].width;
                    want_h = mode_infos[k].height;
                    break;
                }
            }
        }
    }

    if (want_w <= 0 || want_h <= 0) return;

    out->w = (uint16_t)want_w;
    out->h = (uint16_t)want_h;
    out->x = (int16_t)want_x;
    out->y = (int16_t)want_y;

    xcb_randr_mode_t *out_modes =
        xcb_randr_get_output_info_modes(st->oi);
    int out_nmodes = xcb_randr_get_output_info_modes_length(st->oi);
    for (int m = 0; m < out_nmodes; m++) {
        for (int k = 0; k < nmi; k++) {
            if (mode_infos[k].id != out_modes[m]) continue;
            if (mode_infos[k].width == out->w &&
                mode_infos[k].height == out->h) {
                double r = isde_randr_refresh(&mode_infos[k]);
                if (r > out->refresh) {
                    out->refresh = r;
                    out->mode = mode_infos[k].id;
                }
            }
        }
    }

    if (out->mode == XCB_NONE) return;

    if (st->crtc_active && st->active_mode == out->mode &&
        st->active_x == out->x && st->active_y == out->y &&
        st->active_w == out->w && st->active_h == out->h) {
        out->action = PLAN_KEEP;
        return;
    }

    out->action = PLAN_APPLY;
}

static int apply_desired(xcb_connection_t *conn, xcb_window_t root,
                         const output_state_t *st,
                         const desired_state_t *des, xcb_timestamp_t *cfg_ts)
{
    xcb_randr_crtc_t crtc = acquire_crtc(conn, st, *cfg_ts);
    if (crtc == XCB_NONE) {
        fprintf(stdout, "isde-settingsd: no free CRTC for %s\n", st->name);
        return 0;
    }

    *cfg_ts = refresh_cfg_ts(conn, root, *cfg_ts);

    xcb_randr_output_t out_id = st->id;
    xcb_randr_set_crtc_config_cookie_t ck =
        xcb_randr_set_crtc_config(conn, crtc,
            XCB_CURRENT_TIME, *cfg_ts,
            des->x, des->y, des->mode,
            XCB_RANDR_ROTATION_ROTATE_0,
            1, &out_id);
    xcb_randr_set_crtc_config_reply_t *cr =
        xcb_randr_set_crtc_config_reply(conn, ck, NULL);

    if (!cr || cr->status != XCB_RANDR_SET_CONFIG_SUCCESS) {
        fprintf(stdout, "isde-settingsd: set_crtc_config failed for %s"
                " (status %d), retrying\n",
                st->name, cr ? cr->status : -1);
        free(cr);

        *cfg_ts = refresh_cfg_ts(conn, root, *cfg_ts);
        xcb_randr_crtc_t crtc2 =
            isde_randr_find_free_crtc(conn, st->oi, *cfg_ts);
        if (crtc2 != XCB_NONE)
            crtc = crtc2;

        out_id = st->id;
        ck = xcb_randr_set_crtc_config(conn, crtc,
            XCB_CURRENT_TIME, *cfg_ts,
            des->x, des->y, des->mode,
            XCB_RANDR_ROTATION_ROTATE_0,
            1, &out_id);
        cr = xcb_randr_set_crtc_config_reply(conn, ck, NULL);
        if (!cr || cr->status != XCB_RANDR_SET_CONFIG_SUCCESS) {
            fprintf(stdout, "isde-settingsd: set_crtc_config retry failed"
                    " for %s (status %d)\n",
                    st->name, cr ? cr->status : -1);
            free(cr);
            return 0;
        }
    }

    fprintf(stdout, "isde-settingsd: enabled %s -> %ux%u+%d+%d"
            " @ %.0f Hz (crtc %u)\n",
            st->name, des->w, des->h, des->x, des->y, des->refresh,
            (unsigned)crtc);
    free(cr);
    return 1;
}

static int enable_connected(xcb_connection_t *conn, xcb_window_t root,
                             xcb_screen_t *scr)
{
    fprintf(stdout, "isde-settingsd: enable_connected: enter\n");

    xcb_randr_get_screen_resources_reply_t *res =
        xcb_randr_get_screen_resources_reply(conn,
            xcb_randr_get_screen_resources(conn, root), NULL);
    if (!res) {
        fprintf(stdout, "isde-settingsd: enable_connected: "
                "get_screen_resources failed\n");
        return 0;
    }

    xcb_randr_mode_info_t *mode_infos =
        xcb_randr_get_screen_resources_modes(res);
    int nmi = xcb_randr_get_screen_resources_modes_length(res);
    xcb_timestamp_t cfg_ts = res->config_timestamp;
    xcb_randr_output_t *outs =
        xcb_randr_get_screen_resources_outputs(res);
    int nouts = xcb_randr_get_screen_resources_outputs_length(res);

    fprintf(stdout, "isde-settingsd: enable_connected: "
            "%d outputs, %d modes\n", nouts, nmi);

    char *profile_key = build_profile_key(conn, root);

    IsdeConfigTable *outs_tbl = NULL;
    char errbuf[256];
    IsdeConfig *cfg = isde_config_load_xdg("isde.toml", errbuf, sizeof(errbuf));
    if (cfg && profile_key) {
        IsdeConfigTable *cfg_root = isde_config_root(cfg);
        IsdeConfigTable *disp = isde_config_table(cfg_root, "display");
        IsdeConfigTable *profiles = disp ?
            isde_config_table(disp, "profiles") : NULL;
        IsdeConfigTable *profile = profiles ?
            isde_config_table(profiles, profile_key) : NULL;
        if (profile)
            outs_tbl = isde_config_table(profile, "outputs");
    }

    fprintf(stdout, "isde-settingsd: enable_connected: profile=%s outs_tbl=%s\n",
            profile_key ? profile_key : "(null)",
            outs_tbl ? "found" : "none");

    if (nouts == 0) {
        free(res); free(profile_key); isde_config_free(cfg);
        return 0;
    }

    output_state_t  *states = calloc(nouts, sizeof(output_state_t));
    desired_state_t *plans  = calloc(nouts, sizeof(desired_state_t));
    if (!states || !plans) {
        free(states); free(plans);
        free(res); free(profile_key); isde_config_free(cfg);
        return 0;
    }

    /* ---- Phase A: observe ---- */
    for (int i = 0; i < nouts; i++) {
        output_get_state(conn, outs[i], cfg_ts, &states[i]);
        fprintf(stdout, "isde-settingsd: enable_connected: "
                "%s: connected=%d crtc=%u active=%d mode=%u "
                "%ux%u+%d+%d\n",
                states[i].name, states[i].connected,
                (unsigned)states[i].bound_crtc, states[i].crtc_active,
                (unsigned)states[i].active_mode,
                states[i].active_w, states[i].active_h,
                states[i].active_x, states[i].active_y);
    }

    /* ---- Phase B: plan ---- */
    int n_to_apply = 0;
    for (int i = 0; i < nouts; i++) {
        plan_output(&states[i], outs_tbl, mode_infos, nmi, &plans[i]);
        const char *act = plans[i].action == PLAN_KEEP ? "keep" :
                          plans[i].action == PLAN_APPLY ? "apply" : "skip";
        fprintf(stdout, "isde-settingsd: enable_connected: %s: plan=%s\n",
                states[i].name, act);
        if (plans[i].action == PLAN_APPLY)
            n_to_apply++;
    }

    /* ---- Pre-compute screen resize from all planned geometries ---- */
    if (n_to_apply) {
        xcb_get_geometry_reply_t *rg =
            xcb_get_geometry_reply(conn, xcb_get_geometry(conn, root), NULL);
        uint16_t cur_sw = rg ? rg->width  : scr->width_in_pixels;
        uint16_t cur_sh = rg ? rg->height : scr->height_in_pixels;
        free(rg);

        int need_w = cur_sw, need_h = cur_sh;
        for (int i = 0; i < nouts; i++) {
            int right, bottom;
            if (plans[i].action == PLAN_APPLY) {
                right  = plans[i].x + plans[i].w;
                bottom = plans[i].y + plans[i].h;
            } else if (plans[i].action == PLAN_KEEP) {
                right  = states[i].active_x + states[i].active_w;
                bottom = states[i].active_y + states[i].active_h;
            } else {
                continue;
            }
            if (right  > need_w) need_w = right;
            if (bottom > need_h) need_h = bottom;
        }

        if (need_w > (int)cur_sw || need_h > (int)cur_sh) {
            int mm_w = scr->width_in_pixels > 0 ?
                (need_w * scr->width_in_millimeters) /
                scr->width_in_pixels : need_w;
            int mm_h = scr->height_in_pixels > 0 ?
                (need_h * scr->height_in_millimeters) /
                scr->height_in_pixels : need_h;
            xcb_randr_set_screen_size(conn, root, need_w, need_h, mm_w, mm_h);
        }
    }

    /* ---- Phase C: apply ---- */
    xcb_randr_output_t first_enabled = XCB_NONE;

    for (int i = 0; i < nouts; i++) {
        if (plans[i].action == PLAN_KEEP) {
            if (first_enabled == XCB_NONE)
                first_enabled = outs[i];
            continue;
        }
        if (plans[i].action != PLAN_APPLY)
            continue;

        int ok = apply_desired(conn, root,
                                &states[i], &plans[i], &cfg_ts);
        if (ok && first_enabled == XCB_NONE)
            first_enabled = outs[i];
    }

    if (first_enabled != XCB_NONE)
        xcb_randr_set_output_primary(conn, root, first_enabled);

    /* ---- Shrink screen to the extent of the active CRTCs ----
     * Must follow the apply phase: the server rejects a screen size
     * smaller than any active CRTC. */
    xcb_randr_get_screen_resources_current_reply_t *fit_res =
        xcb_randr_get_screen_resources_current_reply(conn,
            xcb_randr_get_screen_resources_current(conn, root), NULL);
    if (fit_res) {
        xcb_randr_crtc_t *crtcs =
            xcb_randr_get_screen_resources_current_crtcs(fit_res);
        int ncrtcs =
            xcb_randr_get_screen_resources_current_crtcs_length(fit_res);
        int fit_w = 0, fit_h = 0;
        for (int i = 0; i < ncrtcs; i++) {
            xcb_randr_get_crtc_info_reply_t *ci =
                xcb_randr_get_crtc_info_reply(conn,
                    xcb_randr_get_crtc_info(conn, crtcs[i],
                                            fit_res->config_timestamp),
                    NULL);
            if (!ci)
                continue;
            if (ci->mode != XCB_NONE) {
                if (ci->x + ci->width > fit_w)  fit_w = ci->x + ci->width;
                if (ci->y + ci->height > fit_h) fit_h = ci->y + ci->height;
            }
            free(ci);
        }
        free(fit_res);

        xcb_get_geometry_reply_t *rg =
            xcb_get_geometry_reply(conn, xcb_get_geometry(conn, root), NULL);
        if (rg && fit_w > 0 && fit_h > 0 &&
            (fit_w < rg->width || fit_h < rg->height)) {
            int mm_w = scr->width_in_pixels > 0 ?
                (fit_w * scr->width_in_millimeters) /
                scr->width_in_pixels : fit_w;
            int mm_h = scr->height_in_pixels > 0 ?
                (fit_h * scr->height_in_millimeters) /
                scr->height_in_pixels : fit_h;
            fprintf(stdout, "isde-settingsd: enable_connected: shrinking "
                    "screen %dx%d -> %dx%d\n",
                    rg->width, rg->height, fit_w, fit_h);
            xcb_randr_set_screen_size(conn, root, fit_w, fit_h, mm_w, mm_h);
        }
        free(rg);
    }

    fprintf(stdout, "isde-settingsd: enable_connected: done, "
            "first_enabled=%s\n",
            first_enabled != XCB_NONE ? "yes" : "none");

    for (int i = 0; i < nouts; i++)
        free(states[i].oi);
    free(states);
    free(plans);
    xcb_flush(conn);
    free(res);
    free(profile_key);
    isde_config_free(cfg);
    return first_enabled != XCB_NONE;
}

/* ---------- apply_config ----------
 * Full config application from isde.toml: look up the profile matching
 * the current connected monitor combination.  Disable outputs marked
 * off, set modes/positions for all enabled outputs.  When no profile
 * exists, enable all connected outputs at preferred modes with the
 * first as primary.  Used on startup, SIGHUP, and settings-panel
 * changes.  Shares observe/plan/apply helpers with enable_connected. */

static int apply_config(xcb_connection_t *conn, xcb_window_t root,
                         xcb_screen_t *scr)
{
    fprintf(stdout, "isde-settingsd: apply_config: enter\n");

    char errbuf[256];
    IsdeConfig *cfg = isde_config_load_xdg("isde.toml", errbuf, sizeof(errbuf));
    if (!cfg) {
        fprintf(stdout, "isde-settingsd: apply_config: "
                "failed to load isde.toml: %s\n", errbuf);
        return 0;
    }

    char *profile_key = build_profile_key(conn, root);
    fprintf(stdout, "isde-settingsd: apply_config: profile_key=%s\n",
            profile_key ? profile_key : "(null)");

    IsdeConfigTable *cfg_root = isde_config_root(cfg);
    IsdeConfigTable *disp = isde_config_table(cfg_root, "display");
    if (!disp) {
        fprintf(stdout, "isde-settingsd: apply_config: "
                "no [display] section in config\n");
        free(profile_key);
        isde_config_free(cfg);
        return 0;
    }

    IsdeConfigTable *outs_tbl = NULL;
    if (profile_key) {
        IsdeConfigTable *profiles = isde_config_table(disp, "profiles");
        IsdeConfigTable *profile = profiles ?
            isde_config_table(profiles, profile_key) : NULL;
        if (profile)
            outs_tbl = isde_config_table(profile, "outputs");
        fprintf(stdout, "isde-settingsd: apply_config: "
                "profiles=%s profile=%s outs_tbl=%s\n",
                profiles ? "found" : "none",
                profile ? "found" : "none",
                outs_tbl ? "found" : "none");
    }

    if (!outs_tbl) {
        fprintf(stdout, "isde-settingsd: apply_config: no profile for "
                "current monitors%s%s%s, falling back to enable_connected\n",
                profile_key ? " (" : "",
                profile_key ? profile_key : "",
                profile_key ? ")" : "");
        free(profile_key);
        isde_config_free(cfg);
        return enable_connected(conn, root, scr);
    }

    xcb_randr_get_screen_resources_current_reply_t *res =
        xcb_randr_get_screen_resources_current_reply(conn,
            xcb_randr_get_screen_resources_current(conn, root), NULL);
    if (!res) {
        fprintf(stdout, "isde-settingsd: apply_config: "
                "get_screen_resources failed\n");
        free(profile_key);
        isde_config_free(cfg);
        return 0;
    }

    xcb_randr_mode_info_t *mode_infos =
        xcb_randr_get_screen_resources_current_modes(res);
    int nmi = xcb_randr_get_screen_resources_current_modes_length(res);
    xcb_timestamp_t cfg_ts = res->config_timestamp;

    xcb_randr_output_t *randr_outs =
        xcb_randr_get_screen_resources_current_outputs(res);
    int n_randr_outs =
        xcb_randr_get_screen_resources_current_outputs_length(res);

    /* ---- Phase 0: disable outputs that config says should be off ---- */
    int changed = 0;
    for (int i = 0; i < n_randr_outs; i++) {
        xcb_randr_get_output_info_reply_t *oinfo =
            xcb_randr_get_output_info_reply(conn,
                xcb_randr_get_output_info(conn, randr_outs[i], cfg_ts), NULL);
        if (!oinfo) continue;
        if (oinfo->connection != XCB_RANDR_CONNECTION_CONNECTED) {
            free(oinfo);
            continue;
        }

        int namelen = xcb_randr_get_output_info_name_length(oinfo);
        char *name = strndup((char *)xcb_randr_get_output_info_name(oinfo),
                             namelen);

        IsdeConfigTable *mon = isde_config_table(outs_tbl, name);
        if (mon && !isde_config_bool(mon, "enabled", 1) &&
            oinfo->crtc != XCB_NONE) {
            xcb_randr_set_crtc_config(conn, oinfo->crtc,
                XCB_CURRENT_TIME, cfg_ts,
                0, 0, XCB_NONE,
                XCB_RANDR_ROTATION_ROTATE_0, 0, NULL);
            fprintf(stdout, "isde-settingsd: disabled %s\n", name);
            changed = 1;
        }

        free(name);
        free(oinfo);
    }

    if (changed) {
        free(res);
        res = xcb_randr_get_screen_resources_current_reply(conn,
            xcb_randr_get_screen_resources_current(conn, root), NULL);
        if (!res) { free(profile_key); isde_config_free(cfg); return 0; }
        mode_infos = xcb_randr_get_screen_resources_current_modes(res);
        nmi = xcb_randr_get_screen_resources_current_modes_length(res);
        cfg_ts = res->config_timestamp;
        randr_outs = xcb_randr_get_screen_resources_current_outputs(res);
        n_randr_outs =
            xcb_randr_get_screen_resources_current_outputs_length(res);
    }

    if (n_randr_outs == 0) {
        free(res); free(profile_key); isde_config_free(cfg);
        return 0;
    }

    output_state_t  *states = calloc(n_randr_outs, sizeof(output_state_t));
    desired_state_t *plans  = calloc(n_randr_outs, sizeof(desired_state_t));
    if (!states || !plans) {
        free(states); free(plans);
        free(res); free(profile_key); isde_config_free(cfg);
        return 0;
    }

    /* ---- Phase A: observe ---- */
    for (int i = 0; i < n_randr_outs; i++) {
        output_get_state(conn, randr_outs[i], cfg_ts, &states[i]);
        fprintf(stdout, "isde-settingsd: apply_config: "
                "%s: connected=%d crtc=%u active=%d mode=%u "
                "%ux%u+%d+%d\n",
                states[i].name, states[i].connected,
                (unsigned)states[i].bound_crtc, states[i].crtc_active,
                (unsigned)states[i].active_mode,
                states[i].active_w, states[i].active_h,
                states[i].active_x, states[i].active_y);
    }

    /* ---- Phase B: plan ---- */
    int n_to_apply = 0;
    for (int i = 0; i < n_randr_outs; i++) {
        plan_output(&states[i], outs_tbl, mode_infos, nmi, &plans[i]);
        const char *act = plans[i].action == PLAN_KEEP ? "keep" :
                          plans[i].action == PLAN_APPLY ? "apply" : "skip";
        fprintf(stdout, "isde-settingsd: apply_config: %s: plan=%s"
                "%s%s\n",
                states[i].name, act,
                plans[i].action == PLAN_APPLY ? " " : "",
                plans[i].action == PLAN_APPLY && plans[i].is_primary ?
                    "(primary)" :
                plans[i].action == PLAN_APPLY ? "" : "");
        if (plans[i].action == PLAN_APPLY)
            n_to_apply++;
    }

    /* ---- Pre-compute screen resize from all planned geometries ---- */
    if (n_to_apply) {
        xcb_get_geometry_reply_t *rg =
            xcb_get_geometry_reply(conn, xcb_get_geometry(conn, root), NULL);
        uint16_t cur_sw = rg ? rg->width  : scr->width_in_pixels;
        uint16_t cur_sh = rg ? rg->height : scr->height_in_pixels;
        free(rg);

        int need_w = cur_sw, need_h = cur_sh;
        for (int i = 0; i < n_randr_outs; i++) {
            int right, bottom;
            if (plans[i].action == PLAN_APPLY) {
                right  = plans[i].x + plans[i].w;
                bottom = plans[i].y + plans[i].h;
            } else if (plans[i].action == PLAN_KEEP) {
                right  = states[i].active_x + states[i].active_w;
                bottom = states[i].active_y + states[i].active_h;
            } else {
                continue;
            }
            if (right  > need_w) need_w = right;
            if (bottom > need_h) need_h = bottom;
        }

        if (need_w > (int)cur_sw || need_h > (int)cur_sh) {
            int mm_w = scr->width_in_pixels > 0 ?
                (need_w * scr->width_in_millimeters) /
                scr->width_in_pixels : need_w;
            int mm_h = scr->height_in_pixels > 0 ?
                (need_h * scr->height_in_millimeters) /
                scr->height_in_pixels : need_h;
            xcb_randr_set_screen_size(conn, root, need_w, need_h, mm_w, mm_h);
        }
    }

    /* ---- Phase C: apply ---- */
    xcb_randr_output_t primary_out = XCB_NONE;
    xcb_randr_output_t first_enabled = XCB_NONE;

    for (int i = 0; i < n_randr_outs; i++) {
        if (plans[i].action == PLAN_KEEP) {
            if (first_enabled == XCB_NONE)
                first_enabled = randr_outs[i];
            if (plans[i].is_primary)
                primary_out = randr_outs[i];
            continue;
        }
        if (plans[i].action != PLAN_APPLY)
            continue;

        int ok = apply_desired(conn, root,
                                &states[i], &plans[i], &cfg_ts);
        if (ok) {
            if (first_enabled == XCB_NONE)
                first_enabled = randr_outs[i];
            if (plans[i].is_primary)
                primary_out = randr_outs[i];
        }
    }

    xcb_randr_output_t new_primary =
        primary_out != XCB_NONE ? primary_out : first_enabled;
    if (new_primary != XCB_NONE)
        xcb_randr_set_output_primary(conn, root, new_primary);

    /* ---- Shrink screen to the extent of the active CRTCs ----
     * Must follow the apply phase: the server rejects a screen size
     * smaller than any active CRTC. */
    xcb_randr_get_screen_resources_current_reply_t *fit_res =
        xcb_randr_get_screen_resources_current_reply(conn,
            xcb_randr_get_screen_resources_current(conn, root), NULL);
    if (fit_res) {
        xcb_randr_crtc_t *crtcs =
            xcb_randr_get_screen_resources_current_crtcs(fit_res);
        int ncrtcs =
            xcb_randr_get_screen_resources_current_crtcs_length(fit_res);
        int fit_w = 0, fit_h = 0;
        for (int i = 0; i < ncrtcs; i++) {
            xcb_randr_get_crtc_info_reply_t *ci =
                xcb_randr_get_crtc_info_reply(conn,
                    xcb_randr_get_crtc_info(conn, crtcs[i],
                                            fit_res->config_timestamp),
                    NULL);
            if (!ci)
                continue;
            if (ci->mode != XCB_NONE) {
                if (ci->x + ci->width > fit_w)  fit_w = ci->x + ci->width;
                if (ci->y + ci->height > fit_h) fit_h = ci->y + ci->height;
            }
            free(ci);
        }
        free(fit_res);

        xcb_get_geometry_reply_t *rg =
            xcb_get_geometry_reply(conn, xcb_get_geometry(conn, root), NULL);
        if (rg && fit_w > 0 && fit_h > 0 &&
            (fit_w < rg->width || fit_h < rg->height)) {
            int mm_w = scr->width_in_pixels > 0 ?
                (fit_w * scr->width_in_millimeters) /
                scr->width_in_pixels : fit_w;
            int mm_h = scr->height_in_pixels > 0 ?
                (fit_h * scr->height_in_millimeters) /
                scr->height_in_pixels : fit_h;
            fprintf(stdout, "isde-settingsd: apply_config: shrinking "
                    "screen %dx%d -> %dx%d\n",
                    rg->width, rg->height, fit_w, fit_h);
            xcb_randr_set_screen_size(conn, root, fit_w, fit_h, mm_w, mm_h);
        }
        free(rg);
    }

    fprintf(stdout, "isde-settingsd: apply_config: done, "
            "first_enabled=%s\n",
            first_enabled != XCB_NONE ? "yes" : "none");

    for (int i = 0; i < n_randr_outs; i++)
        free(states[i].oi);
    free(states);
    free(plans);
    xcb_flush(conn);
    free(res);
    free(profile_key);
    isde_config_free(cfg);
    return first_enabled != XCB_NONE;
}


/* ---------- public API ---------- */

int display_init(Settingsd *sd)
{
    xcb_connection_t *conn = sd->conn;

    xcb_randr_query_version_reply_t *ver =
        xcb_randr_query_version_reply(conn,
            xcb_randr_query_version(conn, 1, 5), NULL);
    if (!ver) {
        fprintf(stdout, "isde-settingsd: RandR not available\n");
        return -1;
    }
    free(ver);

    const xcb_query_extension_reply_t *ext =
        xcb_get_extension_data(conn, &xcb_randr_id);
    if (!ext || !ext->present) {
        fprintf(stdout, "isde-settingsd: RandR extension not present\n");
        return -1;
    }
    sd->randr_event_base = ext->first_event;
    sd->randr_ok = 1;

    xcb_randr_select_input(conn, sd->root,
        XCB_RANDR_NOTIFY_MASK_OUTPUT_CHANGE |
        XCB_RANDR_NOTIFY_MASK_SCREEN_CHANGE);
    xcb_flush(conn);

#ifdef ISDE_HAVE_UDEV
    sd->udev = udev_new();
    if (sd->udev) {
        sd->udev_mon = udev_monitor_new_from_netlink(sd->udev, "udev");
        if (sd->udev_mon) {
            udev_monitor_filter_add_match_subsystem_devtype(
                sd->udev_mon, "drm", NULL);
            udev_monitor_enable_receiving(sd->udev_mon);
        }
    }
#endif

    apply_config(conn, sd->root, sd->screen);

    fprintf(stdout, "isde-settingsd: watching for display changes\n");
    return 0;
}

void display_cleanup(Settingsd *sd)
{
#ifdef ISDE_HAVE_UDEV
    if (sd->udev_mon) udev_monitor_unref(sd->udev_mon);
    if (sd->udev) udev_unref(sd->udev);
    sd->udev_mon = NULL;
    sd->udev = NULL;
#else
    (void)sd;
#endif
}

int display_udev_fd(Settingsd *sd)
{
#ifdef ISDE_HAVE_UDEV
    return sd->udev_mon ? udev_monitor_get_fd(sd->udev_mon) : -1;
#else
    (void)sd;
    return -1;
#endif
}

void display_reload(Settingsd *sd)
{
    if (!sd->randr_ok) return;
    fprintf(stdout, "isde-settingsd: display settings changed, applying\n");
    apply_config(sd->conn, sd->root, sd->screen);
}

int display_is_randr_event(Settingsd *sd, xcb_generic_event_t *ev)
{
    if (!sd->randr_ok) return 0;
    uint8_t type = ev->response_type & ~0x80;
    return type == sd->randr_event_base + XCB_RANDR_SCREEN_CHANGE_NOTIFY ||
           type == sd->randr_event_base + XCB_RANDR_NOTIFY;
}

int display_udev_pending(Settingsd *sd)
{
#ifdef ISDE_HAVE_UDEV
    int got_hotplug = 0;
    if (sd->udev_mon) {
        struct udev_device *dev;
        while ((dev = udev_monitor_receive_device(sd->udev_mon))) {
            got_hotplug = 1;
            udev_device_unref(dev);
        }
    }
    return got_hotplug;
#else
    (void)sd;
    return 0;
#endif
}

void display_hotplug(Settingsd *sd, int got_randr, int got_hotplug)
{
    xcb_connection_t *conn = sd->conn;
    xcb_generic_event_t *ev;

    fprintf(stdout, "isde-settingsd: hotplug event "
            "(randr=%d udev=%d)\n", got_randr, got_hotplug);

    disable_disconnected(conn, sd->root);

    fprintf(stdout, "isde-settingsd: waiting 200ms for "
            "hardware settle\n");
    usleep(200000);

    int drained_xcb = 0, drained_udev = 0;
    while ((ev = xcb_poll_for_event(conn))) {
        if (!display_is_randr_event(sd, ev)) {
            xsettings_handle_event(sd->xsettings, ev);
        }
        drained_xcb++;
        free(ev);
    }
#ifdef ISDE_HAVE_UDEV
    if (sd->udev_mon) {
        struct udev_device *dev;
        while ((dev = udev_monitor_receive_device(sd->udev_mon))) {
            drained_udev++;
            udev_device_unref(dev);
        }
    }
#endif
    if (drained_xcb || drained_udev) {
        fprintf(stdout, "isde-settingsd: drained %d xcb + "
                "%d udev events during settle\n",
                drained_xcb, drained_udev);
    }

    sd->no_outputs = !apply_config(conn, sd->root, sd->screen);
    if (sd->no_outputs) {
        fprintf(stdout, "isde-settingsd: no outputs configured, "
                "will poll every 1s\n");
    }
    xcb_dpms_force_level(conn, XCB_DPMS_DPMS_MODE_ON);
    xcb_force_screen_saver(conn, XCB_SCREEN_SAVER_RESET);
    xcb_flush(conn);
    fprintf(stdout, "isde-settingsd: hotplug handling complete\n");
}

void display_probe(Settingsd *sd)
{
    xcb_connection_t *conn = sd->conn;

    xcb_randr_get_screen_resources_reply_t *probe =
        xcb_randr_get_screen_resources_reply(conn,
            xcb_randr_get_screen_resources(conn, sd->root), NULL);
    if (!probe) return;

    xcb_timestamp_t ts = probe->config_timestamp;
    xcb_randr_output_t *pouts =
        xcb_randr_get_screen_resources_outputs(probe);
    int npouts =
        xcb_randr_get_screen_resources_outputs_length(probe);
    int found = 0;
    for (int j = 0; j < npouts; j++) {
        xcb_randr_get_output_info_reply_t *oi =
            xcb_randr_get_output_info_reply(conn,
                xcb_randr_get_output_info(conn, pouts[j],
                                          ts), NULL);
        if (oi) {
            if (oi->connection == XCB_RANDR_CONNECTION_CONNECTED)
                found = 1;
            free(oi);
        }
        if (found) break;
    }
    free(probe);

    if (found) {
        fprintf(stdout, "isde-settingsd: output detected "
                "on poll probe, configuring\n");
        sd->no_outputs = !apply_config(conn, sd->root, sd->screen);
        if (!sd->no_outputs) {
            xcb_dpms_force_level(conn, XCB_DPMS_DPMS_MODE_ON);
            xcb_force_screen_saver(conn, XCB_SCREEN_SAVER_RESET);
            xcb_flush(conn);
        }
    }
}
