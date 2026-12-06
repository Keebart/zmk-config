#pragma once
#define KSE_DYN_EVENTS 128
struct kse_edge {unsigned pos;uint16_t code;bool used,release;};
struct kse_dyn_event {uint16_t code;uint8_t down;};
struct kse_dyn_held {uint16_t source,output;bool character,used;};
struct kse_runtime {
    struct ksl_stroke unicode[20];
    uint8_t unicode_count,unicode_at,unicode_mode[6],unicode_restore_locks;
    int64_t unicode_due,leader_due,leader_feedback_start,leader_feedback_due,last_text;
    uint16_t leader_keys[5],locked[16];
    uint8_t leader_count,leader_result,leader_result_index,program_steps;
    uint8_t shifts[2];
    uint16_t program_at,text_remaining,program_held;
    int64_t program_due;
    struct kse_edge edges[32];
    char text[32];uint8_t text_len;
    bool program_active,program_character;
    unsigned keyboard_lock_position;
    bool lock_key_down;
    bool emitting,leader,arm_lock,keyboard_lock,sentence,capitalize,terminal,both_shifts;
    bool swap,swap_once,swap_temporary,swap_previous,dim_soon;
    uint8_t dyn_recording,dyn_playing,dyn_play_at,dyn_rec_held_count;
    int64_t dyn_due,dyn_rec_start;
    uint16_t dyn_rec_held[16];
    struct kse_dyn_held dyn_held[16];
    // Retained across routine cancel/reload without stack copies; cleared on boot/reset.
    struct kse_dyn_event dyn_events[2][KSE_DYN_EVENTS];
    uint8_t dyn_len[2];
};
