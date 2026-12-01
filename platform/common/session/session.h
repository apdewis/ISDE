/*
 * session.h — isde-session internal header
 */
#ifndef ISDE_SESSION_H
#define ISDE_SESSION_H


#include "isde-config.h"
#include "dbus.h"
#include "isde-xdg.h"

#include <signal.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>
#include <dbus/dbus.h>

/* ---------- Child process ---------- */
typedef struct Child {
    pid_t       pid;
    char       *command;      /* Original command string */
    int         respawn;      /* 1 if @-prefixed (restart on crash) */
    int         is_wm;        /* 1 if this is the window manager */
    int         is_panel;     /* 1 if this is the panel */
    long long   start_ms;     /* CLOCK_MONOTONIC when spawned */
    int         rapid_crashes; /* consecutive crashes within RAPID_CRASH_WINDOW */
    struct Child *next;
} Child;

/* Pending delayed respawn (child that crashed too fast). */
typedef struct PendingRespawn {
    char       *command;
    int         is_wm;
    int         is_panel;
    int         rapid_crashes;
    long long   deadline_ms;  /* when to actually respawn */
    struct PendingRespawn *next;
} PendingRespawn;

/* ---------- Session state ---------- */
typedef struct Session {
    /* Config */
    char       *wm_command;
    char       *panel_command;
    char       *fm_command;
    char       *settings_daemon_command;

    /* Child process list */
    Child      *children;
    PendingRespawn *pending_respawns;

    /* Autostart entries from the autostart file */
    char      **autostart_cmds;
    int        *autostart_respawn;
    int         autostart_count;

    void        *server_context;
    int               screen_num;

    /* Event loop: self-pipe carrying SIGCHLD notifications into poll() */
    int               sigchld_pipe[2];

    /* Confirmation overlay process */
    pid_t             confirm_pid;    /* isde-confirm child, or 0 */

    /* Liveness pipe: parent holds write end, children inherit read end.
     * EOF on read end signals parent death. */
    int               death_pipe[2];

    /* D-Bus */
    DBusConnection   *system_bus;     /* system bus for DM signals */
    DBusConnection   *session_bus;    /* session bus for org.isde.Session */

    /* Pending confirmation action from ConfirmationRequested signal */
    char              confirm_action[16];

    int         running;
} Session;

void dm_dbus_call(const char *method);

/* ---------- session.c ---------- */
int  session_init(Session *s);
void session_run(Session *s);
void session_cleanup(Session *s);
void session_shutdown(Session *s);

void child_kill_all(Session *s);

/* ---------- autostart.c ---------- */
int  autostart_load(Session *s, const char *path);
void autostart_load_xdg(Session *s);
void autostart_free(Session *s);

#endif /* ISDE_SESSION_H */
