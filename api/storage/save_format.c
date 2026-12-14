// A save, in order (little-endian):
//   magic, layout, save number                        4 bytes each
//   settings                                          a float each
//   tuner reference                                   4 bytes
//   loop volume, preset in use                        1 byte each, then 2 zeros
//   each preset: name, pedal count, then 4 pedals     each: type, on, 6 floats
//   checksum of everything before it                  4 bytes
//   zeros up to SAVE_FILE_BYTES
//
// "layout" is a checksum of the names of every effect, parameter and setting.
// A save stores positions in those lists, so if a later firmware adds, removes
// or reorders any, an old save no longer matches and is ignored, not misread.
#include "save_format.h"

#include <math.h>
#include <string.h>

#define MAGIC       0x50415349U     // "ISAP"
#define SLOT_BYTES   (2U + 4U * PB_MAX_PARAMS)
#define PRESET_BYTES (PB_NAME_LENGTH + 1U + PB_MAX_PEDALS * SLOT_BYTES)
#define GLOBAL_EQ_SAVE_BYTES (4U + 4U * GLOBAL_EQ_BANDS)
#define SAVE_BYTES   (12U + 4U * SETTING_COUNT + 8U + GLOBAL_EQ_SAVE_BYTES + PB_PRESET_COUNT * PRESET_BYTES + 4U)
_Static_assert(SAVE_BYTES <= SAVE_FILE_BYTES, "a save must fit in its file");
_Static_assert(sizeof(float) == 4, "floats are stored as 4 bytes");


// --- checksum (CRC-32, as in zip files) ---

static uint32_t crc32(uint32_t crc, const void *data, size_t size)
{
    const uint8_t *bytes = data;
    crc = ~crc;
    for (size_t index = 0; index < size; index++) {
        crc ^= bytes[index];
        for (int bit = 0; bit < 8; bit++) { crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U))); }
    }
    return ~crc;
}

static uint32_t crc32_of_text(uint32_t crc, const char *text) { return crc32(crc, text, strlen(text) + 1); }

static uint32_t layout(void)
{
    uint32_t crc = 0;
    for (int type = 0; type < FX_TYPE_COUNT; type++) {
        const fx_info_t *info = &FX_LIBRARY[type];
        crc = crc32_of_text(crc, info->tile);
        for (int index = 0; index < info->param_count; index++) {
            const fx_param_t *param = &info->params[index];
            crc = crc32_of_text(crc, param->label);
            for (int option = 0; option < param->option_count; option++) { crc = crc32_of_text(crc, param->options[option]); }
        }
    }
    for (int setting = 0; setting < SETTING_COUNT; setting++) {
        const setting_info_t *info = &SETTINGS[setting];
        crc = crc32_of_text(crc, info->label);
        for (int option = 0; option < info->option_count; option++) { crc = crc32_of_text(crc, info->options[option]); }
    }
    crc = crc32_of_text(crc, "GLOBAL_EQ_4BAND_NF_P9B_V1");
    return crc;
}


// --- writing ---

static uint8_t *put_bytes(uint8_t *at, const void *data, size_t size) { memcpy(at, data, size); return at + size; }
static uint8_t *put_u8(uint8_t *at, uint8_t value) { *at = value; return at + 1; }
static uint8_t *put_u32(uint8_t *at, uint32_t value)
{
    for (int shift = 0; shift < 32; shift += 8) { *at++ = (uint8_t)(value >> shift); }
    return at;
}
static uint8_t *put_float(uint8_t *at, float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    return put_u32(at, bits);
}

static uint8_t *put_preset(uint8_t *at, const preset_t *preset)
{
    at = put_bytes(at, preset->name, PB_NAME_LENGTH);
    at = put_u8(at, preset->count);
    for (int index = 0; index < PB_MAX_PEDALS; index++) {
        const bool is_used = index < preset->count;     // leftovers past the end aren't saved
        const slot_t *slot = &preset->slots[index];
        at = put_u8(at, is_used ? (uint8_t)slot->type : 0U);
        at = put_u8(at, is_used && slot->on);
        for (int value = 0; value < PB_MAX_PARAMS; value++) { at = put_float(at, is_used ? slot->values[value] : 0.0f); }
    }
    return at;
}

void save_encode(const pb_saved_t *saved, uint32_t save_number, uint8_t bytes[SAVE_FILE_BYTES])
{
    memset(bytes, 0, SAVE_FILE_BYTES);
    uint8_t *at = bytes;
    at = put_u32(at, MAGIC);
    at = put_u32(at, layout());
    at = put_u32(at, save_number);
    for (int setting = 0; setting < SETTING_COUNT; setting++) { at = put_float(at, saved->settings[setting]); }
    at = put_u32(at, (uint32_t)saved->tuner_reference);
    at = put_u8(at, (uint8_t)saved->looper_volume_percent);
    at = put_u8(at, (uint8_t)saved->preset_index);
    at = put_u8(at, 0);
    at = put_u8(at, 0);
    at = put_u8(at, saved->global_eq_on ? 1U : 0U);
    at = put_u8(at, (uint8_t)saved->noise_filter);
    at = put_u8(at, 0);
    at = put_u8(at, 0);
    for (int band = 0; band < GLOBAL_EQ_BANDS; band++) { at = put_float(at, saved->global_eq_bands[band]); }
    for (int index = 0; index < PB_PRESET_COUNT; index++) { at = put_preset(at, &saved->presets[index]); }
    put_u32(at, crc32(0, bytes, (size_t)(at - bytes)));
}


