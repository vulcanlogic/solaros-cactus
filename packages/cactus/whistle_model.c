#include "cactus_port.h"
#include "nd_whistle.h"
#include <math.h>
#include <string.h>

#define WHISTLE_RATE 16000U
#define WHISTLE_MAX_SAMPLES (8U * WHISTLE_RATE)

typedef struct {
    nd_whistle engine;
    cactus_scope_t persistent;
    void *source;
    size_t bytes;
} whistle_model_t;

typedef struct {
    size_t file_bytes, prefix_bytes;
    const char *prefix_sha256;
    size_t config, perm1, perm2, tokenizer;
} whistle_layout_t;

/* The geometry and all positional directory records are validated against
 * pinned exports before the upstream model code can index any tensor.
 * Fixed control tensors and the tokenizer are checked independently of weights. */
static const whistle_layout_t layouts[] = {
    {16919407, 30272, "b3083dbaa3fb9733ba2717109ccdf68cf284e34d321edcfe2901f63e30d68516",
        9768896, 4463552, 4465600, 16810176},
    {14515887, 23760, "fb1a5e8ded8949665280b62239ea2471e132979ff1bf6ca228a8784a1d71ca92",
        8628224, 3322880, 3324928, 14406656},
};
static bool hash_matches(const uint8_t *data, size_t bytes, const char *expected)
{
    const solar_os_native_crypto_api_v1_t *crypto = cactus_crypto();
    uint8_t digest[32];
    return crypto->hash_once(data, bytes, digest) == SOLAR_OS_NATIVE_OK &&
        crypto->hash_matches_hex(digest, expected);
}

