#include "cactus_port.h"
#include <string.h>

/* Families own model recognition, state and task methods. The library ABI and
 * host model manager are common to every family. */
typedef struct {
    bool (*matches)(const uint8_t *data, size_t bytes);
    int (*open)(void *allocation, uint8_t *data, size_t bytes,
        solar_os_inference_cancel_fn cancel, void *user, void **model,
        solar_os_model_provider_info_v1_t *info);
    int (*open_source)(const solar_os_model_source_v1_t *source,
        solar_os_inference_cancel_fn cancel, void *user, void **model,
        solar_os_model_provider_info_v1_t *info);
    int (*close)(void *model);
    int (*transcribe)(void *model, const solar_os_model_transcription_v1_t *request,
        solar_os_inference_cancel_fn cancel, void *user, solar_os_model_transcript_v1_t *result);
} cactus_family_t;
bool cactus_whistle_matches(const uint8_t *, size_t);
int cactus_whistle_open(void *, uint8_t *, size_t, solar_os_inference_cancel_fn, void *,
    void **, solar_os_model_provider_info_v1_t *);
int cactus_whistle_open_source(const solar_os_model_source_v1_t *, solar_os_inference_cancel_fn,
    void *, void **, solar_os_model_provider_info_v1_t *);
int cactus_whistle_close(void *);
int cactus_whistle_transcribe(void *, const solar_os_model_transcription_v1_t *,
    solar_os_inference_cancel_fn, void *, solar_os_model_transcript_v1_t *);
static const cactus_family_t families[] = {
    {cactus_whistle_matches, cactus_whistle_open, cactus_whistle_open_source,
        cactus_whistle_close, cactus_whistle_transcribe},
};
typedef struct { const cactus_family_t *family; void *model; } model_t;
static size_t resident_models;

static int load(void *allocation, uint8_t *data, size_t bytes,
    solar_os_inference_cancel_fn cancel, void *user, void **out, solar_os_model_provider_info_v1_t *info)
{
    *out = NULL;
    const solar_os_native_memory_api_v1_t *memory = cactus_memory();
    if (cancel && cancel(user)) { memory->free(allocation); return SOLAR_OS_NATIVE_ERROR_TIMEOUT; }
    for (size_t i = 0; i < sizeof(families) / sizeof(families[0]); ++i) {
        const cactus_family_t *family = &families[i];
        if (!family->matches(data, bytes)) continue;
        model_t *model = memory->alloc(sizeof(*model));
        if (!model) { memory->free(allocation); return SOLAR_OS_NATIVE_ERROR_NO_MEMORY; }
        *model = (model_t){.family = family};
        int error = family->open(allocation, data, bytes, cancel, user, &model->model, info);
        if (error) { memory->free(model); return error; }
        ++resident_models;
        *out = model;
        return SOLAR_OS_NATIVE_OK;
    }
    memory->free(allocation);
    return SOLAR_OS_NATIVE_ERROR_NOT_SUPPORTED;
}

static int load_source(const solar_os_model_source_v1_t *source,
    solar_os_inference_cancel_fn cancel, void *user, void **out, solar_os_model_provider_info_v1_t *info)
{
    *out = NULL;
    if (cancel && cancel(user)) return SOLAR_OS_NATIVE_ERROR_TIMEOUT;
    const solar_os_native_memory_api_v1_t *memory = cactus_memory();
    for (size_t i = 0; i < sizeof(families) / sizeof(families[0]); ++i) {
        const cactus_family_t *family = &families[i];
        if (!family->open_source) continue;
        model_t *model = memory->alloc(sizeof(*model));
        if (!model) return SOLAR_OS_NATIVE_ERROR_NO_MEMORY;
        *model = (model_t){.family = family};
        int error = family->open_source(source, cancel, user, &model->model, info);
        if (error) {
            memory->free(model);
            if (error == SOLAR_OS_NATIVE_ERROR_NOT_SUPPORTED) continue;
            return error;
        }
        ++resident_models;
        *out = model;
        return SOLAR_OS_NATIVE_OK;
    }
    return SOLAR_OS_NATIVE_ERROR_NOT_SUPPORTED;
}
static int close(void *instance)
{
    model_t *model = instance;
    int error = model->family->close(model->model);
    if (!error) { cactus_memory()->free(model); --resident_models; }
    return error;
}
static int reset(void *instance) { return instance ? SOLAR_OS_NATIVE_OK : SOLAR_OS_NATIVE_ERROR_INVALID_ARGUMENT; }
static int mode(void *instance, solar_os_inference_mode_t value)
{
    if (!instance) return SOLAR_OS_NATIVE_ERROR_INVALID_ARGUMENT;
    return value == SOLAR_OS_INFERENCE_SINGLE ? SOLAR_OS_NATIVE_OK : SOLAR_OS_NATIVE_ERROR_NOT_SUPPORTED;
}
static int transcribe(void *instance, const solar_os_model_transcription_v1_t *request,
    solar_os_inference_cancel_fn cancel, void *user, solar_os_model_transcript_v1_t *result)
{
    model_t *model = instance;
    return model && model->family->transcribe ? model->family->transcribe(model->model, request, cancel, user, result) :
        SOLAR_OS_NATIVE_ERROR_NOT_SUPPORTED;
}
static int shutdown(void) { return resident_models ? SOLAR_OS_NATIVE_ERROR_INVALID_STATE : SOLAR_OS_NATIVE_OK; }
static const solar_os_model_provider_source_api_v1_t api = {
    .base = {
        .abi_version = SOLAR_OS_MODEL_PROVIDER_ABI, .struct_size = sizeof(api),
        .load_owned_buffer = load, .close = close, .reset = reset, .set_mode = mode, .transcribe = transcribe,
    },
    .load_source = load_source,
};
int app_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    const solar_os_native_library_host_api_v1_t *host = solar_os_native_library_host_v1();
    int error = cactus_port_bind(host);
    if (error) return error;
    static const solar_os_native_library_descriptor_v1_t descriptor = {
        .abi_version = SOLAR_OS_NATIVE_LIBRARY_LIFECYCLE_ABI, .struct_size = sizeof(descriptor),
        .id = "cactus", .summary = "Cactus model inference",
        .api = (const solar_os_native_library_api_header_v1_t *)&api, .shutdown = shutdown,
    };
    return host->register_library(&descriptor);
}
