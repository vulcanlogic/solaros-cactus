#include "cactus_port.h"
#include "solar_os_native_time_abi.h"
#include "solar_os_native_libc_abi.h"
#include "solar_os_native_diagnostics_abi.h"
#include "nd_quant.h"
#include <setjmp.h>
#include <string.h>

struct cactus_allocation {
    cactus_allocation_t *next, *previous;
    cactus_scope_t *scope;
    void *base;
    size_t bytes;
    bool external;
};

static const solar_os_native_memory_api_v1_t *memory;
static const solar_os_native_time_api_v1_t *clock_api;
static const solar_os_native_crypto_api_v1_t *crypto;
static const solar_os_native_libc_api_v1_t *libc_api;
static const solar_os_native_log_api_v1_t *log_api;

/* SolarOS serializes all model operations. Each operation has an allocation
 * scope so allocation failures and cooperative cancellation can unwind the
 * C engine without retaining partial models or per-clip scratch buffers. */
static cactus_scope_t *active_scope;
static solar_os_inference_cancel_fn active_cancel;
static void *active_user;
static jmp_buf operation_exit;
static int operation_error;
static uint64_t next_yield;

_Noreturn void cactus_abort_operation(int error)
{
    operation_error = error;
    longjmp(operation_exit, 1);
}

int cactus_port_bind(const solar_os_native_library_host_api_v1_t *host)
{
    if (!host) return SOLAR_OS_NATIVE_ERROR_INVALID_ARGUMENT;
    memory = host->get_service("memory", 1, sizeof(*memory));
    clock_api = host->get_service("time", 1, sizeof(*clock_api));
    crypto = host->get_service("crypto", 1, offsetof(solar_os_native_crypto_api_v1_t, base64_decode));
    libc_api = host->get_service("libc", 1, offsetof(solar_os_native_libc_api_v1_t, parse_unsigned));
    log_api = host->get_service("log", 1, offsetof(solar_os_native_log_api_v1_t, vwrite));
    return memory && clock_api && crypto && libc_api ? SOLAR_OS_NATIVE_OK : SOLAR_OS_NATIVE_ERROR_NOT_SUPPORTED;
}

const solar_os_native_memory_api_v1_t *cactus_memory(void) { return memory; }
const solar_os_native_crypto_api_v1_t *cactus_crypto(void) { return crypto; }
uint64_t cactus_now_us(void) { return clock_api->now_us(); }
void cactus_log_source_stats(size_t reads, size_t bytes, uint64_t read_us, uint64_t total_us, int result)
{
    if (log_api && log_api->write)
        log_api->write(SOLAR_OS_NATIVE_LOG_INFO, "cactus", "reads=%u KiB=%u io_ms=%u total_ms=%u rc=%d",
            (unsigned)reads, (unsigned)(bytes / 1024), (unsigned)read_us / 1000U,
            (unsigned)total_us / 1000U, result);
}
int *__errno(void) { return libc_api->errno_location(); }
double atof(const char *text) { return libc_api->parse_double(text, NULL); }
int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return (unsigned char)*a - (unsigned char)*b;
}
int strncmp(const char *a, const char *b, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        int difference = (unsigned char)a[i] - (unsigned char)b[i];
        if (difference || !a[i]) return difference;
    }
    return 0;
}
char *strncpy(char *out, const char *source, size_t count)
{
    size_t i = 0;
    for (; i < count && source[i]; ++i) out[i] = source[i];
    for (; i < count; ++i) out[i] = 0;
    return out;
}

void cactus_checkpoint(void)
{
    if (!active_scope) return;
    if (active_cancel && active_cancel(active_user))
        cactus_abort_operation(SOLAR_OS_NATIVE_ERROR_TIMEOUT);
    uint64_t now = cactus_now_us();
    if (now >= next_yield) {
        next_yield = now + 20000;
        clock_api->sleep_ms(1);
    }
}

static void rows(nd_row_fn fn, void *ctx, uint32_t count)
{
    for (uint32_t start = 0; start < count;) {
        cactus_checkpoint();
        uint32_t end = count - start > 32 ? start + 32 : count;
        fn(ctx, start, end);
        start = end;
    }
}

int cactus_operation(cactus_scope_t *scope, solar_os_inference_cancel_fn cancel,
    void *user, int (*function)(void *), void *argument)
{
    if (active_scope) return SOLAR_OS_NATIVE_ERROR_INVALID_STATE;
    active_scope = scope;
    active_cancel = cancel;
    active_user = user;
    next_yield = cactus_now_us() + 20000;
    nd_parallel_rows = rows;
    if (setjmp(operation_exit) == 0) {
        cactus_checkpoint();
        operation_error = function(argument);
        cactus_checkpoint();
    }
    active_user = NULL;
    active_cancel = NULL;
    active_scope = NULL;
    return operation_error;
}

static void *allocate(size_t bytes, bool fast, bool required)
{
    if (!active_scope || bytes > SIZE_MAX - 15 - sizeof(cactus_allocation_t)) {
        if (active_scope && required) cactus_abort_operation(SOLAR_OS_NATIVE_ERROR_NO_MEMORY);
        return NULL;
    }
    size_t total = bytes + 15 + sizeof(cactus_allocation_t);
    void *base = fast ? memory->alloc_internal(total) : NULL;
    if (!base) base = memory->alloc(total);
    if (!base) {
        if (required) cactus_abort_operation(SOLAR_OS_NATIVE_ERROR_NO_MEMORY);
        return NULL;
    }
    uintptr_t aligned = ((uintptr_t)base + sizeof(cactus_allocation_t) + 15) & ~(uintptr_t)15;
    cactus_allocation_t *record = (cactus_allocation_t *)aligned - 1;
    bool external = memory->is_external(base);
    *record = (cactus_allocation_t){.next = active_scope->head, .scope = active_scope,
        .base = base, .bytes = total, .external = external};
    if (record->next) record->next->previous = record;
    active_scope->head = record;
    if (external) active_scope->external_bytes += total;
    else active_scope->internal_bytes += total;
    return (void *)aligned;
}
void *cactus_alloc(size_t bytes) { return allocate(bytes, false, true); }
void *cactus_try_alloc(size_t bytes) { return allocate(bytes, false, false); }
void *cactus_alloc_fast(size_t bytes) { return allocate(bytes, true, true); }
void *cactus_calloc(size_t count, size_t bytes)
{
    if (bytes && count > SIZE_MAX / bytes) {
        if (active_scope) cactus_abort_operation(SOLAR_OS_NATIVE_ERROR_NO_MEMORY);
        return NULL;
    }
    void *p = cactus_alloc(count * bytes);
    if (p) memset(p, 0, count * bytes);
    return p;
}

void cactus_free(void *p)
{
    if (!p) return;
    cactus_allocation_t *record = (cactus_allocation_t *)p - 1;
    cactus_scope_t *scope = record->scope;
    if (record->next) record->next->previous = record->previous;
    if (record->previous) record->previous->next = record->next;
    else scope->head = record->next;
    if (record->external) scope->external_bytes -= record->bytes;
    else scope->internal_bytes -= record->bytes;
    memory->free(record->base);
}

void cactus_scope_clear(cactus_scope_t *scope)
{
    while (scope->head) cactus_free(scope->head + 1);
}
