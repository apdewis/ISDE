/* FreeBSD audio backend stub */
#include "tray-audio.h"

#include <stddef.h>

int ta_pw_init(TrayAudio *ta)
{
    (void)ta;
    return -1;
}

void ta_pw_cleanup(TrayAudio *ta)
{
    (void)ta;
}

void ta_pw_set_volume(TrayAudio *ta, uint32_t node_id, float volume)
{
    (void)ta;
    (void)node_id;
    (void)volume;
}

void ta_pw_set_mute(TrayAudio *ta, uint32_t node_id, int muted)
{
    (void)ta;
    (void)node_id;
    (void)muted;
}

void ta_pw_set_default_sink(TrayAudio *ta, uint32_t node_id)
{
    (void)ta;
    (void)node_id;
}

void ta_pw_set_default_source(TrayAudio *ta, uint32_t node_id)
{
    (void)ta;
    (void)node_id;
}

SinkInfo *ta_find_sink(TrayAudio *ta, uint32_t id)
{
    (void)ta;
    (void)id;
    return NULL;
}

SourceInfo *ta_find_source(TrayAudio *ta, uint32_t id)
{
    (void)ta;
    (void)id;
    return NULL;
}

StreamInfo *ta_find_stream(TrayAudio *ta, uint32_t id)
{
    (void)ta;
    (void)id;
    return NULL;
}

SinkInfo *ta_default_sink(TrayAudio *ta)
{
    (void)ta;
    return NULL;
}

SourceInfo *ta_default_source(TrayAudio *ta)
{
    (void)ta;
    return NULL;
}

DeviceInfo *ta_find_device(TrayAudio *ta, uint32_t id)
{
    (void)ta;
    (void)id;
    return NULL;
}