bool cactus_whistle_matches(const uint8_t *data, size_t bytes)
{
    for (size_t i = 0; i < sizeof(layouts) / sizeof(layouts[0]); ++i) {
        const whistle_layout_t *p = &layouts[i];
        if (bytes != p->file_bytes || !hash_matches(data, p->prefix_bytes, p->prefix_sha256)) continue;
        return hash_matches(data + p->config, 52, "02017264531f6c8312f5cf9439148c25a59130810de752aa2bcee8b6916e8193") &&
            hash_matches(data + p->perm1, 2048, "b075b0817b651b2890601816fb1bd99609b815abdeeb4263f32c0456d082eabd") &&
            hash_matches(data + p->perm2, 2048, "c4b5af55b06cf07dee8b8acbfd7eef2e749ffa5dc4e27f12864435a7533b2ed9") &&
            hash_matches(data + p->tokenizer, 109231, "3e606cf88ea3a3446c615459ae3dbc1ba241e32f6bd72f85796dfaabcbc58bf0");
    }
    return false;
}
typedef struct { whistle_model_t *model; uint8_t *data; } open_args_t;
static int open_engine(void *argument)
{
    open_args_t *args = argument;
    return nd_whistle_open(&args->model->engine, args->data, args->model->bytes) ?
        SOLAR_OS_NATIVE_ERROR_NOT_SUPPORTED : SOLAR_OS_NATIVE_OK;
}
int cactus_whistle_open(void *allocation, uint8_t *data, size_t bytes,
    solar_os_inference_cancel_fn cancel, void *user, void **out, solar_os_model_provider_info_v1_t *info)
{
    const solar_os_native_memory_api_v1_t *memory = cactus_memory();
    whistle_model_t *model = memory->alloc(sizeof(*model));
    if (!model) { memory->free(allocation); return SOLAR_OS_NATIVE_ERROR_NO_MEMORY; }
    memset(model, 0, sizeof(*model));
    model->source = allocation;
    model->bytes = bytes;
    open_args_t args = {.model = model, .data = data};
    int error = cactus_operation(&model->persistent, cancel, user, open_engine, &args);
    if (error) {
        cactus_scope_clear(&model->persistent);
        memory->free(allocation);
        memory->free(model);
        return error;
    }
    *info = (solar_os_model_provider_info_v1_t){.provider = "cactus", .version = "1.0.0",
        .family = "whistle", .capabilities = SOLAR_OS_MODEL_CAP_TRANSCRIPTION,
        .audio_sample_rate = WHISTLE_RATE, .max_audio_samples = WHISTLE_MAX_SAMPLES,
        .internal_bytes = model->persistent.internal_bytes,
        .external_bytes = bytes + sizeof(*model) + model->persistent.external_bytes};
    *out = model;
    return SOLAR_OS_NATIVE_OK;
}
int cactus_whistle_close(void *instance)
{
    whistle_model_t *model = instance;
    const solar_os_native_memory_api_v1_t *memory = cactus_memory();
    cactus_scope_clear(&model->persistent);
    memory->free(model->source);
    memory->free(model);
    return SOLAR_OS_NATIVE_OK;
}
static const char *const languages[] = {"en", "de", "fr", "es", "it", "nl", "pl"};
typedef struct {
    whistle_model_t *model;
    const solar_os_model_transcription_v1_t *request;
    solar_os_model_transcript_v1_t *result;
    int language;
} transcription_args_t;
static int decode(void *argument)
{
    transcription_args_t *args = argument;
    nd_whistle *w = &args->model->engine;
    const solar_os_model_transcription_v1_t *request = args->request;
    solar_os_model_transcript_v1_t *result = args->result;
    uint64_t start = cactus_now_us();
    uint32_t count = request->count;
    float *samples = cactus_alloc(count * sizeof(float));
    float peak = 0;
    for (size_t i = 0; i < count; ++i) {
        samples[i] = request->samples[i] / 32768.0f;
        if (fabsf(samples[i]) > peak) peak = fabsf(samples[i]);
    }
    if (peak < 1.0e-4f) return SOLAR_OS_NATIVE_OK;
    uint32_t frames = nd_whistle_frames(w, count);
    float *encoded = cactus_alloc((size_t)frames * w->d * sizeof(float));
    if (nd_whistle_encode(w, samples, count, encoded)) return SOLAR_OS_NATIVE_ERROR_FAILED;
    cactus_free(samples);
    cactus_checkpoint();
    uint32_t tokens[320];
    int decoded = nd_whistle_decode(w, encoded, frames, args->language, tokens, 320);
    cactus_free(encoded);
    if (decoded < 0 || w->lang < 0 || w->lang >= ND_WH_LANGS) return SOLAR_OS_NATIVE_ERROR_FAILED;
    nd_whistle_detok(w, tokens, decoded, result->text, sizeof(result->text));
    memcpy(result->language, languages[w->lang], 3);
    result->token_count = decoded;
    result->inference_us = cactus_now_us() - start;
    return SOLAR_OS_NATIVE_OK;
}
int cactus_whistle_transcribe(void *instance, const solar_os_model_transcription_v1_t *request,
    solar_os_inference_cancel_fn cancel, void *user, solar_os_model_transcript_v1_t *result)
{
    if (!request || !request->samples || !result || request->sample_rate != WHISTLE_RATE ||
        request->count < 160 || request->count > WHISTLE_MAX_SAMPLES)
        return SOLAR_OS_NATIVE_ERROR_INVALID_ARGUMENT;
    int language = -1;
    if (request->language && request->language[0]) {
        for (int i = 0; i < ND_WH_LANGS; ++i)
            if (!strcmp(request->language, languages[i])) { language = i; break; }
        if (language < 0 && strcmp(request->language, "auto")) return SOLAR_OS_NATIVE_ERROR_NOT_SUPPORTED;
    }
    memset(result, 0, sizeof(*result));
    cactus_scope_t scope = {0};
    transcription_args_t args = {.model = instance, .request = request, .result = result, .language = language};
    int error = cactus_operation(&scope, cancel, user, decode, &args);
    cactus_scope_clear(&scope);
    return error;
}
