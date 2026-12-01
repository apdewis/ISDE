/*
 * xsettings.h — XSETTINGS manager (freedesktop XSETTINGS specification)
 *
 * Owns the _XSETTINGS_S<screen> selection and publishes the settings table
 * in the _XSETTINGS_SETTINGS property of the owner window.
 */
#ifndef ISDE_XSETTINGS_H
#define ISDE_XSETTINGS_H

#include <stdint.h>
#include <xcb/xcb.h>

typedef struct XSettings XSettings;

/* Create the owner window.  The selection is not claimed until
 * xsettings_claim(), so the table can be committed first. */
XSettings *xsettings_new(xcb_connection_t *conn, xcb_screen_t *screen,
                         int screen_num);
void       xsettings_free(XSettings *xs);

/* Take ownership of _XSETTINGS_S<screen>, replacing any current owner, and
 * announce it with a MANAGER client message.  Returns 0 on success. */
int        xsettings_claim(XSettings *xs);

/* Rebuild the table: xsettings_begin(), set every current setting, then
 * xsettings_commit().  Settings not set since begin are removed. */
void       xsettings_begin(XSettings *xs);
void       xsettings_set_int(XSettings *xs, const char *name, int32_t value);
void       xsettings_set_string(XSettings *xs, const char *name,
                                const char *value);
void       xsettings_commit(XSettings *xs);

/* Handle SelectionClear for the managed selection.  Returns 1 if the event
 * was consumed. */
int        xsettings_handle_event(XSettings *xs, xcb_generic_event_t *ev);

#endif /* ISDE_XSETTINGS_H */
