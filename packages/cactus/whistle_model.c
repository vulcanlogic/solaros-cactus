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
    solar_os_model_source_v1_t reader;
    size_t read_count, read_bytes;
    uint64_t read_us;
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
static const char config_hash[] = "02017264531f6c8312f5cf9439148c25a59130810de752aa2bcee8b6916e8193";
static const char perm1_hash[] = "b075b0817b651b2890601816fb1bd99609b815abdeeb4263f32c0456d082eabd";
static const char perm2_hash[] = "c4b5af55b06cf07dee8b8acbfd7eef2e749ffa5dc4e27f12864435a7533b2ed9";
static const char tokenizer_hash[] = "3e606cf88ea3a3446c615459ae3dbc1ba241e32f6bd72f85796dfaabcbc58bf0";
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
        return hash_matches(data + p->config, 52, config_hash) &&
            hash_matches(data + p->perm1, 2048, perm1_hash) &&
            hash_matches(data + p->perm2, 2048, perm2_hash) &&
            hash_matches(data + p->tokenizer, 109231, tokenizer_hash);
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

static void read_source(void *context, size_t offset, void *data, size_t bytes)
{
    const solar_os_model_source_v1_t *source = context;
    for (size_t done = 0; done < bytes;) {
        cactus_checkpoint();
        size_t chunk = bytes - done;
        if (chunk > 32768) chunk = 32768;
        int error = source->read_at(source->context, offset + done, (uint8_t *)data + done, chunk);
        if (error) cactus_abort_operation(error);
        done += chunk;
    }
}

static void read_tensor(void *context, size_t offset, void *data, size_t bytes)
{
    whistle_model_t *model = context;
    uint64_t start = cactus_now_us();
    read_source(&model->reader, offset, data, bytes);
    model->read_us += cactus_now_us() - start;
    ++model->read_count;
    model->read_bytes += bytes;
    /* Check the actual copies retained by the engine before it uses them. */
    for (size_t i = 0; i < sizeof(layouts) / sizeof(layouts[0]); ++i) {
        const whistle_layout_t *p = &layouts[i];
        if (p->file_bytes != model->bytes) continue;
        const char *expected = NULL;
        if (offset == p->config && bytes == 52) expected = config_hash;
        if (offset == p->perm1 && bytes == 2048) expected = perm1_hash;
        if (offset == p->perm2 && bytes == 2048) expected = perm2_hash;
        if (offset == p->tokenizer && bytes == 109231) expected = tokenizer_hash;
        if (expected && !hash_matches(data, bytes, expected))
            cactus_abort_operation(SOLAR_OS_NATIVE_ERROR_NOT_SUPPORTED);
        break;
    }
}

static int open_source_engine(void *argument)
{
    whistle_model_t *model = argument;
    for (size_t i = 0; i < sizeof(layouts) / sizeof(layouts[0]); ++i) {
        const whistle_layout_t *p = &layouts[i];
        if (model->bytes != p->file_bytes) continue;
        void *prefix = cactus_alloc(p->prefix_bytes);
        read_source(&model->reader, 0, prefix, p->prefix_bytes);
        if (!hash_matches(prefix, p->prefix_bytes, p->prefix_sha256))
            return SOLAR_OS_NATIVE_ERROR_NOT_SUPPORTED;
        return nd_whistle_open_source(&model->engine, prefix, p->prefix_bytes, model->bytes,
            read_tensor, model) ? SOLAR_OS_NATIVE_ERROR_NOT_SUPPORTED : SOLAR_OS_NATIVE_OK;
    }
    return SOLAR_OS_NATIVE_ERROR_NOT_SUPPORTED;
}

static int finish_open(whistle_model_t *model, int error, void **out,
                       solar_os_model_provider_info_v1_t *info)
{
    if (error) {
        cactus_scope_clear(&model->persistent);
        cactus_memory()->free(model->source);
        cactus_memory()->free(model);
        return error;
    }
    *info = (solar_os_model_provider_info_v1_t){.provider = "cactus", .version = "1.0.0",
        .family = "whistle", .capabilities = SOLAR_OS_MODEL_CAP_TRANSCRIPTION,
        .audio_sample_rate = WHISTLE_RATE, .max_audio_samples = WHISTLE_MAX_SAMPLES,
        .internal_bytes = model->persistent.internal_bytes,
        .external_bytes = (model->source ? model->bytes : 0) + sizeof(*model) + model->persistent.external_bytes};
    *out = model;
    return SOLAR_OS_NATIVE_OK;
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
    return finish_open(model, error, out, info);
}

int cactus_whistle_open_source(const solar_os_model_source_v1_t *source,
    solar_os_inference_cancel_fn cancel, void *user, void **out, solar_os_model_provider_info_v1_t *info)
{
    if (!source || !source->read_at) return SOLAR_OS_NATIVE_ERROR_INVALID_ARGUMENT;
    whistle_model_t *model = cactus_memory()->alloc(sizeof(*model));
    if (!model) return SOLAR_OS_NATIVE_ERROR_NO_MEMORY;
    memset(model, 0, sizeof(*model));
    model->reader = *source;
    model->bytes = source->bytes;
    int error = cactus_operation(&model->persistent, cancel, user, open_source_engine, model);
    return finish_open(model, error, out, info);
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
    whistle_model_t *model = instance;
    model->read_count = model->read_bytes = 0;
    model->read_us = 0;
    uint64_t start = cactus_now_us();
    transcription_args_t args = {.model = model, .request = request, .result = result, .language = language};
    int error = cactus_operation(&scope, cancel, user, decode, &args);
    nd_whistle_release_source_head(&model->engine);
    cactus_scope_clear(&scope);
    if (model->reader.read_at)
        cactus_log_source_stats(model->read_count, model->read_bytes, model->read_us, cactus_now_us() - start, error);
    return error;
}
