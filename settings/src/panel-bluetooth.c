#define _POSIX_C_SOURCE 200809L
/*
 * panel-bluetooth.c — Bluetooth settings: adapter power/visibility and
 * device management (connect, pair, forget) via BlueZ on the system bus.
 *
 * Layout:
 *   Tabs
 *     "Settings" — FlexBox (vertical): Bluetooth, Visible, Adapter, Address
 *     "Devices"  — FlexBox (vertical)
 *       Form: Scan button
 *       Viewport
 *         ListBox
 *           "Connected" heading, rows: icon + name/address + Disconnect + X
 *           "Paired" heading,    rows: icon + name/address + Connect + X
 *           "Available" heading, rows: icon + name/address + Pair
 */
#include "settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dbus/dbus.h>
#include <ISW/IswArgMacros.h>
#include <ISW/Toggle.h>
#include <ISW/ListBox.h>
#include <ISW/ListBoxRow.h>

#include "isde-dialog.h"

#define BLUEZ_SERVICE        "org.bluez"
#define BLUEZ_ADAPTER_IFACE  "org.bluez.Adapter1"
#define BLUEZ_DEVICE_IFACE   "org.bluez.Device1"
#define BLUEZ_PROPS_IFACE    "org.freedesktop.DBus.Properties"
#define BLUEZ_OBJMGR_IFACE   "org.freedesktop.DBus.ObjectManager"

#define BT_MAX_DEVICES 64
#define BT_NAME_LEN    256
#define BT_PATH_LEN    512

#define LABEL_W  150
#define TABS_W   520
#define TABS_H   420
#define BUTTON_W 100
#define TABS_TOP 20     /* vertDistance settings.c gives the panel widget */

typedef struct BtAdapter {
    char path[BT_PATH_LEN];
    char name[BT_NAME_LEN];
    char address[32];
    int  powered;
    int  discoverable;
    int  discovering;
} BtAdapter;

typedef struct BtDevice {
    char path[BT_PATH_LEN];
    char name[BT_NAME_LEN];
    char address[32];
    char icon[64];
    int  paired;
    int  connected;
    int  busy;
} BtDevice;

typedef struct DevAction {
    char path[BT_PATH_LEN];
} DevAction;

typedef struct DevOpData {
    char path[BT_PATH_LEN];
    char name[BT_NAME_LEN];
} DevOpData;

/* BlueZ state */
static DBusConnection *sys_bus;
static IswInputId      bus_input;
static int             have_input;
static BtAdapter       adapter;
static int             has_adapter;
static BtDevice        devices[BT_MAX_DEVICES];
static int             ndevices;
static int             started_discovery;

/* One action slot per device row; fixed so row pointers stay valid */
static DevAction       actions[BT_MAX_DEVICES];

/* Widgets */
static Widget tabs;
static Widget power_toggle;
static Widget visible_toggle;
static Widget name_label;
static Widget addr_label;
static Widget scan_btn;
static Widget dev_listbox;

static int saved_powered;
static int saved_visible;

/* ---------- property parsing ---------- */

static void parse_adapter_properties(BtAdapter *a, DBusMessageIter *dict)
{
    while (dbus_message_iter_get_arg_type(dict) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter entry, variant;
        dbus_message_iter_recurse(dict, &entry);

        const char *key;
        dbus_message_iter_get_basic(&entry, &key);
        dbus_message_iter_next(&entry);
        dbus_message_iter_recurse(&entry, &variant);

        int vtype = dbus_message_iter_get_arg_type(&variant);

        if (strcmp(key, "Alias") == 0 && vtype == DBUS_TYPE_STRING) {
            const char *v;
            dbus_message_iter_get_basic(&variant, &v);
            snprintf(a->name, sizeof(a->name), "%s", v);
        } else if (strcmp(key, "Address") == 0 && vtype == DBUS_TYPE_STRING) {
            const char *v;
            dbus_message_iter_get_basic(&variant, &v);
            snprintf(a->address, sizeof(a->address), "%s", v);
        } else if (strcmp(key, "Powered") == 0 && vtype == DBUS_TYPE_BOOLEAN) {
            dbus_bool_t v;
            dbus_message_iter_get_basic(&variant, &v);
            a->powered = v;
        } else if (strcmp(key, "Discoverable") == 0 &&
                   vtype == DBUS_TYPE_BOOLEAN) {
            dbus_bool_t v;
            dbus_message_iter_get_basic(&variant, &v);
            a->discoverable = v;
        } else if (strcmp(key, "Discovering") == 0 &&
                   vtype == DBUS_TYPE_BOOLEAN) {
            dbus_bool_t v;
            dbus_message_iter_get_basic(&variant, &v);
            a->discovering = v;
        }

        dbus_message_iter_next(dict);
    }
}

