#define _POSIX_C_SOURCE 200809L
/*
 * panel-lock.c — Screen lock settings: idle lock timeout
 */
#include "settings.h"

#include <stdlib.h>
#include <ISW/IswArgMacros.h>

static Widget scale_idle_lock;

static int saved_idle_lock;

static IsdeDBus *panel_dbus;

#define SLIDER_W 300
#define LABEL_W  150

/* ---------- panel ops ---------- */

static void lock_apply(void)
{
    int idle_lock = IswSliderGetValue(scale_idle_lock);

    char *path = isde_xdg_config_path("isde.toml");
    if (path) {
        isde_config_write_int(path, "lock", "idle_lock_sec", idle_lock);
        free(path);
    }

    saved_idle_lock = idle_lock;

    isde_config_invalidate_cache();
    if (panel_dbus) {
        isde_dbus_settings_notify(panel_dbus, "lock", "*");
    }
}

static void lock_revert(void)
{
    IswSliderSetValue(scale_idle_lock, saved_idle_lock);
}

static void make_scale_row(Widget vbox, const char *label_text,
                           int min, int max, int value, Widget *out_scale)
{
    IswArgBuilder ab = IswArgBuilderInit();
    IswArgOrientation(&ab, IswOrientHorizontal);
    IswArgBorderWidth(&ab, 0);
    IswArgSpacing(&ab, 8);
    Widget row = IswCreateManagedWidget("row", flexBoxWidgetClass,
                                       vbox, ab.args, ab.count);

    IswArgBuilderReset(&ab);
    IswArgLabel(&ab, label_text);
    IswArgBorderWidth(&ab, 0);
    IswArgJustify(&ab, IswJustifyRight);
    IswArgFlexBasis(&ab, LABEL_W);
    IswArgFlexAlign(&ab, IswFlexAlignCenter);
    IswCreateManagedWidget("lbl", labelWidgetClass, row, ab.args, ab.count);

    IswArgBuilderReset(&ab);
    IswArgMinimumValue(&ab, min);
    IswArgMaximumValue(&ab, max);
    IswArgSliderValue(&ab, value);
    IswArgOrientation(&ab, IswOrientHorizontal);
    IswArgShowValue(&ab, True);
    IswArgWidth(&ab, SLIDER_W);
    IswArgBorderWidth(&ab, 0);
    IswArgFlexAlign(&ab, IswFlexAlignCenter);
    *out_scale = IswCreateManagedWidget("slider", sliderWidgetClass,
                                       row, ab.args, ab.count);

    IswArgBuilderReset(&ab);
    IswArgLabel(&ab, "");
    IswArgBorderWidth(&ab, 0);
    IswArgFlexBasis(&ab, 20);
    IswCreateManagedWidget("spacer", labelWidgetClass, row, ab.args, ab.count);
}

static Widget lock_create(Widget parent, IswAppContext app)
{
    (void)app;

    saved_idle_lock = 300;

    char errbuf[256];
    IsdeConfig *cfg = isde_config_load_xdg("isde.toml", errbuf, sizeof(errbuf));
    if (cfg) {
        IsdeConfigTable *root = isde_config_root(cfg);
        IsdeConfigTable *lock = isde_config_table(root, "lock");
        if (lock) {
            saved_idle_lock = (int)isde_config_int(lock, "idle_lock_sec", 300);
        }
        isde_config_free(cfg);
    }

    IswArgBuilder ab = IswArgBuilderInit();
    IswArgOrientation(&ab, IswOrientVertical);
    IswArgSpacing(&ab, 8);
    IswArgBorderWidth(&ab, 0);
    Widget vbox = IswCreateWidget("lockPanel", flexBoxWidgetClass,
                                 parent, ab.args, ab.count);

    make_scale_row(vbox, "Lock after idle (seconds):",
                   0, 3600, saved_idle_lock, &scale_idle_lock);

    return vbox;
}

static int lock_has_changes(void)
{
    if (!scale_idle_lock) { return 0; }
    return IswSliderGetValue(scale_idle_lock) != saved_idle_lock;
}

static void lock_destroy(void)
{
    scale_idle_lock = NULL;
}

void panel_lock_set_dbus(IsdeDBus *bus) { panel_dbus = bus; }

const IsdeSettingsPanel panel_lock = {
    .name        = "Screen Lock",
    .icon        = "preferences-desktop-screensaver",
    .section     = "lock",
    .create      = lock_create,
    .apply       = lock_apply,
    .revert      = lock_revert,
    .has_changes = lock_has_changes,
    .destroy     = lock_destroy,
};
