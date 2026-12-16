// Standalone V3 bench: no decoder, network, station credentials or Beast sender.
#include <stdio.h>
#include "esp_rtl_sdr_acquisition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

// Copy measurements only. The driver owns the CU8 buffer.
typedef struct {
    // Compare acquisition and delivery clocks, never interpret either as RF time.
    int64_t usb, callback;
    // Check the driver's sample timeline independently of the counter.
    uint64_t epoch, index;
    // Track each completion and all post-startup byte mismatches.
    unsigned sequence, bad;
    // Compare estimates in linear units, scaled by 100.
    unsigned power;
    // Distinguish an in-progress write from a confirmed software label.
    int gain;
    // Count uncertain slots separately from metadata errors.
    bool changing, invalid;
} observation_t;

// Transfer one small record per callback to the sole control task.
static QueueHandle_t records;

// The pinned driver emits one legacy label followed by one extended block per slot.
static void receive(esp_rtl_sdr_event_t event, const void *payload, void *context)
{
    // Retain scalar labels only, not borrowed data.
    static esp_rtl_sdr_iq_block_t label;
    if (event == ESP_RTL_SDR_EVT_IQ_BLOCK) {
        label = *(const esp_rtl_sdr_iq_block_t *)payload;
        label.data = NULL;
        return;
    }
    if (event != ESP_RTL_SDR_EVT_IQ_BLOCK_EX) return;
    // Inspect only the extended event's borrowed samples.
    const esp_rtl_sdr_iq_block_ex_t *ex = payload;
    // Read timestamps before scanning the buffer.
    const esp_rtl_sdr_sample_meta_t *m = &ex->metadata;
    // Reject malformed transfers even when the driver truncates an odd byte.
    observation_t r = {
        .usb = m->host_timestamp_us, .callback = esp_timer_get_time(),
        .epoch = m->epoch, .index = m->sample_index, .sequence = label.sequence,
        .gain = label.gain_tenth_db, .changing = label.flags & ESP_RTL_SDR_IQ_FLAG_CONTROL_UNCERTAIN,
        .invalid = label.bytes != 16384 || ex->bytes != 16384 || m->sample_count != 8192 ||
            m->center_frequency_hz != 1090000000 || m->programmed_rate_sps != 2400000 ||
            (label.flags & ~ESP_RTL_SDR_IQ_FLAG_CONTROL_UNCERTAIN) ||
            (m->flags & (ESP_RTL_SDR_ACQ_CONTROL_FAILED | ESP_RTL_SDR_ACQ_USB_ERROR |
                         ESP_RTL_SDR_ACQ_UNKNOWN_LOSS | ESP_RTL_SDR_ACQ_KNOWN_LOSS))
    };
    if (ex->bytes == 16384) {
#if CONFIG_ADSB_COUNTER_SOAK
        // Preserve the expected counter across requests and block boundaries.
        static uint8_t expected;
        for (unsigned i = 0; i < 16384; ++i) {
            r.bad += ex->data[i] != expected;
            expected = ex->data[i] + 1;
        }
#else
        // Bound the sum to 16,384 times 128 squared.
        unsigned sum = 0;
        for (unsigned i = 0; i < 16384; ++i) {
            // Use the same unsigned-byte midpoint for both quadratures.
            const int x = ex->data[i] - 128;
            sum += x * x;
        }
        r.power = (uint64_t)sum * 100 / 8192;
#endif
    }
    // Never block delivery. A missing record creates a sequence gap or timeout.
    (void)xQueueSend(records, &r, 0);
}

