#ifndef METROLIST_WAV_H
#define METROLIST_WAV_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t rate;
    uint32_t bytes;
    unsigned channels;
    size_t offset;
} WavInfo;

/* 1: ready, 0: need more header bytes, -1: invalid or unsupported. */
int wav_header(const unsigned char *data, size_t size, WavInfo *info);

#endif