static void parse_device_properties(BtDevice *d, DBusMessageIter *dict)
{
    while (dbus_message_iter_get_arg_type(dict) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter entry, variant;
        dbus_message_iter_recurse(dict, &entry);

        const char *key;
        dbus_message_iter_get_basic(&entry, &key);
        dbus_message_iter_next(&entry);
        dbus_message_iter_recurse(&entry, &variant);

        int vtype = dbus_message_iter_get_arg_type(&variant);

        if (strcmp(key, "Name") == 0 && vtype == DBUS_TYPE_STRING) {
            const char *v;
            dbus_message_iter_get_basic(&variant, &v);
            snprintf(d->name, sizeof(d->name), "%s", v);
        } else if (strcmp(key, "Alias") == 0 && vtype == DBUS_TYPE_STRING) {
            if (d->name[0] == '\0') {
                const char *v;
                dbus_message_iter_get_basic(&variant, &v);
                snprintf(d->name, sizeof(d->name), "%s", v);
            }
        } else if (strcmp(key, "Address") == 0 && vtype == DBUS_TYPE_STRING) {
            const char *v;
            dbus_message_iter_get_basic(&variant, &v);
            snprintf(d->address, sizeof(d->address), "%s", v);
        } else if (strcmp(key, "Icon") == 0 && vtype == DBUS_TYPE_STRING) {
            const char *v;
            dbus_message_iter_get_basic(&variant, &v);
            snprintf(d->icon, sizeof(d->icon), "%s", v);
        } else if (strcmp(key, "Paired") == 0 && vtype == DBUS_TYPE_BOOLEAN) {
            dbus_bool_t v;
            dbus_message_iter_get_basic(&variant, &v);
            d->paired = v;
            d->busy = 0;
        } else if (strcmp(key, "Connected") == 0 &&
                   vtype == DBUS_TYPE_BOOLEAN) {
            dbus_bool_t v;
            dbus_message_iter_get_basic(&variant, &v);
            d->connected = v;
            d->busy = 0;
        }

        dbus_message_iter_next(dict);
    }
}

static BtDevice *find_device(const char *path)
{
    for (int i = 0; i < ndevices; i++) {
        if (strcmp(devices[i].path, path) == 0) {
            return &devices[i];
        }
    }
    return NULL;
}

static int path_is_device(const char *path)
{
    return strstr(path, "/dev_") != NULL;
}

/* ---------- GetManagedObjects ---------- */

static int load_objects(void)
{
    has_adapter = 0;
    ndevices = 0;
    memset(&adapter, 0, sizeof(adapter));

    if (!sys_bus) {
        return -1;
    }

    DBusMessage *msg = dbus_message_new_method_call(
        BLUEZ_SERVICE, "/", BLUEZ_OBJMGR_IFACE, "GetManagedObjects");
    if (!msg) {
        return -1;
    }

    DBusMessage *reply = dbus_connection_send_with_reply_and_block(
        sys_bus, msg, 2000, NULL);
    dbus_message_unref(msg);
    if (!reply) {
        return -1;
    }

    DBusMessageIter iter, objects;
    if (!dbus_message_iter_init(reply, &iter) ||
        dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY) {
        dbus_message_unref(reply);
        return -1;
    }

    dbus_message_iter_recurse(&iter, &objects);

    while (dbus_message_iter_get_arg_type(&objects) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter obj_entry;
        dbus_message_iter_recurse(&objects, &obj_entry);

        const char *path;
        dbus_message_iter_get_basic(&obj_entry, &path);
        dbus_message_iter_next(&obj_entry);

        DBusMessageIter ifaces;
        dbus_message_iter_recurse(&obj_entry, &ifaces);

        while (dbus_message_iter_get_arg_type(&ifaces) ==
               DBUS_TYPE_DICT_ENTRY) {
            DBusMessageIter iface_entry;
            dbus_message_iter_recurse(&ifaces, &iface_entry);

            const char *iface;
            dbus_message_iter_get_basic(&iface_entry, &iface);
            dbus_message_iter_next(&iface_entry);

            DBusMessageIter props;
            dbus_message_iter_recurse(&iface_entry, &props);

            if (strcmp(iface, BLUEZ_ADAPTER_IFACE) == 0 && !has_adapter) {
                snprintf(adapter.path, sizeof(adapter.path), "%s", path);
                parse_adapter_properties(&adapter, &props);
                has_adapter = 1;
            } else if (strcmp(iface, BLUEZ_DEVICE_IFACE) == 0 &&
                       path_is_device(path) && ndevices < BT_MAX_DEVICES) {
                BtDevice *d = &devices[ndevices++];
                memset(d, 0, sizeof(*d));
                snprintf(d->path, sizeof(d->path), "%s", path);
                parse_device_properties(d, &props);
            }

            dbus_message_iter_next(&ifaces);
        }

        dbus_message_iter_next(&objects);
    }

    dbus_message_unref(reply);
    return has_adapter ? 0 : -1;
}

/* ---------- method helpers ---------- */

static void show_error(const char *what, const char *detail)
{
    char buf[512];
    snprintf(buf, sizeof(buf), "%s: %s", what,
             detail ? detail : "Operation failed");
    if (tabs) {
        isde_dialog_message(tabs, "Bluetooth", buf, NULL, NULL);
    }
}

static int set_adapter_property(const char *prop, int type, const void *val)
{
    if (!sys_bus || !has_adapter) {
        return -1;
    }

    DBusMessage *msg = dbus_message_new_method_call(
        BLUEZ_SERVICE, adapter.path, BLUEZ_PROPS_IFACE, "Set");
    if (!msg) {
        return -1;
    }

    const char *iface = BLUEZ_ADAPTER_IFACE;
    char sig[2] = { (char)type, '\0' };

    DBusMessageIter iter, variant;
    dbus_message_iter_init_append(msg, &iter);
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &iface);
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &prop);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT, sig, &variant);
    dbus_message_iter_append_basic(&variant, type, val);
    dbus_message_iter_close_container(&iter, &variant);

    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(
        sys_bus, msg, 5000, &err);
    dbus_message_unref(msg);

    if (!reply) {
        show_error(prop, dbus_error_is_set(&err) ? err.message : NULL);
        dbus_error_free(&err);
        return -1;
    }

    dbus_message_unref(reply);
    return 0;
}

