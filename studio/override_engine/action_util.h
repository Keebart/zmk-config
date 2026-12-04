#pragma once
#include <stdint.h>
uint8_t get_mods(void);
uint8_t get_oneshot_mods(void);
uint8_t get_oneshot_locked_mods(void);
void set_oneshot_mods(uint8_t mods);
void clear_oneshot_mods(void);
