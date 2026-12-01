#define _POSIX_C_SOURCE 200809L
/*
 * xsettings.c — XSETTINGS manager
 *
 * Wire format of _XSETTINGS_SETTINGS (all multi-byte values in the byte
 * order given by the first byte):
 *   CARD8  byte-order (0 = LSBFirst, 1 = MSBFirst), 3 pad
 *   CARD32 serial
 *   CARD32 number of settings
 *   per setting:
 *     CARD8  type (0 = integer, 1 = string), 1 pad
 *     CARD16 name length, name padded to 4
 *     CARD32 last-change serial
 *     integer: INT32 value
 *     string:  CARD32 length, bytes padded to 4
 */
#include "xsettings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
    XS_TYPE_INT    = 0,
    XS_TYPE_STRING = 1
} XsType;

typedef struct XsEntry {
    char           *name;
    XsType          type;
    int32_t         ival;
    char           *sval;
    uint32_t        serial;   /* serial of the commit that last changed it */
    int             seen;     /* set since xsettings_begin() */
    struct XsEntry *next;
} XsEntry;

struct XSettings {
    xcb_connection_t *conn;
    xcb_window_t      root;
    xcb_window_t      window;
    xcb_atom_t        selection;      /* _XSETTINGS_S<screen> */
    xcb_atom_t        settings_atom;  /* _XSETTINGS_SETTINGS */
    xcb_atom_t        manager_atom;   /* MANAGER */
    int               lost;           /* another manager took the selection */
    uint32_t          serial;
    XsEntry          *entries;
};

static xcb_atom_t intern(xcb_connection_t *conn, const char *name)
{
    xcb_intern_atom_reply_t *r = xcb_intern_atom_reply(conn,
        xcb_intern_atom(conn, 0, strlen(name), name), NULL);
    if (!r) {
        return XCB_ATOM_NONE;
    }
    xcb_atom_t a = r->atom;
    free(r);
    return a;
}

XSettings *xsettings_new(xcb_connection_t *conn, xcb_screen_t *screen,
                         int screen_num)
{
    XSettings *xs = calloc(1, sizeof(*xs));
    if (!xs) {
        return NULL;
    }
    xs->conn = conn;
    xs->root = screen->root;

    char selname[32];
    snprintf(selname, sizeof(selname), "_XSETTINGS_S%d", screen_num);
    xs->selection     = intern(conn, selname);
    xs->settings_atom = intern(conn, "_XSETTINGS_SETTINGS");
    xs->manager_atom  = intern(conn, "MANAGER");

    uint32_t vals[2] = { 1, XCB_EVENT_MASK_PROPERTY_CHANGE };
    xs->window = xcb_generate_id(conn);
    xcb_create_window(conn, XCB_COPY_FROM_PARENT, xs->window, xs->root,
                      -1, -1, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY,
                      XCB_COPY_FROM_PARENT,
                      XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK, vals);
    xcb_flush(conn);
    return xs;
}

void xsettings_free(XSettings *xs)
{
    if (!xs) {
        return;
    }
    while (xs->entries) {
        XsEntry *e = xs->entries;
        xs->entries = e->next;
        free(e->name);
        free(e->sval);
        free(e);
    }
    xcb_destroy_window(xs->conn, xs->window);
    xcb_flush(xs->conn);
    free(xs);
}

/* Obtain a server timestamp by appending zero bytes to a property on the
 * owner window and waiting for the resulting PropertyNotify. */
static xcb_timestamp_t server_time(XSettings *xs)
{
    xcb_change_property(xs->conn, XCB_PROP_MODE_APPEND, xs->window,
                        xs->settings_atom, xs->settings_atom, 8, 0, NULL);
    xcb_flush(xs->conn);

    xcb_generic_event_t *ev;
    while ((ev = xcb_wait_for_event(xs->conn))) {
        if ((ev->response_type & ~0x80) == XCB_PROPERTY_NOTIFY) {
            xcb_property_notify_event_t *pn =
                (xcb_property_notify_event_t *)ev;
            if (pn->window == xs->window) {
                xcb_timestamp_t t = pn->time;
                free(ev);
                return t;
            }
        }
        free(ev);
    }
    return XCB_CURRENT_TIME;
}

int xsettings_claim(XSettings *xs)
{
    if (!xs || xs->selection == XCB_ATOM_NONE) {
        return -1;
    }

    xcb_timestamp_t t = server_time(xs);
    xcb_set_selection_owner(xs->conn, xs->window, xs->selection, t);

    xcb_get_selection_owner_reply_t *r = xcb_get_selection_owner_reply(
        xs->conn, xcb_get_selection_owner(xs->conn, xs->selection), NULL);
    int owned = r && r->owner == xs->window;
    free(r);
    if (!owned) {
        fprintf(stderr, "isde-settingsd: could not acquire XSETTINGS "
                "selection\n");
        return -1;
    }
    xs->lost = 0;

    xcb_client_message_event_t cm;
    memset(&cm, 0, sizeof(cm));
    cm.response_type  = XCB_CLIENT_MESSAGE;
    cm.format         = 32;
    cm.window         = xs->root;
    cm.type           = xs->manager_atom;
    cm.data.data32[0] = t;
    cm.data.data32[1] = xs->selection;
    cm.data.data32[2] = xs->window;
    xcb_send_event(xs->conn, 0, xs->root, XCB_EVENT_MASK_STRUCTURE_NOTIFY,
                   (const char *)&cm);
    xcb_flush(xs->conn);

    fprintf(stderr, "isde-settingsd: XSETTINGS manager active\n");
    return 0;
}

