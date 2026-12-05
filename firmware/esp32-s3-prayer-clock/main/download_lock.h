#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Only one large HTTPS download at a time (firmware update, default adhan,
 * Fajr adhan sync). Each TLS session needs tens of KB of internal RAM, and
 * running two at once can starve both mid-transfer.
 */
void download_lock_init(void);
bool download_lock_take(uint32_t wait_ms);
void download_lock_give(void);
