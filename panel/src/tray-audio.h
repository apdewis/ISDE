/*
 * tray-audio.h — audio tray module (PipeWire) for isde-panel
 */
#ifndef ISDE_TRAY_AUDIO_H
#define ISDE_TRAY_AUDIO_H

#include "panel.h"

#include <ISW/Tabs.h>
#include <ISW/Slider.h>
#include <ISW/Toggle.h>
#include <ISW/ListBox.h>
#include <ISW/ListBoxRow.h>
#include <ISW/SmeBSB.h>
#include <ISW/SmeLine.h>

#ifdef ISDE_HAVE_PIPEWIRE
#include <pipewire/pipewire.h>
#include <pipewire/extensions/metadata.h>
#include <spa/param/props.h>
#include <spa/param/route.h>
#include <spa/pod/builder.h>
#include <spa/pod/parser.h>
#include <spa/pod/iter.h>
#include <spa/param/param.h>
#endif

/* ---------- limits ---------- */

#define MAX_SINKS    32
#define MAX_SOURCES  32
#define MAX_STREAMS  64
#ifdef ISDE_HAVE_PIPEWIRE
#define MAX_CHANNELS 16
#define MAX_DEVICES  16
#endif

/* ---------- audio state ---------- */

#ifdef ISDE_HAVE_PIPEWIRE
typedef struct DeviceInfo {
    uint32_t         id;                    /* PipeWire device global ID */
    struct pw_proxy *proxy;
    struct spa_hook  listener;
    void            *ta;                    /* TrayAudio back-pointer */
} DeviceInfo;
#else
typedef struct DeviceInfo DeviceInfo;
#endif

typedef struct SinkInfo {
    uint32_t    id;                         /* PipeWire node ID */
    char        name[256];                  /* node.description */
    char        node_name[256];             /* node.name (for metadata matching) */
#ifdef ISDE_HAVE_PIPEWIRE
    float       channel_volumes[MAX_CHANNELS];
    int         n_channels;
#endif
    float       volume;                     /* 0.0-1.0 average */
    int         muted;
    int         is_default;
#ifdef ISDE_HAVE_PIPEWIRE
    uint32_t    device_id;                  /* PW device global ID (from device.id prop) */
    int         card_profile_device;        /* device-internal index (from card.profile.device) */
    int         route_index;                /* active route index for this sink */
    struct pw_proxy *proxy;
    struct spa_hook  listener;
#endif
} SinkInfo;

typedef struct SourceInfo {
    uint32_t    id;
    char        name[256];
    char        node_name[256];
#ifdef ISDE_HAVE_PIPEWIRE
    float       channel_volumes[MAX_CHANNELS];
    int         n_channels;
#endif
    float       volume;
    int         muted;
    int         is_default;
#ifdef ISDE_HAVE_PIPEWIRE
    uint32_t    device_id;
    int         card_profile_device;
    int         route_index;
    struct pw_proxy *proxy;
    struct spa_hook  listener;
#endif
} SourceInfo;

typedef struct StreamInfo {
    uint32_t    id;                         /* PipeWire node ID */
    char        name[256];                  /* application.name */
#ifdef ISDE_HAVE_PIPEWIRE
    float       channel_volumes[MAX_CHANNELS];
    int         n_channels;
#endif
    float       volume;                     /* 0.0-1.0 average */
    int         muted;
#ifdef ISDE_HAVE_PIPEWIRE
    struct pw_proxy *proxy;
    struct spa_hook  listener;
#endif
} StreamInfo;

/* ---------- tray module state ---------- */

