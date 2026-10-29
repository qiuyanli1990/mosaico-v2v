#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "usb_descriptors.c"

static tusb_speed_t speed;
tusb_speed_t tud_speed_get(void) { return speed; }

static unsigned le16(const uint8_t *bytes) { return bytes[0] | ((unsigned)bytes[1] << 8); }

static void assert_string(unsigned index, const char *expected)
{
    const uint16_t *descriptor = tud_descriptor_string_cb(index, 0x0409);
    assert(descriptor && (descriptor[0] >> 8) == TUSB_DESC_STRING);
    size_t length = ((descriptor[0] & 255) - 2) / 2;
    assert(length == strlen(expected));
    for (size_t i = 0; i < length; ++i) assert(descriptor[i + 1] == (unsigned char)expected[i]);
}

static void check_configuration(const uint8_t *actual, const uint8_t *original, uint8_t type)
{
    assert(actual[1] == type && le16(actual + 2) == CONFIG_TOTAL_LEN && actual[4] == 5);
    unsigned named_entities = 0, speaker_interfaces = 0, mic_interfaces = 0, endpoints = 0;
    bool control = false;
    size_t offset = 0;
    while (offset < CONFIG_TOTAL_LEN) {
        const uint8_t *descriptor = actual + offset;
        unsigned length = descriptor[0];
        assert(length >= 2 && offset + length <= CONFIG_TOTAL_LEN);
        int name_offset = -1;
        if (descriptor[1] == TUSB_DESC_INTERFACE) {
            control = descriptor[2] == ITF_NUM_AUDIO_CONTROL;
            if (descriptor[2] == ITF_NUM_AUDIO_STREAMING_SPK) {
                assert_string(descriptor[8], "mosaico");
                ++speaker_interfaces;
            }
            if (descriptor[2] == ITF_NUM_AUDIO_STREAMING_MIC) {
                assert_string(descriptor[8], "mosaico");
                ++mic_interfaces;
            }
        } else if (control && descriptor[1] == TUSB_DESC_CS_INTERFACE &&
                   (descriptor[2] == AUDIO_CS_AC_INTERFACE_INPUT_TERMINAL ||
                    descriptor[2] == AUDIO_CS_AC_INTERFACE_OUTPUT_TERMINAL ||
                    descriptor[2] == AUDIO_CS_AC_INTERFACE_FEATURE_UNIT)) {
            unsigned entity = descriptor[3];
            bool speaker = entity == 1 || entity == 2 || entity == 3;
            assert(speaker || entity == 0x11 || entity == 0x12 || entity == 0x13);
            assert_string(descriptor[length - 1], "mosaico");
            name_offset = (int)length - 1;
            ++named_entities;
        } else if (descriptor[1] == TUSB_DESC_ENDPOINT) {
            switch (descriptor[2]) {
            case 0x01: endpoints |= 1; break;
            case 0x81: endpoints |= 2; break;
            case 0x82: endpoints |= 4; break;
            case 0x83: case 0x04: case 0x84: break;
            default: assert(false);
            }
        }
        /* All bytes other than the configuration type and entity names retain the audio topology. */
        for (unsigned i = 0; i < length; ++i) {
            if ((offset == 0 && i == 1) || (int)i == name_offset) continue;
            assert(descriptor[i] == original[offset + i]);
        }
        offset += length;
    }
    assert(offset == CONFIG_TOTAL_LEN && named_entities == 6);
    assert(speaker_interfaces == 2 && mic_interfaces == 2 && endpoints == 7);
}

int main(void)
{
    const tusb_desc_device_t *device = (const tusb_desc_device_t *)tud_descriptor_device_cb();
    assert(device->idVendor == 0x303A && device->idProduct == 0x4012 && device->bcdDevice == 0x0102);
    assert_string(device->iProduct, "mosaico");
    assert_string(device->iManufacturer, "mosaico");
    assert_string(4, "mosaico");
    assert(!tud_descriptor_string_cb(255, 0));
    for (unsigned repeat = 0; repeat < 3; ++repeat) {
        speed = TUSB_SPEED_HIGH;
        const uint8_t *configuration = tud_descriptor_configuration_cb(0);
        check_configuration(configuration, high_speed_configuration, TUSB_DESC_CONFIGURATION);
        check_configuration(tud_descriptor_other_speed_configuration_cb(0), full_speed_configuration,
                            TUSB_DESC_OTHER_SPEED_CONFIG);
        check_configuration(configuration, high_speed_configuration, TUSB_DESC_CONFIGURATION);
        speed = TUSB_SPEED_FULL;
        check_configuration(tud_descriptor_configuration_cb(0), full_speed_configuration, TUSB_DESC_CONFIGURATION);
        check_configuration(tud_descriptor_other_speed_configuration_cb(0), high_speed_configuration,
                            TUSB_DESC_OTHER_SPEED_CONFIG);
    }
    puts("PASS: actual USB descriptor callbacks: speaker/mic terminal and interface names at both speeds, unchanged audio/CDC topology");
    return 0;
}
