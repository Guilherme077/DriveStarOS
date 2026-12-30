#include "obd_parser.h"

#include <ctype.h>
#include <stddef.h>
#include <string.h>

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = (char)toupper((unsigned char)c);
    return c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static unsigned extract_hex_bytes(const char *line, uint8_t *out, unsigned capacity)
{
    unsigned count = 0;
    while (*line && count < capacity) {
        while (*line && hex_digit(*line) < 0) ++line;
        if (!line[0] || !line[1]) break;
        int high = hex_digit(line[0]);
        int low = hex_digit(line[1]);
        if (high < 0 || low < 0) {
            while (*line && *line != '\r' && *line != '\n') ++line;
            continue;
        }
        out[count++] = (uint8_t)((high << 4) | low);
        line += 2;
    }
    return count;
}

obd_reply_t obd_parse_pid(const char *response, uint8_t pid, uint8_t *bytes, unsigned expected_bytes)
{
    if (!response || !bytes || expected_bytes == 0 || expected_bytes > 4) return OBD_REPLY_INVALID;
    if (strstr(response, "NO DATA") || strstr(response, "no data")) return OBD_REPLY_NO_DATA;
    if (strstr(response, "UNABLE TO CONNECT") || strstr(response, "BUS ERROR") ||
        strstr(response, "CAN ERROR") || strstr(response, "STOPPED")) return OBD_REPLY_BUS_ERROR;

    const char *line = response;
    while (*line) {
        const char *end = line;
        while (*end && *end != '\r' && *end != '\n' && *end != '>') ++end;
        char copy[96];
        size_t length = (size_t)(end - line);
        if (length > 0 && length < sizeof(copy)) {
            memcpy(copy, line, length);
            copy[length] = '\0';
            uint8_t values[12];
            unsigned count = extract_hex_bytes(copy, values, sizeof(values));
            for (unsigned i = 0; i + expected_bytes + 1 < count; ++i) {
                if (values[i] == 0x41 && values[i + 1] == pid) {
                    memcpy(bytes, &values[i + 2], expected_bytes);
                    return OBD_REPLY_DATA;
                }
            }
        }
        line = *end == '\0' ? end : end + 1;
    }
    return OBD_REPLY_INVALID;
}

bool obd_decode_signal(uint8_t pid, const uint8_t *bytes, telemetry_signal_id_t *signal, float *value)
{
    if (!bytes || !signal || !value) return false;
    switch (pid) {
    case 0x05:
        *signal = TEL_SIGNAL_COOLANT_TEMPERATURE;
        *value = (float)bytes[0] - 40.0f;
        return true;
    case 0x0c:
        *signal = TEL_SIGNAL_RPM;
        *value = (float)(((unsigned)bytes[0] << 8) | bytes[1]) / 4.0f;
        return true;
    case 0x0d:
        *signal = TEL_SIGNAL_OBD_SPEED;
        *value = (float)bytes[0];
        return true;
    case 0x46:
        *signal = TEL_SIGNAL_AMBIENT_TEMPERATURE;
        *value = (float)bytes[0] - 40.0f;
        return true;
    default:
        return false;
    }
}

bool obd_pid_supported(uint32_t bitmap, uint8_t base_pid, uint8_t pid)
{
    unsigned offset = (unsigned)pid - base_pid;
    return offset >= 1 && offset <= 32 && (bitmap & (1UL << (32 - offset))) != 0;
}