static int set_adapter_bool(const char *prop, int value)
{
    dbus_bool_t v = value ? TRUE : FALSE;
    return set_adapter_property(prop, DBUS_TYPE_BOOLEAN, &v);
}

static void adapter_reply_cb(DBusPendingCall *pending, void *user_data)
{
    const char *method = (const char *)user_data;
    DBusMessage *reply = dbus_pending_call_steal_reply(pending);
    if (reply) {
        if (dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_ERROR) {
            const char *err_msg = NULL;
            dbus_message_get_args(reply, NULL,
                                  DBUS_TYPE_STRING, &err_msg,
                                  DBUS_TYPE_INVALID);
            show_error(method, err_msg);
        }
        dbus_message_unref(reply);
    }
    dbus_pending_call_unref(pending);
}

static int send_adapter_method(const char *method)
{
    if (!sys_bus || !has_adapter) {
        return -1;
    }

    DBusMessage *msg = dbus_message_new_method_call(
        BLUEZ_SERVICE, adapter.path, BLUEZ_ADAPTER_IFACE, method);
    if (!msg) {
        return -1;
    }

    DBusPendingCall *pending = NULL;
    if (!dbus_connection_send_with_reply(sys_bus, msg, &pending, 30000)) {
        dbus_message_unref(msg);
        return -1;
    }
    dbus_message_unref(msg);

    if (pending) {
        dbus_pending_call_set_notify(pending, adapter_reply_cb,
                                     (void *)method, NULL);
    }
    return 0;
}

static void rebuild_devices(void);

static void device_reply_cb(DBusPendingCall *pending, void *user_data)
{
    DevOpData *op = (DevOpData *)user_data;
    DBusMessage *reply = dbus_pending_call_steal_reply(pending);

    if (!reply || dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_ERROR) {
        BtDevice *dev = find_device(op->path);
        if (dev) {
            dev->busy = 0;
        }

        const char *err_msg = NULL;
        if (reply) {
            dbus_message_get_args(reply, NULL,
                                  DBUS_TYPE_STRING, &err_msg,
                                  DBUS_TYPE_INVALID);
        }
        show_error(op->name[0] ? op->name : "Device", err_msg);
        rebuild_devices();
    }

    if (reply) {
        dbus_message_unref(reply);
    }
    free(op);
    dbus_pending_call_unref(pending);
}

static int send_device_method(const char *path, const char *method)
{
    if (!sys_bus) {
        return -1;
    }

    DBusMessage *msg = dbus_message_new_method_call(
        BLUEZ_SERVICE, path, BLUEZ_DEVICE_IFACE, method);
    if (!msg) {
        return -1;
    }

    DBusPendingCall *pending = NULL;
    if (!dbus_connection_send_with_reply(sys_bus, msg, &pending, 30000)) {
        dbus_message_unref(msg);
        return -1;
    }
    dbus_message_unref(msg);

    if (pending) {
        DevOpData *op = calloc(1, sizeof(*op));
        if (!op) {
            dbus_pending_call_unref(pending);
            return 0;
        }
        snprintf(op->path, sizeof(op->path), "%s", path);
        BtDevice *dev = find_device(path);
        if (dev && dev->name[0]) {
            snprintf(op->name, sizeof(op->name), "%s", dev->name);
        }
        dbus_pending_call_set_notify(pending, device_reply_cb, op, NULL);
    }
    return 0;
}

static int device_trust(const char *path)
{
    if (!sys_bus) {
        return -1;
    }

    DBusMessage *msg = dbus_message_new_method_call(
        BLUEZ_SERVICE, path, BLUEZ_PROPS_IFACE, "Set");
    if (!msg) {
        return -1;
    }

    const char *iface = BLUEZ_DEVICE_IFACE;
    const char *prop = "Trusted";
    dbus_bool_t val = TRUE;

    DBusMessageIter iter, variant;
    dbus_message_iter_init_append(msg, &iter);
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &iface);
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &prop);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT,
                                     DBUS_TYPE_BOOLEAN_AS_STRING, &variant);
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN, &val);
    dbus_message_iter_close_container(&iter, &variant);

    DBusMessage *reply = dbus_connection_send_with_reply_and_block(
        sys_bus, msg, 5000, NULL);
    dbus_message_unref(msg);

    if (!reply) {
        return -1;
    }
    dbus_message_unref(reply);
    return 0;
}

static int device_remove(const char *path)
{
    if (!sys_bus || !has_adapter) {
        return -1;
    }

    DBusMessage *msg = dbus_message_new_method_call(
        BLUEZ_SERVICE, adapter.path, BLUEZ_ADAPTER_IFACE, "RemoveDevice");
    if (!msg) {
        return -1;
    }

    dbus_message_append_args(msg,
                             DBUS_TYPE_OBJECT_PATH, &path,
                             DBUS_TYPE_INVALID);

    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(
        sys_bus, msg, 5000, &err);
    dbus_message_unref(msg);

    if (!reply) {
        show_error("Forget device",
                   dbus_error_is_set(&err) ? err.message : NULL);
        dbus_error_free(&err);
        return -1;
    }

    dbus_message_unref(reply);
    return 0;
}

/* ---------- widget state sync ---------- */

