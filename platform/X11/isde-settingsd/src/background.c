#define _POSIX_C_SOURCE 200809L
/*
 * background.c — desktop background from [desktop.background]
 */
#include "settingsd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cairo/cairo.h>
#include <cairo/cairo-xcb.h>
#include <ISW/ISWImage.h>

#include "isde-config.h"

static uint32_t parse_hex_color(const char *s, uint32_t fallback)
{
    if (!s) return fallback;
    if (*s == '#') s++;
    char *end;
    unsigned long v = strtoul(s, &end, 16);
    if (end == s) return fallback;
    return (uint32_t)(v & 0xFFFFFF);
}

static xcb_visualtype_t *find_root_visual(xcb_screen_t *screen)
{
    xcb_depth_iterator_t di = xcb_screen_allowed_depths_iterator(screen);
    for (; di.rem; xcb_depth_next(&di)) {
        xcb_visualtype_iterator_t vi = xcb_depth_visuals_iterator(di.data);
        for (; vi.rem; xcb_visualtype_next(&vi)) {
            if (vi.data->visual_id == screen->root_visual)
                return vi.data;
        }
    }
    return NULL;
}

static void set_root_pixmap_atoms(xcb_connection_t *conn,
                                  xcb_window_t root,
                                  xcb_pixmap_t pixmap)
{
    const char *names[] = {"_XROOTPMAP_ID", "ESETROOT_PMAP_ID"};
    xcb_intern_atom_cookie_t cookies[2];
    for (int i = 0; i < 2; i++)
        cookies[i] = xcb_intern_atom(conn, 0, strlen(names[i]), names[i]);
    for (int i = 0; i < 2; i++) {
        xcb_intern_atom_reply_t *r = xcb_intern_atom_reply(conn, cookies[i], NULL);
        if (r) {
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, root,
                                r->atom, XCB_ATOM_PIXMAP, 32, 1, &pixmap);
            free(r);
        }
    }
}

void background_apply(Settingsd *sd)
{
    xcb_connection_t *conn = sd->conn;

    char errbuf[256];
    IsdeConfig *cfg = isde_config_load_xdg("isde.toml", errbuf, sizeof(errbuf));
    if (!cfg) return;

    IsdeConfigTable *root_tbl = isde_config_root(cfg);
    IsdeConfigTable *desk = isde_config_table(root_tbl, "desktop");
    IsdeConfigTable *bg = desk ? isde_config_table(desk, "background") : NULL;

    free(sd->bg_image_path);
    sd->bg_image_path = NULL;

    if (bg) {
        const char *mode = isde_config_string(bg, "mode", "solid");
        sd->bg_mode = (strcmp(mode, "image") == 0) ? BG_MODE_IMAGE : BG_MODE_SOLID;
        sd->bg_color = parse_hex_color(
            isde_config_string(bg, "color", "#1a1a2e"), 0x1a1a2e);
        const char *img = isde_config_string(bg, "image", NULL);
        if (img && img[0]) sd->bg_image_path = strdup(img);
    } else {
        sd->bg_mode = BG_MODE_SOLID;
        sd->bg_color = 0x1a1a2e;
    }
    isde_config_free(cfg);

    xcb_screen_t *screen = sd->screen;
    xcb_window_t root_win = screen->root;
    int sw = screen->width_in_pixels;
    int sh = screen->height_in_pixels;

    if (sd->bg_mode == BG_MODE_IMAGE && sd->bg_image_path) {
        xcb_visualtype_t *visual = find_root_visual(screen);
        if (!visual) goto solid_fallback;

        ISWImage *img = ISWImageLoad(sd->bg_image_path, 96.0, NULL);
        if (!img) {
            fprintf(stderr, "isde-settingsd: cannot load background image: %s\n",
                    sd->bg_image_path);
            goto solid_fallback;
        }

        unsigned int iw, ih;
        const unsigned char *rgba = ISWImageRasterize(img, sw, sh, &iw, &ih);
        if (!rgba || iw == 0 || ih == 0) {
            ISWImageDestroy(img);
            goto solid_fallback;
        }

        xcb_pixmap_t pixmap = xcb_generate_id(conn);
        xcb_create_pixmap(conn, screen->root_depth, pixmap, root_win, sw, sh);

        cairo_surface_t *surface =
            cairo_xcb_surface_create(conn, pixmap, visual, sw, sh);
        cairo_t *cr = cairo_create(surface);

        cairo_surface_t *img_surface =
            cairo_image_surface_create_for_data(
                (unsigned char *)rgba, CAIRO_FORMAT_ARGB32, iw, ih, iw * 4);

        /* ISWImage produces RGBA; Cairo wants premultiplied ARGB in native
         * byte order.  Swizzle the buffer in-place before painting. */
        unsigned char *px = (unsigned char *)rgba;
        for (unsigned int i = 0; i < iw * ih; i++) {
            unsigned char r = px[0], g = px[1], b = px[2], a = px[3];
            unsigned char ra = (unsigned char)((r * a + 127) / 255);
            unsigned char ga = (unsigned char)((g * a + 127) / 255);
            unsigned char ba = (unsigned char)((b * a + 127) / 255);
            px[0] = ba; px[1] = ga; px[2] = ra; px[3] = a;
            px += 4;
        }
        cairo_surface_mark_dirty(img_surface);

        cairo_scale(cr, (double)sw / iw, (double)sh / ih);
        cairo_set_source_surface(cr, img_surface, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
        cairo_paint(cr);

        cairo_surface_destroy(img_surface);
        cairo_destroy(cr);
        cairo_surface_flush(surface);
        cairo_surface_destroy(surface);
        ISWImageDestroy(img);

        uint32_t val = pixmap;
        xcb_change_window_attributes(conn, root_win,
                                     XCB_CW_BACK_PIXMAP, &val);
        xcb_clear_area(conn, 0, root_win, 0, 0, sw, sh);
        set_root_pixmap_atoms(conn, root_win, pixmap);
        xcb_flush(conn);

        fprintf(stderr, "isde-settingsd: background image: %s (%ux%u → %dx%d)\n",
                sd->bg_image_path, iw, ih, sw, sh);
        return;
    }

solid_fallback:;
    uint32_t pixel = sd->bg_color;
    /* Allocate a matching pixel value if the screen depth is not 24/32,
     * but for TrueColor visuals the RGB value is the pixel. */
    xcb_change_window_attributes(conn, root_win, XCB_CW_BACK_PIXEL, &pixel);
    xcb_clear_area(conn, 0, root_win, 0, 0, sw, sh);

    /* Clear root pixmap atoms so compositors don't use a stale pixmap */
    set_root_pixmap_atoms(conn, root_win, XCB_PIXMAP_NONE);
    xcb_flush(conn);

    fprintf(stderr, "isde-settingsd: background color: #%06x\n", sd->bg_color);
}

void background_cleanup(Settingsd *sd)
{
    free(sd->bg_image_path);
    sd->bg_image_path = NULL;
}
