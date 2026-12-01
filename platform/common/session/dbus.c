#include <dbus/dbus.h>
#include <stdio.h>
#include <string.h>
#include "session.h"

/* ---------- DM D-Bus helper ---------- */

void dm_dbus_call(const char *method)
{
    DBusError err;
    dbus_error_init(&err);
    DBusConnection *conn = dbus_bus_get(DBUS_BUS_SYSTEM, &err);
    if (!conn) {
        fprintf(stderr, "isde-session: D-Bus: %s\n",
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