static void set_toggle(Widget w, int state)
{
    if (!w) {
        return;
    }
    IswArgBuilder ab = IswArgBuilderInit();
    IswArgState(&ab, state ? True : False);
    IswSetValues(w, ab.args, ab.count);
}

static int get_toggle(Widget w)
{
    Boolean state = False;
    if (w) {
        IswArgBuilder ab = IswArgBuilderInit();
        IswArgState(&ab, &state);
        IswGetValues(w, ab.args, ab.count);
    }
    return state ? 1 : 0;
}

static void set_label(Widget w, const char *text)
{
    if (!w) {
        return;
    }
    IswArgBuilder ab = IswArgBuilderInit();
    IswArgLabel(&ab, text);
    IswSetValues(w, ab.args, ab.count);
}

static void sync_adapter_widgets(void)
{
    saved_powered = has_adapter && adapter.powered;
    saved_visible = has_adapter && adapter.discoverable;

    set_toggle(power_toggle, saved_powered);
    set_toggle(visible_toggle, saved_visible);

    set_label(name_label, (has_adapter && adapter.name[0])
                          ? adapter.name : "—");
    set_label(addr_label, (has_adapter && adapter.address[0])
                          ? adapter.address : "—");

    if (scan_btn) {
        IswArgBuilder ab = IswArgBuilderInit();
        IswArgLabel(&ab, adapter.discovering ? "Stop Scan" : "Scan");
        IswArgBuilderAdd(&ab, IswNsensitive,
                         (IswArgVal)((has_adapter && adapter.powered)
                                     ? True : False));
        IswSetValues(scan_btn, ab.args, ab.count);
    }
}

/* ---------- device list ---------- */

static const char *device_icon_name(const BtDevice *d)
{
    if (d->icon[0] == '\0') {
        return "bluetooth-active";
    }

    if (strcmp(d->icon, "audio-card") == 0 ||
        strcmp(d->icon, "audio-headphones") == 0 ||
        strcmp(d->icon, "audio-headset") == 0) {
        return "audio-headphones";
    }
    if (strcmp(d->icon, "input-keyboard") == 0) {
        return "input-keyboard";
    }
    if (strcmp(d->icon, "input-mouse") == 0) {
        return "input-mouse";
    }
    if (strcmp(d->icon, "input-gaming") == 0) {
        return "input-gaming";
    }
    if (strcmp(d->icon, "phone") == 0) {
        return "phone";
    }

    return "bluetooth-active";
}

static const char *device_display_name(const BtDevice *d)
{
    if (d->name[0] != '\0') {
        return d->name;
    }
    if (d->address[0] != '\0') {
        return d->address;
    }
    return "(unknown)";
}

static void on_connect(Widget w, IswPointer client_data, IswPointer call_data)
{
    (void)call_data;
    DevAction *a = (DevAction *)client_data;
    BtDevice *dev = find_device(a->path);
    if (dev) {
        dev->busy = 1;
    }
    device_trust(a->path);
    send_device_method(a->path, "Connect");

    IswArgBuilder ab = IswArgBuilderInit();
    IswArgLabel(&ab, "Connecting...");
    IswArgBuilderAdd(&ab, IswNsensitive, (IswArgVal)False);
    IswSetValues(w, ab.args, ab.count);
}

static void on_disconnect(Widget w, IswPointer client_data,
                          IswPointer call_data)
{
    (void)call_data;
    DevAction *a = (DevAction *)client_data;
    BtDevice *dev = find_device(a->path);
    if (dev) {
        dev->busy = 1;
    }
    send_device_method(a->path, "Disconnect");

    IswArgBuilder ab = IswArgBuilderInit();
    IswArgLabel(&ab, "Disconnecting...");
    IswArgBuilderAdd(&ab, IswNsensitive, (IswArgVal)False);
    IswSetValues(w, ab.args, ab.count);
}

static void on_pair(Widget w, IswPointer client_data, IswPointer call_data)
{
    (void)call_data;
    DevAction *a = (DevAction *)client_data;
    BtDevice *dev = find_device(a->path);
    if (dev) {
        dev->busy = 1;
    }
    device_trust(a->path);
    send_device_method(a->path, "Pair");

    IswArgBuilder ab = IswArgBuilderInit();
    IswArgLabel(&ab, "Pairing...");
    IswArgBuilderAdd(&ab, IswNsensitive, (IswArgVal)False);
    IswSetValues(w, ab.args, ab.count);
}

static void on_forget(Widget w, IswPointer client_data, IswPointer call_data)
{
    (void)w; (void)call_data;
    DevAction *a = (DevAction *)client_data;
    char path[BT_PATH_LEN];
    snprintf(path, sizeof(path), "%s", a->path);
    device_remove(path);
}

static void clear_listbox(Widget listbox)
{
    WidgetList children;
    Cardinal num;
    IswArgBuilder ab = IswArgBuilderInit();
    IswArgBuilderAdd(&ab, IswNchildren, (IswArgVal)&children);
    IswArgBuilderAdd(&ab, IswNnumChildren, (IswArgVal)&num);
    IswGetValues(listbox, ab.args, ab.count);

    for (int i = (int)num - 1; i >= 0; i--) {
        IswDestroyWidget(children[i]);
    }
}

