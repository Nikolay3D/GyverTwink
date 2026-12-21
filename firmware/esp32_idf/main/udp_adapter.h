#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef void (*udp_frame_present_fn)(bool override_brightness, uint8_t brightness);
typedef void (*udp_settings_save_fn)(void);

void udp_adapter_start(udp_frame_present_fn present_frame,
                       udp_settings_save_fn save_settings);
