#include "wav.h"
#include <string.h>

static uint32_t le(const unsigned char *data, unsigned bytes)
{
    uint32_t result = 0;
    for (unsigned i = 0; i < bytes; ++i)
        result |= (uint32_t)data[i] << (8 * i);
    return result;
}

int wav_header(const unsigned char *data, size_t size, WavInfo *info)
{
    if (size < 12)
        return 0;
    uint64_t end = (uint64_t)le(data + 4, 4) + 8;
    if (end < 12 || memcmp(data, "RIFF", 4) || memcmp(data + 8, "WAVE", 4))
        return -1;

    WavInfo wav = {0};
    for (size_t pos = 12; pos + 8 <= size;) {
        const unsigned char *chunk = data + pos;
        uint32_t length = le(chunk + 4, 4);
        uint64_t next = (uint64_t)pos + 8 + length + (length & 1);
        if (next > end)
            return -1;
        if (!memcmp(chunk, "data", 4)) {
            if (!wav.channels || !length || length % (2 * wav.channels))
                return -1;
            wav.bytes = length;
            wav.offset = pos + 8;
            *info = wav;
            return 1;
        }
        if (next > size)
            return 0;
        if (!memcmp(chunk, "fmt ", 4)) {
            if (wav.channels || length < 16 || le(chunk + 8, 2) != 1)
                return -1;
            wav.channels = le(chunk + 10, 2);
            wav.rate = le(chunk + 12, 4);
            if ((wav.channels != 1 && wav.channels != 2) ||
                wav.rate < 8000 || wav.rate > 48000 || le(chunk + 22, 2) != 16 ||
                le(chunk + 20, 2) != 2 * wav.channels ||
                le(chunk + 16, 4) != wav.rate * 2 * wav.channels)
                return -1;
        }
        pos = (size_t)next;
    }
    return 0;
}