static void add_heading(Widget listbox, const char *text)
{
    IswArgBuilder ab = IswArgBuilderInit();
    IswArgSelectable(&ab, False);
    IswArgBorderWidth(&ab, 0);
    Widget row = IswCreateWidget("hdrRow", listBoxRowWidgetClass,
                                 listbox, ab.args, ab.count);

    IswArgBuilderReset(&ab);
    IswArgLabel(&ab, text);
    IswArgBorderWidth(&ab, 0);
    IswArgJustify(&ab, IswJustifyLeft);
    IswCreateManagedWidget("sectionHd", labelWidgetClass,
                           row, ab.args, ab.count);

    IswManageChild(row);
}

static void add_device_row(int index, const char *btn_label,
                           IswCallbackProc btn_cb, int forgettable)
{
    const BtDevice *d = &devices[index];
    DevAction *a = &actions[index];
    snprintf(a->path, sizeof(a->path), "%s", d->path);

    IswArgBuilder ab = IswArgBuilderInit();
    IswArgBuilderAdd(&ab, IswNselectable, (IswArgVal)False);
    IswArgBuilderAdd(&ab, IswNlistBoxRowHeight, (IswArgVal)48);
    IswArgBorderWidth(&ab, 0);
    Widget row = IswCreateWidget("btRow", listBoxRowWidgetClass,
                                 dev_listbox, ab.args, ab.count);

    /* Device type icon */
    char *icon_path = isde_icon_find("status", device_icon_name(d));
    if (!icon_path) {
        icon_path = isde_icon_find("devices", device_icon_name(d));
    }
    if (icon_path) {
        IswArgBuilderReset(&ab);
        IswArgLabel(&ab, "");
        IswArgImage(&ab, icon_path);
        IswArgBorderWidth(&ab, 0);
        IswCreateManagedWidget("btIcon", labelWidgetClass,
                               row, ab.args, ab.count);
        free(icon_path);
    }

    /* Name above address */
    IswArgBuilderReset(&ab);
    IswArgOrientation(&ab, IswOrientVertical);
    IswArgBorderWidth(&ab, 0);
    IswArgHSpace(&ab, 0);
    IswArgVSpace(&ab, 0);
    IswArgJustify(&ab, IswJustifyLeft);
    Widget text_box = IswCreateManagedWidget("btText", boxWidgetClass,
                                             row, ab.args, ab.count);

    IswArgBuilderReset(&ab);
    IswArgLabel(&ab, device_display_name(d));
    IswArgBorderWidth(&ab, 0);
    IswArgJustify(&ab, IswJustifyLeft);
    IswCreateManagedWidget("btName", labelWidgetClass,
                           text_box, ab.args, ab.count);

    IswArgBuilderReset(&ab);
    IswArgLabel(&ab, d->address);
    IswArgBorderWidth(&ab, 0);
    IswArgJustify(&ab, IswJustifyLeft);
    IswCreateManagedWidget("btAddr", labelWidgetClass,
                           text_box, ab.args, ab.count);

    /* Forget button (rightmost) */
    if (forgettable) {
        IswArgBuilderReset(&ab);
        IswArgLabel(&ab, "X");
        IswArgBorderWidth(&ab, 1);
        IswArgJustify(&ab, IswJustifyRight);
        if (d->busy) {
            IswArgBuilderAdd(&ab, IswNsensitive, (IswArgVal)False);
        }
        Widget fbtn = IswCreateManagedWidget("btForget", commandWidgetClass,
                                             row, ab.args, ab.count);
        if (!d->busy) {
            IswAddCallback(fbtn, IswNcallback, on_forget, a);
        }
    }

    /* Action button */
    IswArgBuilderReset(&ab);
    IswArgLabel(&ab, btn_label);
    IswArgBorderWidth(&ab, 1);
    IswArgJustify(&ab, IswJustifyRight);
    if (!btn_cb) {
        IswArgBuilderAdd(&ab, IswNsensitive, (IswArgVal)False);
    }
    Widget btn = IswCreateManagedWidget("btBtn", commandWidgetClass,
                                        row, ab.args, ab.count);
    if (btn_cb) {
        IswAddCallback(btn, IswNcallback, btn_cb, a);
    }

    IswManageChild(row);
}

static void rebuild_devices(void)
{
    if (!dev_listbox) {
        return;
    }

    clear_listbox(dev_listbox);

    if (!has_adapter) {
        add_heading(dev_listbox, "Bluetooth unavailable");
        return;
    }

    if (!adapter.powered) {
        add_heading(dev_listbox, "Bluetooth is off");
        return;
    }

    int has_connected = 0;
    for (int i = 0; i < ndevices; i++) {
        if (devices[i].connected) {
            if (!has_connected) {
                add_heading(dev_listbox, "Connected");
            }
            has_connected = 1;
            if (devices[i].busy) {
                add_device_row(i, "Disconnecting...", NULL, 1);
            } else {
                add_device_row(i, "Disconnect", on_disconnect, 1);
            }
        }
    }

    if (has_connected) {
        add_heading(dev_listbox, "");
    }

    int has_paired = 0;
    for (int i = 0; i < ndevices; i++) {
        if (devices[i].paired && !devices[i].connected) {
            if (!has_paired) {
                add_heading(dev_listbox, "Paired");
            }
            has_paired = 1;
            if (devices[i].busy) {
                add_device_row(i, "Connecting...", NULL, 1);
            } else {
                add_device_row(i, "Connect", on_connect, 1);
            }
        }
    }

    if (has_paired) {
        add_heading(dev_listbox, "");
    }

    int has_available = 0;
    for (int i = 0; i < ndevices; i++) {
        if (!devices[i].paired) {
            if (!has_available) {
                add_heading(dev_listbox, "Available");
            }
            has_available = 1;
            if (devices[i].busy) {
                add_device_row(i, "Pairing...", NULL, 0);
            } else {
                add_device_row(i, "Pair", on_pair, 0);
            }
        }
    }

    if (!has_connected && !has_paired && !has_available) {
        add_heading(dev_listbox, adapter.discovering ? "Scanning..."
                                                     : "No devices");
    }
}