typedef struct TrayAudio {
    struct Panel        *panel;
    Widget               icon;
    int                  icon_state;        /* 0=muted 1=low 2=med 3=high */

    /* Popup */
    Widget               popup_shell;
    Widget               popup_outer;
    Widget               tabs;
    Widget               output_page;
    Widget               input_page;
    Widget               app_page;
    int                  popup_visible;
    int                  updating;      /* suppress widget callbacks during programmatic updates */

    /* Right-click menu (windowless SimpleMenu; shell is IswParent(menu_shell)) */
    Widget               menu_shell;

    /* Audio state */
    SinkInfo             sinks[MAX_SINKS];
    int                  nsinks;
#ifdef ISDE_HAVE_PIPEWIRE
    uint32_t             default_sink_id;
#endif

    SourceInfo           sources[MAX_SOURCES];
    int                  nsources;
#ifdef ISDE_HAVE_PIPEWIRE
    uint32_t             default_source_id;
#endif

    StreamInfo           streams[MAX_STREAMS];
    int                  nstreams;

    /* PipeWire */
#ifdef ISDE_HAVE_PIPEWIRE
    DeviceInfo           devices[MAX_DEVICES];
    int                  ndevices;

    struct pw_main_loop *pw_main_loop;
    struct pw_loop      *pw_loop;       /* from pw_main_loop_get_loop */
    struct pw_context   *pw_context;
    struct pw_core      *pw_core;
    struct pw_registry  *pw_registry;
    struct spa_hook      registry_listener;
    struct spa_hook      core_listener;

    /* Metadata proxy for default sink tracking */
    struct pw_proxy     *metadata;
    struct spa_hook      metadata_listener;
#endif

    /* Small font for popup widgets */
    IswFontStruct       *small_font;

    /* Manual-choice persistence (tray-audio-state.c) */
    char    *manual_default_sink;     /* node_name, or NULL */
    char    *manual_default_source;   /* node_name, or NULL */
    IswIntervalId save_timer;        /* debounced save timeout id */
    int      save_pending;            /* set when a save is scheduled */
} TrayAudio;

/* ---------- tray-audio.c ---------- */
void tn_audio_init(struct Panel *p);
void tn_audio_cleanup(struct Panel *p);
void tn_audio_update_icon(TrayAudio *ta);
void tn_audio_reload_theme(TrayAudio *ta);

/* ---------- tray-audio-pipewire.c ---------- */
int  ta_pw_init(TrayAudio *ta);
void ta_pw_cleanup(TrayAudio *ta);
void ta_pw_set_volume(TrayAudio *ta, uint32_t node_id, float volume);
void ta_pw_set_mute(TrayAudio *ta, uint32_t node_id, int muted);
void ta_pw_set_default_sink(TrayAudio *ta, uint32_t node_id);
void ta_pw_set_default_source(TrayAudio *ta, uint32_t node_id);

/* Lookup helpers */
SinkInfo   *ta_find_sink(TrayAudio *ta, uint32_t id);
SourceInfo *ta_find_source(TrayAudio *ta, uint32_t id);
StreamInfo *ta_find_stream(TrayAudio *ta, uint32_t id);
SinkInfo   *ta_default_sink(TrayAudio *ta);
SourceInfo *ta_default_source(TrayAudio *ta);
DeviceInfo *ta_find_device(TrayAudio *ta, uint32_t id);

/* ---------- tray-audio-popup.c ---------- */
void ta_popup_init(TrayAudio *ta);
void ta_popup_show(TrayAudio *ta);
void ta_popup_hide(TrayAudio *ta);
void ta_popup_update(TrayAudio *ta);
void ta_popup_cleanup(TrayAudio *ta);

void ta_menu_init(TrayAudio *ta);
void ta_menu_show(TrayAudio *ta);
void ta_menu_cleanup(TrayAudio *ta);

/* ---------- tray-audio-state.c ---------- */
void ta_state_load(TrayAudio *ta);                 /* read audio-state.toml at init */
void ta_state_schedule_save(TrayAudio *ta);        /* arm/refresh 1s debounce timer */
void ta_state_save_now(TrayAudio *ta);             /* flush immediately (cleanup) */
void ta_state_cleanup(TrayAudio *ta);              /* cancel timer, free strings */

/* Record a manual action (called from popup/menu callbacks) */
void ta_state_record_default_sink(TrayAudio *ta, const char *node_name);
void ta_state_record_default_source(TrayAudio *ta, const char *node_name);
void ta_state_record_volume(TrayAudio *ta, int is_source,
                            const char *node_name, float volume);
void ta_state_record_mute(TrayAudio *ta, int is_source,
                          const char *node_name, int muted);

/* Reapply: called when a node is bound or default metadata changes */
void ta_state_apply_for_node(TrayAudio *ta, int is_source, const char *node_name);
void ta_state_apply_defaults(TrayAudio *ta);

#endif /* ISDE_TRAY_AUDIO_H */