void xsettings_begin(XSettings *xs)
{
    if (!xs) {
        return;
    }
    for (XsEntry *e = xs->entries; e; e = e->next) {
        e->seen = 0;
    }
}

static XsEntry *entry_get(XSettings *xs, const char *name)
{
    for (XsEntry *e = xs->entries; e; e = e->next) {
        if (strcmp(e->name, name) == 0) {
            return e;
        }
    }
    XsEntry *e = calloc(1, sizeof(*e));
    if (!e) {
        return NULL;
    }
    e->name = strdup(name);
    e->type = XS_TYPE_INT;
    e->serial = xs->serial + 1;
    e->next = xs->entries;
    xs->entries = e;
    return e;
}

void xsettings_set_int(XSettings *xs, const char *name, int32_t value)
{
    if (!xs) {
        return;
    }
    XsEntry *e = entry_get(xs, name);
    if (!e) {
        return;
    }
    if (e->type != XS_TYPE_INT || e->ival != value) {
        e->type = XS_TYPE_INT;
        e->ival = value;
        free(e->sval);
        e->sval = NULL;
        e->serial = xs->serial + 1;
    }
    e->seen = 1;
}

void xsettings_set_string(XSettings *xs, const char *name, const char *value)
{
    if (!xs || !value) {
        return;
    }
    XsEntry *e = entry_get(xs, name);
    if (!e) {
        return;
    }
    if (e->type != XS_TYPE_STRING || !e->sval || strcmp(e->sval, value) != 0) {
        e->type = XS_TYPE_STRING;
        free(e->sval);
        e->sval = strdup(value);
        e->serial = xs->serial + 1;
    }
    e->seen = 1;
}

static size_t pad4(size_t n)
{
    return (n + 3) & ~(size_t)3;
}

static void put16(unsigned char **p, uint16_t v)
{
    memcpy(*p, &v, 2);
    *p += 2;
}

static void put32(unsigned char **p, uint32_t v)
{
    memcpy(*p, &v, 4);
    *p += 4;
}

void xsettings_commit(XSettings *xs)
{
    if (!xs) {
        return;
    }

    /* Drop settings that were not set since xsettings_begin() */
    XsEntry **pp = &xs->entries;
    while (*pp) {
        XsEntry *e = *pp;
        if (!e->seen) {
            *pp = e->next;
            free(e->name);
            free(e->sval);
            free(e);
        } else {
            pp = &e->next;
        }
    }

    xs->serial++;

    size_t len = 12;
    uint32_t count = 0;
    for (XsEntry *e = xs->entries; e; e = e->next) {
        len += 4 + pad4(strlen(e->name)) + 4;
        if (e->type == XS_TYPE_INT) {
            len += 4;
        } else {
            len += 4 + pad4(strlen(e->sval));
        }
        count++;
    }

    unsigned char *buf = calloc(1, len);
    if (!buf) {
        return;
    }

    uint16_t probe = 1;
    unsigned char *p = buf;
    p[0] = (*(unsigned char *)&probe == 1) ? 0 : 1;  /* LSBFirst : MSBFirst */
    p += 4;
    put32(&p, xs->serial);
    put32(&p, count);

    for (XsEntry *e = xs->entries; e; e = e->next) {
        size_t nlen = strlen(e->name);
        p[0] = (unsigned char)e->type;
        p += 2;
        put16(&p, (uint16_t)nlen);
        memcpy(p, e->name, nlen);
        p += pad4(nlen);
        put32(&p, e->serial);
        if (e->type == XS_TYPE_INT) {
            put32(&p, (uint32_t)e->ival);
        } else {
            size_t slen = strlen(e->sval);
            put32(&p, (uint32_t)slen);
            memcpy(p, e->sval, slen);
            p += pad4(slen);
        }
    }

    if (!xs->lost) {
        xcb_change_property(xs->conn, XCB_PROP_MODE_REPLACE, xs->window,
                            xs->settings_atom, xs->settings_atom, 8,
                            (uint32_t)len, buf);
        xcb_flush(xs->conn);
    }
    free(buf);
}

int xsettings_handle_event(XSettings *xs, xcb_generic_event_t *ev)
{
    if (!xs || (ev->response_type & ~0x80) != XCB_SELECTION_CLEAR) {
        return 0;
    }
    xcb_selection_clear_event_t *sc = (xcb_selection_clear_event_t *)ev;
    if (sc->owner != xs->window || sc->selection != xs->selection) {
        return 0;
    }
    xs->lost = 1;
    fprintf(stderr, "isde-settingsd: XSETTINGS selection taken by another "
            "manager, no longer publishing XSETTINGS\n");
    return 1;
}