/* ---------- signal handling ---------- */

static void handle_properties_changed(DBusMessage *msg)
{
    const char *path = dbus_message_get_path(msg);
    if (!path) {
        return;
    }

    DBusMessageIter iter;
    if (!dbus_message_iter_init(msg, &iter)) {
        return;
    }

    const char *iface;
    dbus_message_iter_get_basic(&iter, &iface);
    dbus_message_iter_next(&iter);

    if (dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY) {
        return;
    }

    DBusMessageIter dict;
    dbus_message_iter_recurse(&iter, &dict);

    if (strcmp(iface, BLUEZ_ADAPTER_IFACE) == 0 &&
        has_adapter && strcmp(path, adapter.path) == 0) {
        parse_adapter_properties(&adapter, &dict);
        sync_adapter_widgets();
        rebuild_devices();
        return;
    }

    if (strcmp(iface, BLUEZ_DEVICE_IFACE) == 0) {
        BtDevice *dev = find_device(path);
        if (dev) {
            parse_device_properties(dev, &dict);
            rebuild_devices();
        }
    }
}

static void handle_interfaces_added(DBusMessage *msg)
{
    DBusMessageIter iter;
    if (!dbus_message_iter_init(msg, &iter)) {
        return;
    }

    const char *path;
    dbus_message_iter_get_basic(&iter, &path);
    dbus_message_iter_next(&iter);

    if (dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY) {
        return;
    }

    DBusMessageIter ifaces;
    dbus_message_iter_recurse(&iter, &ifaces);

    while (dbus_message_iter_get_arg_type(&ifaces) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter entry;
        dbus_message_iter_recurse(&ifaces, &entry);

        const char *iface;
        dbus_message_iter_get_basic(&entry, &iface);
        dbus_message_iter_next(&entry);

        DBusMessageIter props;
        dbus_message_iter_recurse(&entry, &props);

        if (strcmp(iface, BLUEZ_DEVICE_IFACE) == 0 && path_is_device(path) &&
            ndevices < BT_MAX_DEVICES && !find_device(path)) {
            BtDevice *d = &devices[ndevices++];
            memset(d, 0, sizeof(*d));
            snprintf(d->path, sizeof(d->path), "%s", path);
            parse_device_properties(d, &props);
            rebuild_devices();
        } else if (strcmp(iface, BLUEZ_ADAPTER_IFACE) == 0 && !has_adapter) {
            memset(&adapter, 0, sizeof(adapter));
            snprintf(adapter.path, sizeof(adapter.path), "%s", path);
            parse_adapter_properties(&adapter, &props);
            has_adapter = 1;
            sync_adapter_widgets();
            rebuild_devices();
        }

        dbus_message_iter_next(&ifaces);
    }
}

static void handle_interfaces_removed(DBusMessage *msg)
{
    DBusMessageIter iter;
    if (!dbus_message_iter_init(msg, &iter)) {
        return;
    }

    const char *path;
    dbus_message_iter_get_basic(&iter, &path);

    if (has_adapter && strcmp(path, adapter.path) == 0) {
        has_adapter = 0;
        ndevices = 0;
        memset(&adapter, 0, sizeof(adapter));
        sync_adapter_widgets();
        rebuild_devices();
        return;
    }

    for (int i = 0; i < ndevices; i++) {
        if (strcmp(devices[i].path, path) == 0) {
            ndevices--;
            if (i < ndevices) {
                devices[i] = devices[ndevices];
            }
            rebuild_devices();
            return;
        }
    }
}