// Measure every block from the end of the warmup through the final fixed-gain window.
static void run(esp_rtl_sdr_handle_t radio)
{
    // Alternate adjacent and large steps in both directions. End each cycle at 40.2 dB.
    static const int targets[] = {421, 402, 496, 402, 372, 496, 480, 402};
    // Exclude startup and the initial switch to manual mode.
    observation_t last;
    for (unsigned i = 0; i < 300; ++i) {
        if (!xQueueReceive(records, &last, pdMS_TO_TICKS(1000))) { puts("RX warmup timeout"); return; }
    }
    if (last.invalid || last.gain != 402 || last.changing) { puts("RX warmup failed"); return; }
    // Report independent totals even if one check fails.
    unsigned bad = 0, gaps = 0, invalid = 0, overlap = 0, blocks = 0;
    // Track worst observed intervals across all three windows.
    int64_t usb = 0, callback = 0;
    // Window zero and window 65 are fixed-gain controls.
    for (unsigned step = 0; step <= 65; ++step) {
        // Compare each new label with a different prior label.
        const bool write = step > 0 && step < 65;
        // The control windows use the last programmed gain.
        const int target = write ? targets[(step - 1) % 8] : 402;
        // Use the preceding completion as the left edge of this window.
        const int64_t start = last.usb;
        if (write && esp_rtl_sdr_set_tuner_gain(radio, target) != ESP_OK) { puts("RX request failed"); return; }
        // Keep the first eight labeled blocks and a later reference mean.
        unsigned early[8] = {0}, steady = 0, seen = 0;
        // Allow at least 64 post-label blocks, including 32 for the reference mean.
        const unsigned length = write ? 96 : 2048;
        for (unsigned n = 0; n < length; ++n) {
            // Time out even if an EP0 error stops delivery entirely.
            observation_t r;
            if (!xQueueReceive(records, &r, pdMS_TO_TICKS(1000))) { puts("RX delivery timeout"); return; }
            ++blocks;
            bad += r.bad;
            gaps += r.sequence != last.sequence + 1 || r.epoch != last.epoch || r.index != last.index + 8192;
            invalid += r.invalid || r.usb <= last.usb || (seen && (r.changing || r.gain != target));
            overlap += r.changing;
            if (r.usb - last.usb > usb) usb = r.usb - last.usb;
            if (r.callback - last.callback > callback) callback = r.callback - last.callback;
            last = r;
            if (r.changing || r.gain != target) continue;
            if (seen < 8) early[seen] = r.power;
            if (seen >= 32 && seen < 64) steady += r.power;
            ++seen;
        }
        if (seen < 64) { puts("RX gain confirmation failed"); return; }
        printf("RX step=%u gain=%d wait=%u us=%lld ref=%u early=", step, target, length - seen, last.usb - start, steady / 32);
        for (unsigned i = 0; i < 8; ++i) printf("%s%u", i ? "," : "", early[i]);
        puts("");
    }
    // Include driver-side errors that may not result in a callback.
    esp_rtl_sdr_metrics_t metrics = {0};
    // Query the transfer counters separately from consumer losses.
    esp_rtl_sdr_stream_stats_t stats;
    esp_rtl_sdr_stream_stats_default(&stats);
    if (esp_rtl_sdr_get_metrics(radio, &metrics) || esp_rtl_sdr_get_stream_stats(radio, &stats)) {
        puts("RX stats failed"); return;
    }
    printf("RX result blocks=%u bad=%u gaps=%u invalid=%u overlap=%u usb_us=%lld callback_us=%lld "
           "over=%lu drop=%lu short=%lu errors=%lu timeouts=%lu last=%lx\n", blocks, bad, gaps, invalid,
           overlap, usb, callback, metrics.overruns, metrics.consumer_drops, metrics.short_transfers,
           stats.usb_transfer_errors, stats.usb_timeouts, (unsigned long)metrics.last_error);
}

// Run exactly one series per boot, with no automatic retries after a failed run.
void app_main(void)
{
    records = xQueueCreate(32, sizeof(observation_t));
    if (!records) return;
    // Match the existing P4 probe's four 16 KiB transfers.
    esp_rtl_sdr_config_t config;
    esp_rtl_sdr_config_default(&config);
    config.delivery_mode = ESP_RTL_SDR_DELIVERY_CALLBACK;
    config.transfer_count = 4;
    config.transfer_bytes = 16384;
    config.usb_task_core_id = 0;
    config.event_cb = receive;
    // Require the expected tuner and USB speed before starting RF capture.
    esp_rtl_sdr_handle_t radio = NULL;
    if (esp_rtl_sdr_install(&config, &radio)) { puts("RX install failed"); return; }
    // Allow enumeration to complete before checking the board profile.
    esp_rtl_sdr_device_info_t info = {0};
    for (unsigned i = 0; !info.present && i < 10; ++i) {
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_rtl_sdr_get_device_info(radio, &info);
    }
    if (!info.present || !info.high_speed || esp_rtl_sdr_get_profile(radio) != ESP_RTL_SDR_PROFILE_BLOG_V3) {
        puts("RX missing V3"); return;
    }
    // Request per-completion metadata without a second power scan.
    esp_rtl_sdr_acquisition_config_t acquisition;
    esp_rtl_sdr_acquisition_config_default(&acquisition);
    acquisition.enabled = true;
    acquisition.quality_stride_pairs = 0;
    // Keep all variables except tuner gain fixed.
    esp_rtl_sdr_stream_config_t stream;
    esp_rtl_sdr_stream_config_default(&stream);
    stream.preset = ESP_RTL_SDR_PRESET_CUSTOM_HZ;
    stream.frequency_hz = 1090000000;
    stream.sample_rate_sps = 2400000;
    if (esp_rtl_sdr_configure_acquisition(radio, &acquisition) || esp_rtl_sdr_start(radio, &stream) ||
        esp_rtl_sdr_set_tuner_gain(radio, 402)) { puts("RX setup failed"); return; }
    run(radio);
}
