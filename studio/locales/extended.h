#ifndef KEEBART_STUDIO_EXTENDED_H
#define KEEBART_STUDIO_EXTENDED_H
#include <stdbool.h>
#include <stdint.h>
#define KSE_UNICODE 0xc100
#define KSE_UNICODE_COUNT 128
#define KSE_DYN_REC1 0x7c53
#define KSE_DYN_REC2 0x7c54
#define KSE_DYN_STOP 0x7c55
#define KSE_DYN_PLAY1 0x7c56
#define KSE_DYN_PLAY2 0x7c57
#define KSE_INDICATOR_MACRO_RECORDING 0x0020u
#define KSE_INDICATOR_MACRO_PLAYING 0x0040u
#define KSE_INDICATOR_CAPS_WORD 0x0080u
#define KSE_INDICATOR_OSM_ANY 0x0100u
#define KSE_INDICATOR_OSM_SHIFT 0x0200u
#define KSE_INDICATOR_OSM_CTRL 0x0400u
#define KSE_INDICATOR_OSM_ALT 0x0800u
#define KSE_INDICATOR_OSM_GUI 0x1000u
#define KSE_INDICATOR_LEADER_ACTIVE 0x2000u
#define KSE_INDICATOR_LEADER_SUCCESS 0x4000u
#define KSE_INDICATOR_LEADER_FAIL 0x8000u
#define KSE_INDICATOR_KEYBOARD_LOCK 0x00010000u
#define KSE_INDICATOR_USB_OUTPUT 0x00020000u
#define KSE_INDICATOR_BLUETOOTH_OUTPUT 0x00040000u
#define KSE_RULE_CAPS_WORD 128u
#define KSE_RULE_OSM_ANY 129u
#define KSE_RULE_OSM_SHIFT 130u
#define KSE_RULE_OSM_CTRL 131u
#define KSE_RULE_OSM_ALT 132u
#define KSE_RULE_OSM_GUI 133u
#define KSE_RULE_LEADER_STATUS 134u
#define KSE_RULE_LEADER_ACTIVE 135u
#define KSE_RULE_LEADER_SUCCESS 136u
#define KSE_RULE_LEADER_FAIL 137u
#define KSE_RULE_KEYBOARD_LOCK 138u
#define KSE_RULE_USB_OUTPUT 139u
#define KSE_RULE_BLUETOOTH_OUTPUT 140u
#define KSE_DYN_BLINK_MS 400
#define KSE_LEADER_FEEDBACK_MS 550
#define KSE_LEADER_BLINK_MS 110
#define KSE_LEADER_RESULT_NONE 0u
#define KSE_LEADER_RESULT_MATCHED 1u
#define KSE_LEADER_RESULT_FAILED 2u
#define KSE_LEADER_RESULT_CANCELLED 3u
#define KSE_MACRO_DELAY_DEFAULT 10u
#define KSE_MACRO_DELAY_MAX 500u
#define KSE_LEADER 0x7c58
#define KSE_KEY_LOCK 0x7c59
#define KSE_SENTENCE 0x7f80
#define KSE_KEYBOARD_LOCK 0x7f81
#define KSE_LUMINO 0x7f82
#define KSE_JIGGLER 0x7f83
#define KSE_OVERLAY_TOGGLE 0x7f84
#define KSE_SWAP 0x56f0
static inline bool kse_code(uint16_t c){return (c>=0x7011&&c<=0x7013)||(c>=0x7f90&&c<=0x7f93)||(c>=KSE_UNICODE&&c<KSE_UNICODE+KSE_UNICODE_COUNT)||(c>=KSE_DYN_REC1&&c<=KSE_DYN_PLAY2)||c==KSE_LEADER||c==KSE_KEY_LOCK||(c>=KSE_SENTENCE&&c<=KSE_OVERLAY_TOGGLE)||c==KSE_SWAP||(c>=0x56f2&&c<=0x56f6);}
static inline bool kse_indicator_rule_valid(uint8_t rule) {
    if (rule <= KSE_RULE_CAPS_WORD) return (rule & (rule - 1u)) == 0;
    return rule <= KSE_RULE_BLUETOOTH_OUTPUT;
}
static inline uint32_t kse_indicator_rule_bit(uint8_t rule) {
    if (!kse_indicator_rule_valid(rule)) return 0;
    if (rule <= KSE_RULE_CAPS_WORD) return rule;
    if (rule <= KSE_RULE_OSM_GUI) return 1u << (8u + rule - KSE_RULE_OSM_ANY);
    if (rule == KSE_RULE_LEADER_STATUS)
        return KSE_INDICATOR_LEADER_ACTIVE | KSE_INDICATOR_LEADER_SUCCESS | KSE_INDICATOR_LEADER_FAIL;
    if (rule <= KSE_RULE_LEADER_FAIL) return 1u << (13u + rule - KSE_RULE_LEADER_ACTIVE);
    if (rule == KSE_RULE_KEYBOARD_LOCK) return KSE_INDICATOR_KEYBOARD_LOCK;
    if (rule == KSE_RULE_USB_OUTPUT) return KSE_INDICATOR_USB_OUTPUT;
    return KSE_INDICATOR_BLUETOOTH_OUTPUT;
}
// The selected route must also have a host. Never signal an idle cable or a paired but absent host.
static inline uint32_t kse_output_indicator(bool usb, bool ready) {
    if (!ready) return 0;
    return usb ? KSE_INDICATOR_USB_OUTPUT : KSE_INDICATOR_BLUETOOTH_OUTPUT;
}
static inline uint32_t kse_status_indicators(bool caps_word,uint8_t osm_mods){uint32_t mask=caps_word?KSE_INDICATOR_CAPS_WORD:0u;if(osm_mods){mask|=KSE_INDICATOR_OSM_ANY;if(osm_mods&0x22u)mask|=KSE_INDICATOR_OSM_SHIFT;if(osm_mods&0x11u)mask|=KSE_INDICATOR_OSM_CTRL;if(osm_mods&0x44u)mask|=KSE_INDICATOR_OSM_ALT;if(osm_mods&0x88u)mask|=KSE_INDICATOR_OSM_GUI;}return mask;}
unsigned kse_size(const uint8_t *);
const uint8_t *kse_options(const uint8_t *);
bool kse_valid(const uint8_t *);
unsigned kse_swap_position(const uint8_t *,unsigned);
uint8_t kse_brightness(const uint8_t *,uint32_t,bool);
uint16_t kse_macro_delay(const uint8_t *);

uint16_t kse_leader_tap(const uint8_t *,uint16_t);

unsigned kse_program(const uint8_t *,unsigned);
uint32_t kse_utf8(const uint8_t *,unsigned,unsigned *);
#endif
