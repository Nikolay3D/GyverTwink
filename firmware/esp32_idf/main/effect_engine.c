#include "effect_engine.h"

#include <math.h>

#define PALETTE_COUNT 11

static uint8_t phase;
static uint8_t previous_effect = 255;
static uint8_t fade_frames;

static const effect_pixel_t palette_stops[PALETTE_COUNT][5] = {
    {{255, 0, 0}, {255, 255, 0}, {0, 255, 0}, {0, 0, 255}, {255, 0, 255}},
    {{255, 0, 0}, {255, 128, 0}, {255, 255, 0}, {0, 255, 80}, {0, 64, 255}},
    {{0, 0, 0}, {100, 0, 0}, {255, 35, 0}, {255, 160, 0}, {255, 255, 80}},
    {{0, 0, 80}, {110, 0, 110}, {255, 20, 70}, {255, 120, 0}, {255, 230, 100}},
    {{0, 0, 120}, {0, 90, 255}, {140, 0, 180}, {255, 20, 30}, {255, 120, 0}},
    {{70, 0, 25}, {180, 15, 15}, {255, 85, 15}, {255, 190, 60}, {255, 245, 180}},
    {{0, 20, 100}, {0, 120, 210}, {30, 210, 230}, {150, 235, 255}, {245, 255, 255}},
    {{25, 0, 70}, {100, 0, 150}, {230, 0, 90}, {255, 90, 10}, {255, 245, 20}},
    {{40, 0, 55}, {150, 0, 100}, {255, 20, 160}, {255, 130, 210}, {255, 230, 245}},
    {{0, 20, 55}, {0, 220, 220}, {25, 30, 150}, {180, 0, 220}, {255, 30, 150}},
    {{80, 0, 0}, {255, 0, 0}, {255, 90, 90}, {255, 255, 255}, {255, 0, 0}},
};

static effect_pixel_t mix(effect_pixel_t a, effect_pixel_t b, uint8_t amount) {
    effect_pixel_t out = {
        .r = (uint8_t)(((uint16_t)a.r * (255 - amount) + (uint16_t)b.r * amount) / 255),
        .g = (uint8_t)(((uint16_t)a.g * (255 - amount) + (uint16_t)b.g * amount) / 255),
        .b = (uint8_t)(((uint16_t)a.b * (255 - amount) + (uint16_t)b.b * amount) / 255),
    };
    return out;
}

static effect_pixel_t palette_color(uint8_t palette, uint8_t index) {
    if (palette == 0) {
        const uint8_t region = index / 43;
        const uint8_t offset = (index - region * 43) * 6;
        switch (region) {
            case 0: return (effect_pixel_t){255, offset, 0};
            case 1: return (effect_pixel_t){(uint8_t)(255 - offset), 255, 0};
            case 2: return (effect_pixel_t){0, 255, offset};
            case 3: return (effect_pixel_t){0, (uint8_t)(255 - offset), 255};
            case 4: return (effect_pixel_t){offset, 0, 255};
            default: return (effect_pixel_t){255, 0, (uint8_t)(255 - offset)};
        }
    }
    if (palette == 1) {
        const uint8_t band = index & 0x30;
        return palette_color(0, band == 0 ? 0 : (uint8_t)(band + 15));
    }
    const uint16_t scaled = (uint16_t)index * 4;
    const uint8_t stop = scaled >> 8;
    const uint8_t amount = scaled & 0xff;
    return mix(palette_stops[palette % PALETTE_COUNT][stop],
               palette_stops[palette % PALETTE_COUNT][stop + 1], amount);
}

static uint8_t noise_index(uint8_t x, uint8_t y, uint8_t time) {
    const float a = sinf((x + time) * 0.045f);
    const float b = sinf((y - time * 2) * 0.055f);
    const float c = sinf((x + y + time * 3) * 0.021f);
    float value = (a + b + c + 3.0f) * (255.0f / 6.0f);
    if (value < 0) value = 0;
    if (value > 255) value = 255;
    return (uint8_t)value;
}

void effect_engine_reset(void) {
    phase = 0;
    previous_effect = 255;
    fade_frames = 0;
}

void effect_engine_render(uint8_t effect, uint8_t scale, uint8_t speed,
                          const uint8_t coordinates[][2], effect_pixel_t *frame,
                          uint16_t led_count) {
    const uint8_t palette = effect % PALETTE_COUNT;
    if (previous_effect != effect) {
        previous_effect = effect;
        fade_frames = 25;
    }

    for (uint16_t i = 0; i < led_count; ++i) {
        uint8_t index;
        if (effect < PALETTE_COUNT) {
            index = (uint8_t)(phase + ((uint16_t)coordinates[i][0] * scale / 100) +
                              ((uint16_t)coordinates[i][1] * scale / 180));
        } else {
            index = noise_index((uint8_t)(coordinates[i][0] * scale / 10),
                                (uint8_t)(coordinates[i][1] * scale / 10), phase);
        }
        const effect_pixel_t next = palette_color(palette, index);
        frame[i] = fade_frames ? mix(frame[i], next, 40) : next;
    }
    if (fade_frames) --fade_frames;
    phase = (uint8_t)(phase + ((int)speed - 128) / 10);
}
