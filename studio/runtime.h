#pragma once
#include "core.h"
bool ks_frame(uint8_t[KS_KEYS][3]);
int ks_lighting_action(unsigned action, int value);
bool ks_lighting_on(void);
void ks_show_battery(void);

void ks_peer_release(uint8_t out[12]);
// Returns the cached battery for the same peer, or zero when unavailable.
uint8_t ks_peer_release_at(uint8_t index, uint8_t out[12]);
