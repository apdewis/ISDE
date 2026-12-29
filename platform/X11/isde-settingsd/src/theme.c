#define _POSIX_C_SOURCE 200809L
/*
 * theme.c — RESOURCE_MANAGER and XSETTINGS publishing
 *
 * RESOURCE_MANAGER carries the ISDE theme (colours, fonts, Xft.*, Xcursor.*,
 * icon theme) and Xft.dpi for the configured scale.  XSETTINGS carries the
 * same settings in the form GTK/Qt/other toolkits read them.
 */
#include "settingsd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "isde-config.h"
#include "isde-theme.h"

/* Xft.dpi for the configured [display] scale_percent, or 0 when unset. */
static int configured_dpi(IsdeConfigTable *root)
{
    IsdeConfigTable *disp = isde_config_table(root, "display");
    int scale = (int)isde_config_int(disp, "scale_percent", 0);
    fprintf(stderr, "isde-settingsd: configured display scale_percent=%d\n",
            scale);
    return scale > 0 ? (96 * scale + 50) / 100 : 0;
}

static void publish_resource_manager(Settingsd *sd, int dpi)
{
    char *rdb = isde_theme_build_resource_string();
    if (!rdb) return;

    if (dpi > 0) {
        size_t len = strlen(rdb);
        char *grown = realloc(rdb, len + 32);
        if (grown) {
            rdb = grown;
            snprintf(rdb + len, 32, "Xft.dpi:\t%d\n", dpi);
        }
    }

    xcb_change_property(sd->conn, XCB_PROP_MODE_REPLACE, sd->root,
                        XCB_ATOM_RESOURCE_MANAGER, XCB_ATOM_STRING, 8,
                        (uint32_t)strlen(rdb), rdb);
    xcb_flush(sd->conn);
    free(rdb);
}

static void publish_xsettings(Settingsd *sd, IsdeConfigTable *root, int dpi)
{
    XSettings *xs = sd->xsettings;
    if (!xs) return;

    xsettings_begin(xs);

    IsdeConfigTable *appear = isde_config_table(root, "appearance");
    const char *icon = isde_config_string(appear, "icon_theme", NULL);
    if (icon) {
        xsettings_set_string(xs, "Net/IconThemeName", icon);
    }
    const char *cursor = isde_config_string(appear, "cursor_theme", NULL);
    if (cursor) {
        xsettings_set_string(xs, "Gtk/CursorThemeName", cursor);
    }
    const char *cursor_size = isde_config_string(appear, "cursor_size", NULL);
    if (cursor_size && atoi(cursor_size) > 0) {
        xsettings_set_int(xs, "Gtk/CursorThemeSize", atoi(cursor_size));
    }

    IsdeConfigTable *input = isde_config_table(root, "input");
    xsettings_set_int(xs, "Net/DoubleClickTime",
                      (int32_t)isde_config_int(input, "double_click_ms", 400));

    IsdeConfigTable *fonts = isde_config_table(root, "fonts");
    if (fonts) {
        char buf[256];
        snprintf(buf, sizeof(buf), "%s %d",
                 isde_config_string(fonts, "general_family", "Sans"),
                 (int)isde_config_int(fonts, "general_size", 10));
        xsettings_set_string(xs, "Gtk/FontName", buf);

        /* Rendering — only for keys present in config, as for Xft.* */
        int aa = isde_config_bool(fonts, "antialias", -1);
        if (aa >= 0) {
            xsettings_set_int(xs, "Xft/Antialias", aa ? 1 : 0);
        }
        const char *hint = isde_config_string(fonts, "hinting", NULL);
        if (hint) {
            xsettings_set_int(xs, "Xft/Hinting",
                              strcmp(hint, "none") == 0 ? 0 : 1);
            snprintf(buf, sizeof(buf), "hint%s", hint);
            xsettings_set_string(xs, "Xft/HintStyle", buf);
        }
        const char *rgba = isde_config_string(fonts, "subpixel", NULL);
        if (rgba) {
            xsettings_set_string(xs, "Xft/RGBA", rgba);
        }
    }

    /* GDK: integer window scale; the fractional remainder goes into the
     * unscaled font DPI. */
    if (dpi > 0) {
        int gdk_scale = dpi / 96;
        if (gdk_scale < 1) gdk_scale = 1;
        xsettings_set_int(xs, "Xft/DPI", dpi * 1024);
        xsettings_set_int(xs, "Gdk/WindowScalingFactor", gdk_scale);
        xsettings_set_int(xs, "Gdk/UnscaledDPI", dpi * 1024 / gdk_scale);
    }

    xsettings_commit(xs);
}

int theme_publish(Settingsd *sd)
{
    isde_config_invalidate_cache();
    isde_theme_reload();

    char errbuf[256];
    IsdeConfig *cfg = isde_config_load_xdg("isde.toml", errbuf, sizeof(errbuf));
    if (!cfg)
        fprintf(stderr, "isde-settingsd: theme config load failed: %s\n", errbuf);
    IsdeConfigTable *root = cfg ? isde_config_root(cfg) : NULL;
    int dpi = configured_dpi(root);

    publish_resource_manager(sd, dpi);
    publish_xsettings(sd, root, dpi);
    isde_config_free(cfg);

    int changed = sd->dpi >= 0 && sd->dpi != dpi;
    sd->dpi = dpi;
    fprintf(stderr, "isde-settingsd: theme published (Xft.dpi=%d)\n", dpi);
    return changed;
}

void theme_publish_xsettings(Settingsd *sd)
{
    char errbuf[256];
    IsdeConfig *cfg = isde_config_load_xdg("isde.toml", errbuf, sizeof(errbuf));
    IsdeConfigTable *root = cfg ? isde_config_root(cfg) : NULL;
    publish_xsettings(sd, root, configured_dpi(root));
    isde_config_free(cfg);
}
