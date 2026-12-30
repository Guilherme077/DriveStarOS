#include <assert.h>
#include <math.h>
#include <stdint.h>

#include "obd_parser.h"

int main(void)
{
    uint8_t bytes[4];
    telemetry_signal_id_t signal;
    float value;

    assert(obd_parse_pid("010C\r41 0C 1A F8\r>", 0x0c, bytes, 2) == OBD_REPLY_DATA);
    assert(obd_decode_signal(0x0c, bytes, &signal, &value));
    assert(signal == TEL_SIGNAL_RPM && fabsf(value - 1726.0f) < 0.01f);

    assert(obd_parse_pid("410D64>", 0x0d, bytes, 1) == OBD_REPLY_DATA);
    assert(obd_decode_signal(0x0d, bytes, &signal, &value));
    assert(signal == TEL_SIGNAL_OBD_SPEED && value == 100.0f);

    assert(obd_parse_pid("410550>", 0x05, bytes, 1) == OBD_REPLY_DATA);
    assert(obd_decode_signal(0x05, bytes, &signal, &value));
    assert(signal == TEL_SIGNAL_COOLANT_TEMPERATURE && value == 40.0f);

    assert(obd_parse_pid("414650>", 0x46, bytes, 1) == OBD_REPLY_DATA);
    assert(obd_decode_signal(0x46, bytes, &signal, &value));
    assert(signal == TEL_SIGNAL_AMBIENT_TEMPERATURE && value == 40.0f);

    assert(obd_parse_pid("NO DATA\r>", 0x0c, bytes, 2) == OBD_REPLY_NO_DATA);
    assert(obd_parse_pid("UNABLE TO CONNECT\r>", 0x0c, bytes, 2) == OBD_REPLY_BUS_ERROR);
    assert(obd_parse_pid("410D64>", 0x0c, bytes, 2) == OBD_REPLY_INVALID);

    assert(obd_parse_pid("4100 00 18 00 00>", 0x00, bytes, 4) == OBD_REPLY_DATA);
    uint32_t map = ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
                   ((uint32_t)bytes[2] << 8) | bytes[3];
    assert(obd_pid_supported(map, 0x00, 0x0c));
    assert(obd_pid_supported(map, 0x00, 0x0d));
    assert(!obd_pid_supported(map, 0x00, 0x05));
    return 0;
}
