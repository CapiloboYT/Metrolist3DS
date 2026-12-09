#include "../source/wav.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    unsigned char wav[] = {
        'R','I','F','F', 50,0,0,0, 'W','A','V','E',
        'J','U','N','K', 1,0,0,0, 0,0,
        'f','m','t',' ', 16,0,0,0, 1,0,2,0,
        0x44,0xac,0,0, 0x10,0xb1,2,0, 4,0,16,0,
        'd','a','t','a', 4,0,0,0, 0,0,0,0
    };
    WavInfo info = {0};
    for (size_t size = 0; size < sizeof(wav) - 4; ++size)
        assert(wav_header(wav, size, &info) == 0);
    assert(wav_header(wav, sizeof(wav) - 4, &info) == 1);
    assert(info.rate == 44100 && info.channels == 2);
    assert(info.bytes == 4 && info.offset == sizeof(wav) - 4);
    wav[50] = 3;
    assert(wav_header(wav, sizeof(wav), &info) == -1);
    wav[50] = 4;
    wav[44] = 8;
    assert(wav_header(wav, sizeof(wav), &info) == -1);
    wav[44] = 16;
    wav[4] = 49;
    assert(wav_header(wav, sizeof(wav), &info) == -1);
    wav[0] = 'X';
    assert(wav_header(wav, sizeof(wav), &info) == -1);
    puts("WAV: cabecera fragmentada, chunk impar y entradas invalidas comprobados");
}
