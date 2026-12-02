/*
 * settings.h — isde-settings internal header
 */
#ifndef ISDE_SETTINGS_H
#define ISDE_SETTINGS_H

#include <ISW/Intrinsic.h>
#include <ISW/IntrinsicP.h>
#include <ISW/StringDefs.h>
#include <ISW/MainWindow.h>
#include <ISW/MenuBar.h>
#include <ISW/MenuButton.h>
#include <ISW/SimpleMenu.h>
#include <ISW/SmeBSB.h>
#include <ISW/Command.h>
#include <ISW/Label.h>
#include <ISW/Form.h>
#include <ISW/Box.h>
#include <ISW/Slider.h>
#include <ISW/SpinBox.h>
#include <ISW/FontChooser.h>
#include <ISW/Tabs.h>
#include <ISW/Viewport.h>
#include <ISW/IconView.h>
#include <ISW/Shell.h>
#include <ISW/FlexBox.h>

#include "isde-config.h"
#include "dbus.h"
#include "isde-theme.h"
#include "isde-xdg.h"
#include "isde-settings-plugin.h"

#define MAX_PANELS 32

typedef struct PanelWindow {
    Widget shell;           /* top-level shell for this panel */
    Widget content_vp;      /* scrollable viewport */
    Widget content_area;    /* form inside viewport */
    Widget panel_widget;    /* created panel widget tree */
    Widget save_btn;
    Widget revert_btn;
    int    open;            /* 1 if currently popped up */
} PanelWindow;

typedef struct Settings {
    IswAppContext   app;
    Widget         toplevel;
    Widget         icon_view;     /* main window icon grid */

    /* Panels (core + plugins) */
    const IsdeSettingsPanel *panels[MAX_PANELS];
    PanelWindow              panel_wins[MAX_PANELS];
    void                    *plugin_handles[MAX_PANELS]; /* dlopen handles */
    int                      npanels;

    /* Icon data for IconView (must outlive the widget) */
    String                   icon_labels[MAX_PANELS];
    String                   icon_paths[MAX_PANELS];

    /* D-Bus */
    IsdeDBus      *dbus;

    int            running;
} Settings;

/* settings.c */
int   settings_init(Settings *s, int *argc, char **argv);
void  settings_run(Settings *s);
void  settings_cleanup(Settings *s);
void  settings_open_panel(Settings *s, int index);

/* Core panel registration */
extern const IsdeSettingsPanel panel_input;
extern const IsdeSettingsPanel panel_keyboard;
extern const IsdeSettingsPanel panel_appearance;
extern const IsdeSettingsPanel panel_display;
extern const IsdeSettingsPanel panel_desktops;
extern const IsdeSettingsPanel panel_fonts;
extern const IsdeSettingsPanel panel_dm;
extern const IsdeSettingsPanel panel_terminal;
extern const IsdeSettingsPanel panel_power;
extern const IsdeSettingsPanel panel_lock;
extern const IsdeSettingsPanel panel_bluetooth;

void panel_appearance_set_dbus(IsdeDBus *bus);
void panel_display_set_dbus(IsdeDBus *bus);
void panel_desktops_set_dbus(IsdeDBus *bus);
void panel_fonts_set_dbus(IsdeDBus *bus);
void panel_terminal_set_dbus(IsdeDBus *bus);
void panel_power_set_dbus(IsdeDBus *bus);
void panel_lock_set_dbus(IsdeDBus *bus);

#endif /* ISDE_SETTINGS_H */
