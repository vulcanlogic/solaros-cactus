#include "nd_whistle.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
        ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static size_t file_size(FILE *file)
{
    assert(!fseek(file, 0, SEEK_END));
    long size = ftell(file);
    assert(size > 0);
    rewind(file);
    return (size_t)size;
}

static void read_at(void *context, size_t offset, void *data, size_t bytes)
{
    FILE *file = context;
    assert(!fseek(file, (long)offset, SEEK_SET));
    assert(fread(data, 1, bytes, file) == bytes);
}

static float *read_wav(const char *path, uint32_t *count)
{
    FILE *file = fopen(path, "rb");
    assert(file);
    size_t bytes = file_size(file);
    uint8_t *wav = malloc(bytes);
    assert(wav && fread(wav, 1, bytes, file) == bytes);
    fclose(file);
    assert(bytes >= 12 && !memcmp(wav, "RIFF", 4) && !memcmp(wav + 8, "WAVE", 4));
    size_t pos = 12;
    while (pos + 8 <= bytes && memcmp(wav + pos, "data", 4)) {
        size_t length = u32(wav + pos + 4);
        assert(length <= bytes - pos - 8);
        pos += 8 + length + (length & 1);
    }
    assert(pos + 8 <= bytes);
    size_t length = u32(wav + pos + 4);
    assert(length <= bytes - pos - 8 && length % 2 == 0);
    *count = (uint32_t)(length / 2);
    float *pcm = malloc(*count * sizeof(*pcm));
    assert(pcm);
    for (uint32_t i = 0; i < *count; ++i) {
        const uint8_t *sample = wav + pos + 8 + 2 * i;
        int16_t value = (int16_t)(sample[0] | (sample[1] << 8));
        pcm[i] = value / 32768.0f;
    }
    free(wav);
    return pcm;
}

static int decode(nd_whistle *model, const float *pcm, uint32_t count, uint32_t tokens[320])
{
    uint32_t frames = nd_whistle_frames(model, count);
    float *encoded = malloc((size_t)frames * model->d * sizeof(*encoded));
    assert(encoded);
    assert(!nd_whistle_encode(model, pcm, count, encoded));
    int n = nd_whistle_decode(model, encoded, frames, 0, tokens, 320);
    free(encoded);
    assert(n > 0 && n <= 320);
    return n;
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    FILE *file = fopen(argv[1], "rb");
    assert(file);
    size_t bytes = file_size(file);
    uint8_t *blob = malloc(bytes);
    assert(blob && fread(blob, 1, bytes, file) == bytes);
    assert(bytes >= 196 && u32(blob) == ND_CACT_TAG4);
    size_t prefix_bytes = 196 + u32(blob + 8) * 4 + u32(blob + 4) * ND_CACT_REC_SIZE;
    assert(prefix_bytes <= bytes);
    uint8_t *prefix = malloc(prefix_bytes);
    assert(prefix);
    memcpy(prefix, blob, prefix_bytes);
    uint32_t count, expected[320], actual[320];
    float *pcm = read_wav(argv[2], &count);
    nd_whistle *model = malloc(sizeof(*model));
    assert(model && !nd_whistle_open(model, blob, bytes));
    int n = decode(model, pcm, count, expected);
    nd_whistle_close(model);
    free(blob);

    assert(!nd_whistle_open_source(model, prefix, prefix_bytes, bytes, read_at, file));
    for (int i = 0; i < 2; ++i) {
        assert(decode(model, pcm, count, actual) == n);
        assert(!memcmp(expected, actual, (size_t)n * sizeof(*actual)));
    }
    nd_whistle_close(model);
    free(model);
    free(prefix);
    free(pcm);
    fclose(file);
    puts("Whistle file-backed and resident token sequences match");
    return 0;
}
