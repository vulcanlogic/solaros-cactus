#pragma once
#include <stddef.h>
#include <stdint.h>
#include "solar_os_native_model_provider_abi.h"
#include "solar_os_native_library_abi.h"
#include "solar_os_native_crypto_abi.h"

typedef struct cactus_allocation cactus_allocation_t;
typedef struct {
    cactus_allocation_t *head;
    size_t internal_bytes, external_bytes;
} cactus_scope_t;

int cactus_port_bind(const solar_os_native_library_host_api_v1_t *host);
const solar_os_native_memory_api_v1_t *cactus_memory(void);
const solar_os_native_crypto_api_v1_t *cactus_crypto(void);
uint64_t cactus_now_us(void);
int cactus_operation(cactus_scope_t *scope, solar_os_inference_cancel_fn cancel,
    void *user, int (*function)(void *), void *argument);
void cactus_scope_clear(cactus_scope_t *scope);
void cactus_checkpoint(void);
_Noreturn void cactus_abort_operation(int error);
void cactus_log_source_stats(size_t reads, size_t bytes, uint64_t read_us, uint64_t total_us, int result);
void *cactus_alloc(size_t bytes);
void *cactus_try_alloc(size_t bytes);
void *cactus_alloc_fast(size_t bytes);
void *cactus_calloc(size_t count, size_t bytes);
void cactus_free(void *p);