static DBusHandlerResult
signal_filter(DBusConnection *conn, DBusMessage *msg, void *user_data)
{
    (void)conn; (void)user_data;

    if (dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_SIGNAL) {
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    const char *iface = dbus_message_get_interface(msg);
    const char *member = dbus_message_get_member(msg);
    if (!iface || !member) {
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    if (strcmp(iface, BLUEZ_PROPS_IFACE) == 0 &&
        strcmp(member, "PropertiesChanged") == 0) {
        handle_properties_changed(msg);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (strcmp(iface, BLUEZ_OBJMGR_IFACE) == 0) {
        if (strcmp(member, "InterfacesAdded") == 0) {
            handle_interfaces_added(msg);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        if (strcmp(member, "InterfacesRemoved") == 0) {
            handle_interfaces_removed(msg);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
    }

    if (strcmp(iface, "org.freedesktop.DBus") == 0 &&
        strcmp(member, "NameOwnerChanged") == 0) {
        const char *name = NULL, *old_owner = NULL, *new_owner = NULL;
        if (dbus_message_get_args(msg, NULL,
                                  DBUS_TYPE_STRING, &name,
                                  DBUS_TYPE_STRING, &old_owner,
                                  DBUS_TYPE_STRING, &new_owner,
                                  DBUS_TYPE_INVALID) &&
            strcmp(name, BLUEZ_SERVICE) == 0) {
            if (new_owner && new_owner[0]) {
                load_objects();
            } else {
                has_adapter = 0;
                ndevices = 0;
                memset(&adapter, 0, sizeof(adapter));
            }
            started_discovery = 0;
            sync_adapter_widgets();
            rebuild_devices();
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

static void bus_input_cb(IswPointer client_data, int *fd, IswInputId *id)
{
    (void)client_data; (void)fd; (void)id;

    if (!sys_bus) {
        return;
    }

    dbus_connection_read_write(sys_bus, 0);
    while (dbus_connection_dispatch(sys_bus) == DBUS_DISPATCH_DATA_REMAINS) {
        /* drain */
    }
}

static void bus_open(IswAppContext app)
{
    sys_bus = dbus_bus_get_private(DBUS_BUS_SYSTEM, NULL);
    if (!sys_bus) {
        return;
    }

    dbus_connection_set_exit_on_disconnect(sys_bus, FALSE);

    dbus_bus_add_match(sys_bus,
        "type='signal',sender='" BLUEZ_SERVICE "',"
        "interface='" BLUEZ_PROPS_IFACE "',"
        "member='PropertiesChanged'", NULL);
    dbus_bus_add_match(sys_bus,
        "type='signal',sender='" BLUEZ_SERVICE "',"
        "interface='" BLUEZ_OBJMGR_IFACE "'", NULL);
    dbus_bus_add_match(sys_bus,
        "type='signal',sender='org.freedesktop.DBus',"
        "interface='org.freedesktop.DBus',"
        "member='NameOwnerChanged',"
        "arg0='" BLUEZ_SERVICE "'", NULL);

    dbus_connection_add_filter(sys_bus, signal_filter, NULL, NULL);

    int fd = -1;
    if (dbus_connection_get_unix_fd(sys_bus, &fd) && fd >= 0) {
        bus_input = IswAppAddInput(app, fd, (IswPointer)IswInputReadMask,
                                   bus_input_cb, NULL);
        have_input = 1;
    }
}

static void bus_close(void)
{
    if (have_input) {
        IswRemoveInput(bus_input);
        have_input = 0;
    }
    if (sys_bus) {
        dbus_connection_remove_filter(sys_bus, signal_filter, NULL);
        dbus_connection_close(sys_bus);
        dbus_connection_unref(sys_bus);
        sys_bus = NULL;
    }
}

/* ---------- scan ---------- */

static void on_scan(Widget w, IswPointer client_data, IswPointer call_data)
{
    (void)w; (void)client_data; (void)call_data;

    if (adapter.discovering) {
        send_adapter_method("StopDiscovery");
        started_discovery = 0;
    } else if (send_adapter_method("StartDiscovery") == 0) {
        started_discovery = 1;
    }
}

/* ---------- layout ---------- */

/* Size the tabs to the settings window's content viewport.  The viewport
 * and its clip are windowless, so track the shell's geometry instead. */
static void fit_tabs(void)
{
    if (!tabs) {
        return;
    }

    Widget vp = IswParent(IswParent(tabs));
    int bw = 2 * (int)tabs->core.border_width;
    int w = (int)vp->core.width - bw;
    int h = (int)vp->core.height - TABS_TOP - bw;

    if (w < 2 || h < 2) {
        return;
    }
    if (w == (int)tabs->core.width && h == (int)tabs->core.height) {
        return;
    }

    IswArgBuilder ab = IswArgBuilderInit();
    IswArgWidth(&ab, w);
    IswArgHeight(&ab, h);
    IswSetValues(tabs, ab.args, ab.count);
}

static void on_shell_geometry(Widget w, IswPointer client_data,
                              IswEvent *event, Boolean *cont)
{
    (void)w; (void)client_data; (void)cont;
    if (event->kind == IswGeometry) {
        fit_tabs();
    }
}

static void fit_tabs_timeout(IswPointer client_data, IswIntervalId *id)
{
    (void)client_data; (void)id;
    fit_tabs();
}

static Widget make_label_row(Widget vbox, const char *label_text)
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

    return row;
}

static Widget make_toggle_row(Widget vbox, const char *label_text, int state)
{
    Widget row = make_label_row(vbox, label_text);

    IswArgBuilder ab = IswArgBuilderInit();
    IswArgLabel(&ab, "");
    IswArgBorderWidth(&ab, 0);
    IswArgToggleShape(&ab, IswToggleShapeSlide);
    IswArgState(&ab, state ? True : False);
    IswArgFlexAlign(&ab, IswFlexAlignCenter);
    return IswCreateManagedWidget("toggle", toggleWidgetClass,
                                  row, ab.args, ab.count);
}

static Widget make_value_row(Widget vbox, const char *label_text)
{
    Widget row = make_label_row(vbox, label_text);

    IswArgBuilder ab = IswArgBuilderInit();
    IswArgLabel(&ab, "—");
    IswArgBorderWidth(&ab, 0);
    IswArgJustify(&ab, IswJustifyLeft);
    IswArgFlexGrow(&ab, 1);
    IswArgFlexAlign(&ab, IswFlexAlignCenter);
    return IswCreateManagedWidget("value", labelWidgetClass,
                                  row, ab.args, ab.count);
}

static Widget bt_create(Widget parent, IswAppContext app)
{
    bus_open(app);
    load_objects();
    started_discovery = 0;

    IswArgBuilder ab = IswArgBuilderInit();
    IswArgWidth(&ab, TABS_W);
    IswArgHeight(&ab, TABS_H);
    IswArgBorderWidth(&ab, 1);
    IswArgTabHeight(&ab, 30);
    IswArgResizable(&ab, True);
    tabs = IswCreateWidget("btTabs", tabsWidgetClass, parent,
                           ab.args, ab.count);

    Widget shell = parent;
    while (shell && !IswIsShell(shell)) {
        shell = IswParent(shell);
    }
    if (shell) {
        IswAddEventHandler(shell, IswStructureNotifyMask, False,
                           on_shell_geometry, NULL);
    }
    IswAppAddTimeOut(app, 0, fit_tabs_timeout, NULL);

    /* Settings tab */
    IswArgBuilderReset(&ab);
    IswArgTabLabel(&ab, "Settings");
    IswArgOrientation(&ab, IswOrientVertical);
    IswArgSpacing(&ab, 8);
    IswArgBorderWidth(&ab, 0);
    Widget settings_page = IswCreateManagedWidget("settingsPage",
                                                  flexBoxWidgetClass,
                                                  tabs, ab.args, ab.count);

    power_toggle = make_toggle_row(settings_page, "Bluetooth:", 0);
    visible_toggle = make_toggle_row(settings_page,
                                     "Visible to other devices:", 0);
    name_label = make_value_row(settings_page, "Adapter:");
    addr_label = make_value_row(settings_page, "Address:");

    /* Devices tab */
    IswArgBuilderReset(&ab);
    IswArgTabLabel(&ab, "Devices");
    IswArgOrientation(&ab, IswOrientVertical);
    IswArgBorderWidth(&ab, 0);
    Widget devices_page = IswCreateManagedWidget("devicesPage",
                                                 flexBoxWidgetClass,
                                                 tabs, ab.args, ab.count);

    IswArgBuilderReset(&ab);
    IswArgFlexBasis(&ab, 40);
    IswArgDefaultDistance(&ab, 8);
    IswArgBorderWidth(&ab, 0);
    IswArgBorderBottom(&ab, 1);
    Widget scan_area = IswCreateManagedWidget("scanArea", formWidgetClass,
                                              devices_page, ab.args, ab.count);

    IswArgBuilderReset(&ab);
    IswArgLabel(&ab, "Scan");
    IswArgWidth(&ab, BUTTON_W);
    scan_btn = IswCreateManagedWidget("scanBtn", commandWidgetClass,
                                      scan_area, ab.args, ab.count);
    IswAddCallback(scan_btn, IswNcallback, on_scan, NULL);

    IswArgBuilderReset(&ab);
    IswArgFlexGrow(&ab, 1);
    IswArgBorderWidth(&ab, 0);
    IswArgAllowVert(&ab, True);
    IswArgAllowHoriz(&ab, False);
    IswArgUseRight(&ab, True);
    Widget vp = IswCreateManagedWidget("devViewport", viewportWidgetClass,
                                       devices_page, ab.args, ab.count);

    IswArgBuilderReset(&ab);
    IswArgSelectionMode(&ab, IswListBoxSelectNone);
    IswArgBuilderAdd(&ab, IswNshowSeparators, (IswArgVal)True);
    IswArgRowSpacing(&ab, 2);
    dev_listbox = IswCreateManagedWidget("devList", listBoxWidgetClass,
                                         vp, ab.args, ab.count);

    IswTabsSetTop(tabs, settings_page);

    sync_adapter_widgets();
    rebuild_devices();

    return tabs;
}

/* ---------- panel ops ---------- */

static void apply_visible(int visible)
{
    if (visible) {
        dbus_uint32_t timeout = 0;
        set_adapter_property("DiscoverableTimeout", DBUS_TYPE_UINT32,
                             &timeout);
    }
    set_adapter_bool("Discoverable", visible);
}

static void bt_apply(void)
{
    int powered = get_toggle(power_toggle);
    int visible = get_toggle(visible_toggle);
    int visible_changed = visible != saved_visible;

    /* BlueZ rejects Discoverable on an unpowered adapter: change it
     * before powering off, after powering on. */
    if (visible_changed && !powered) {
        apply_visible(visible);
    }

    if (powered != saved_powered) {
        set_adapter_bool("Powered", powered);
    }

    if (visible_changed && powered) {
        apply_visible(visible);
    }
}

static void bt_revert(void)
{
    set_toggle(power_toggle, saved_powered);
    set_toggle(visible_toggle, saved_visible);
}

static int bt_has_changes(void)
{
    if (!power_toggle) {
        return 0;
    }
    return get_toggle(power_toggle) != saved_powered ||
           get_toggle(visible_toggle) != saved_visible;
}

static void bt_destroy(void)
{
    if (started_discovery && adapter.discovering) {
        DBusMessage *msg = dbus_message_new_method_call(
            BLUEZ_SERVICE, adapter.path, BLUEZ_ADAPTER_IFACE,
            "StopDiscovery");
        if (msg && sys_bus) {
            dbus_connection_send(sys_bus, msg, NULL);
            dbus_connection_flush(sys_bus);
        }
        if (msg) {
            dbus_message_unref(msg);
        }
    }
    started_discovery = 0;

    tabs = NULL;
    power_toggle = NULL;
    visible_toggle = NULL;
    name_label = NULL;
    addr_label = NULL;
    scan_btn = NULL;
    dev_listbox = NULL;

    bus_close();
}

const IsdeSettingsPanel panel_bluetooth = {
    .name        = "Bluetooth",
    .icon        = "bluetooth-active",
    .section     = "bluetooth",
    .create      = bt_create,
    .apply       = bt_apply,
    .revert      = bt_revert,
    .has_changes = bt_has_changes,
    .destroy     = bt_destroy,
};
