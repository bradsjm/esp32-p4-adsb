#include "crash.h"
#include "settings.h"
#include "web.h"
#include "esp_attr.h"
#include "esp_private/panic_internal.h"
#include "esp_system.h"
#include "nvs.h"
#include <stdio.h>
#include <string.h>

#if !CONFIG_ESP_SYSTEM_USE_FRAME_POINTER || CONFIG_ESP_SYSTEM_PANIC_SILENT_REBOOT
#error "Reconfigure sdkconfig for IDF frame pointers and panic printing before building"
#endif

// Keep two CPU traces in retained RAM without copying raw stacks or registers.
enum { DEPTH = 16, MAGIC = 0x43523135 };
// Version the retained layout with the signature and the NVS key.
typedef struct {
    // Commit the signature only after the first program counter.
    uint32_t magic;
    // Record the first core IDF printed and the reset code reported at startup.
    uint32_t first, reason;
    // Bound each CPU independently so a long trace cannot hide its peer.
    uint32_t count[2], pc[2][DEPTH];
    // Resolve PCs against the image that crashed, not the current OTA slot.
    char digest[65];
} crash_t;

// Panic output must not allocate, acquire application locks or write flash.
static RTC_NOINIT_ATTR volatile crash_t retained;
// Only the IDF panic printer selects a CPU. Ignore other calls to the unwinder.
static int printing = -1;
// Publish one immutable record to the web service after initialization.
static crash_t last;
// Distinguish a live record from one committed successfully to flash.
static bool persisted;

// Preserve the IDF 5.5.4 unwinder and its serial output.
void __real_panic_print_backtrace(const void *frame, int core);
// IDF prints the offending CPU before the other CPU, if available.
void __wrap_panic_print_backtrace(const void *frame, int core)
{
    printing = core;
    __real_panic_print_backtrace(frame, core);
    printing = -1;
}

// Override the weak IDF fp_unwind.c callback. Keep its PC:SP output format.
void esp_fp_generated_step(uint32_t pc, uint32_t sp)
{
    // Copy only the bounded PC list while the other CPU is stopped.
    const unsigned core = printing;
    if (core < 2 && retained.count[core] < DEPTH) {
        if (retained.magic != MAGIC) retained.first = core;
        retained.pc[core][retained.count[core]] = pc;
        retained.count[core]++;
        retained.magic = MAGIC;
    }
    panic_print_str(" 0x");
    panic_print_hex(pc);
    panic_print_str(":0x");
    panic_print_hex(sp);
}

// Never trust retained lengths or an unterminated build identity.
static bool valid(const crash_t *record)
{
    return record->magic == MAGIC && record->first < 2 && record->count[record->first] &&
        record->count[0] <= DEPTH && record->count[1] <= DEPTH && !record->digest[64] &&
        strspn(record->digest, "0123456789abcdef") == 64;
}

// Snapshot a completed panic before arming capture for the next boot.
void crash_prepare(void)
{
    // Cold starts and intentional restarts cannot attest to a panic.
    const esp_reset_reason_t reason = esp_reset_reason();
    if (reason == ESP_RST_INT_WDT || reason == ESP_RST_TASK_WDT || reason == ESP_RST_WDT || reason == ESP_RST_PANIC) {
        last = retained;
        last.reason = reason;
        if (!valid(&last)) last = (crash_t){0};
    }
    // Initialize a fresh capture before the hosted radio starts.
    crash_t next = {0};
    running_digest(next.digest);
    retained = next;
}

// Never erase settings or block boot if the diagnostic record cannot be stored.
void crash_load(void)
{
    // Read without creating a namespace on ordinary boots.
    nvs_handle_t handle;
    if (nvs_open(SETTINGS_NVS_NAMESPACE, last.magic ? NVS_READWRITE : NVS_READONLY, &handle)) return;
    if (last.magic) {
        persisted = !nvs_set_blob(handle, "crash_v1", &last, sizeof(last)) && !nvs_commit(handle);
    } else {
        // Reject old or truncated layouts even when their initial bytes look valid.
        size_t size = sizeof(last);
        persisted = !nvs_get_blob(handle, "crash_v1", &last, &size) && size == sizeof(last) && valid(&last);
        if (!persisted) last = (crash_t){0};
    }
    nvs_close(handle);
}

// Report addresses in the form accepted by riscv32-esp-elf-addr2line.
void crash_report(cJSON *doc)
{
    if (!last.magic) {
        cJSON_AddNullToObject(doc, "last_crash");
        return;
    }
    // The reset reason here belongs to the captured panic, not necessarily this boot.
    cJSON *out = cJSON_AddObjectToObject(doc, "last_crash");
    if (!out) return;
    cJSON_AddStringToObject(out, "elf_sha256", last.digest);
    cJSON_AddNumberToObject(out, "reset_reason", last.reason);
    cJSON_AddNumberToObject(out, "first_core", last.first);
    cJSON_AddBoolToObject(out, "persisted", persisted);
    for (unsigned core = 0; core < 2; core++) {
        // An empty array means IDF did not supply that core's trace.
        cJSON *trace = cJSON_AddArrayToObject(out, core ? "core1" : "core0");
        if (!trace) return;
        for (unsigned i = 0; i < last.count[core]; i++) {
            // Include all eight hexadecimal digits on the P4.
            char address[11];
            snprintf(address, sizeof(address), "0x%08x", (unsigned)last.pc[core][i]);
            cJSON_AddItemToArray(trace, cJSON_CreateString(address));
        }
    }
}