// --- reading ---

static const uint8_t *get_u32(const uint8_t *at, uint32_t *value)
{
    *value = (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
    return at + 4;
}
static const uint8_t *get_float(const uint8_t *at, float *value)
{
    uint32_t bits;
    at = get_u32(at, &bits);
    memcpy(value, &bits, sizeof bits);
    return at;
}

static int clamp_int(int value, int low, int high) { return value < low ? low : value > high ? high : value; }

// Not a number -> the fallback. An option is a whole number: its index.
static float in_range(float value, float low, float high, bool is_option, float fallback)
{
    if (!isfinite(value)) { return fallback; }
    if (is_option) { value = roundf(value); }
    return value < low ? low : value > high ? high : value;
}

static void fix_slot(slot_t *slot)
{
    const fx_info_t *info = &FX_LIBRARY[slot->type];
    for (int index = 0; index < PB_MAX_PARAMS; index++) {
        if (index >= info->param_count) { slot->values[index] = 0.0f; continue; }
        const fx_param_t *param = &info->params[index];
        slot->values[index] = in_range(slot->values[index], param->minimum, param->maximum, param->options != NULL, param->default_value);
    }
}

static const uint8_t *get_preset(const uint8_t *at, preset_t *preset, bool *is_good)
{
    memset(preset, 0, sizeof(*preset));
    memcpy(preset->name, at, PB_NAME_LENGTH);
    preset->name[PB_NAME_LENGTH - 1] = '\0';
    at += PB_NAME_LENGTH;
    preset->count = *at++;
    if (preset->count > PB_MAX_PEDALS) { *is_good = false; preset->count = 0; }
    for (int index = 0; index < PB_MAX_PEDALS; index++) {
        slot_t *slot = &preset->slots[index];
        const uint8_t type = *at++;
        if (type >= FX_TYPE_COUNT) { *is_good = false; }
        slot->type = type < FX_TYPE_COUNT ? (int8_t)type : 0;
        slot->on = *at++ != 0;
        for (int value = 0; value < PB_MAX_PARAMS; value++) { at = get_float(at, &slot->values[value]); }
        if (index < preset->count) { fix_slot(slot); } else { memset(slot, 0, sizeof(*slot)); }
    }
    return at;
}

static bool is_whole_save(const uint8_t *bytes)
{
    uint32_t magic, saved_layout, checksum;
    get_u32(get_u32(bytes, &magic), &saved_layout);
    get_u32(bytes + SAVE_BYTES - 4U, &checksum);
    return magic == MAGIC && saved_layout == layout() && checksum == crc32(0, bytes, SAVE_BYTES - 4U);
}

bool save_decode(const uint8_t bytes[SAVE_FILE_BYTES], pb_saved_t *saved, uint32_t *save_number)
{
    if (!is_whole_save(bytes)) { return false; }

    bool is_good = true;
    uint32_t value;
    const uint8_t *at = get_u32(bytes + 8, save_number);
    for (int setting = 0; setting < SETTING_COUNT; setting++) {
        const setting_info_t *info = &SETTINGS[setting];
        const bool is_option = info->options != NULL;
        const float high = is_option ? (float)(info->option_count - 1) : info->maximum;
        const float low = is_option ? 0.0f : info->minimum;
        at = get_float(at, &saved->settings[setting]);
        saved->settings[setting] = in_range(saved->settings[setting], low, high, is_option, low > 0.0f ? low : 0.0f);
    }
    at = get_u32(at, &value);
    saved->tuner_reference = clamp_int((int)value, TUNER_REFERENCE_MIN, TUNER_REFERENCE_MAX);
    saved->looper_volume_percent = clamp_int(at[0], 0, 100);
    saved->preset_index = clamp_int(at[1], 0, PB_PRESET_COUNT - 1);
    at += 4;
    saved->global_eq_on = at[0] != 0U;
    saved->noise_filter = clamp_int(at[1], 0, NOISE_FILTER_MAX);
    at += 4;
    for (int band = 0; band < GLOBAL_EQ_BANDS; band++) {
        at = get_float(at, &saved->global_eq_bands[band]);
        saved->global_eq_bands[band] = in_range(saved->global_eq_bands[band], GLOBAL_EQ_MIN_DB, GLOBAL_EQ_MAX_DB, false, 0.0f);
    }
    for (int index = 0; index < PB_PRESET_COUNT; index++) { at = get_preset(at, &saved->presets[index], &is_good); }
    return is_good;
}
