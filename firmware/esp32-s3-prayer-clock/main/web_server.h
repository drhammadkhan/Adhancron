#pragma once

#include <stdbool.h>

#include "audio_storage.h"
#include "settings.h"

typedef void (*web_play_callback_t)(audio_track_t track);
typedef bool (*web_playback_active_t)(void);

void web_server_start(
    adhan_settings_t *settings,
    bool *storage_mounted,
    bool *sd_card_mounted,
    bool *adhan_audio_available,
    bool *takbeer_audio_available,
    web_play_callback_t play_callback,
    web_playback_active_t playback_active);
