#include "history.h"
#include "driver/gpio.h"
#include "driver/sdmmc_host.h"
#include "esp_crc.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "sdmmc_cmd.h"
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <sys/stat.h>
#include <string.h>
#include <unistd.h>

// Keep the mount point and format sizes fixed across restarts.
enum { HISTORY_HEADER_SIZE = 512, HISTORY_CHUNK_SIZE = 4096 };
// Identify the little-endian version one file and its complete byte length.
#define HISTORY_MAGIC 0x48534441u
#define HISTORY_VERSION 1u
#define HISTORY_FILE_SIZE (HISTORY_HEADER_SIZE + (uint64_t)HISTORY_CAPACITY * sizeof(history_row_t))

// Store only immutable format metadata and a checksum in the fixed header.
typedef struct {
    // Identify the history format version and record geometry.
    uint32_t magic, version, header_size, record_size, capacity;
    // Reserve space for compatible metadata without moving the checksum.
    uint32_t reserved[122];
    // Protect every preceding header byte.
    uint32_t crc;
} history_header_t;
_Static_assert(sizeof(history_header_t) == HISTORY_HEADER_SIZE, "History header layout changed");
_Static_assert(HISTORY_CHUNK_SIZE % sizeof(history_row_t) == 0, "History chunk must contain whole records");

// Keep all card and file state private to the low-priority worker.
static sdmmc_card_t *card;
// Keep the I/O rail enabled for the lifetime of the mount.
static sd_pwr_ctrl_handle_t power;
// Use unbuffered file operations and explicit sync points.
static int file = -1;

#if CONFIG_ESP_HOSTED_ENABLED
// IDF 5.5.4 also invokes this hook if slot initialization fails before adding slot 0.
static esp_err_t release_slot(int slot)
{
    // Never decrement the shared host's last reference, which belongs to the C5.
    sdmmc_host_state_t state;
    if (sdmmc_host_get_state(&state) != ESP_OK || state.num_of_init_slots < 2) return ESP_OK;
    return sdmmc_host_deinit_slot(slot);
}
#endif

// End logging on the first I/O failure without retrying in a receiver task.
static void release_card(void)
{
    if (file >= 0) close(file);
    if (card) esp_vfs_fat_sdcard_unmount("/sd", card);
    if (power) sd_pwr_ctrl_del_on_chip_ldo(power);
}

// Mount SDMMC slot zero with the Waveshare card power and IO rail settings.
static const char *mount_card(void)
{
    // Enable the active-low card power switch before initializing the bus.
    const gpio_config_t power_pin = {
        .pin_bit_mask = 1ULL << GPIO_NUM_45,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&power_pin) != ESP_OK || gpio_set_level(GPIO_NUM_45, 0) != ESP_OK) {
        return "mount";
    }
    // Supply the card IO rail from on-chip LDO channel four.
    const sd_pwr_ctrl_ldo_config_t ldo = { .ldo_chan_id = 4 };
    if (sd_pwr_ctrl_new_on_chip_ldo(&ldo, &power) != ESP_OK) {
        power = NULL;
        return "mount";
    }
    // Let the card power rail settle before starting SDMMC transactions.
    vTaskDelay(pdMS_TO_TICKS(10));
    // Keep IDF 5.5.4 default pins and slot-only deinit behavior.
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;
#if CONFIG_ESP_HOSTED_ENABLED
    // Hosted owns slot 1. The custom hook must never drop its reference.
    host.deinit_p = release_slot;
#endif
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
    host.pwr_ctrl_handle = power;
    // Use all four card data lines with internal pullups on the default pins.
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    // Never format the card and open only the one history file.
    const esp_vfs_fat_mount_config_t config = {
        .format_if_mount_failed = false,
        .max_files = 1,
        .allocation_unit_size = 0,
    };
    if (esp_vfs_fat_sdmmc_mount("/sd", &host, &slot, &config, &card) != ESP_OK) {
        card = NULL;
        return "mount";
    }
    return NULL;
}

// Scan or initialize the complete ring using the unpublished, zeroed PSRAM mirror.
static const char *transfer(history_row_t *rows, bool create, uint32_t *last, uint32_t *bad)
{
    // Validate every byte of the versioned header, including the checksum.
    history_header_t expected = {
        .magic = HISTORY_MAGIC, .version = HISTORY_VERSION, .header_size = sizeof(expected),
        .record_size = sizeof(*rows), .capacity = HISTORY_CAPACITY,
    };
    expected.crc = esp_crc32_le(0, (const uint8_t *)&expected, offsetof(history_header_t, crc));
    // Leave a new file invalid until all records have been allocated and synced.
    history_header_t header = {0};
    if (create) {
        if (write(file, &header, sizeof(header)) != sizeof(header)) return "write";
    } else {
        // Avoid seeking through a potentially unrelated file just to check its size.
        struct stat info;
        if (fstat(file, &info)) return "read";
        if (info.st_size != HISTORY_FILE_SIZE) return "conflict";
        if (read(file, &header, sizeof(header)) != sizeof(header)) return "read";
        if (memcmp(&header, &expected, sizeof(header))) return "conflict";
    }
    // Publish cursors only after a complete scan.
    uint32_t newest = 0, invalid = 0;
    // Each transfer contains a whole number of records.
    enum { BATCH = HISTORY_CHUNK_SIZE / sizeof(*rows) };
    _Static_assert(HISTORY_CAPACITY % BATCH == 0, "History must end on a batch boundary");
    // Space out bus transactions because Wi-Fi shares the SDMMC controller.
    for (unsigned start = 0; start < HISTORY_CAPACITY; start += BATCH) {
        if (create) {
            if (write(file, rows + start, HISTORY_CHUNK_SIZE) != HISTORY_CHUNK_SIZE) return "write";
        } else {
            if (read(file, rows + start, HISTORY_CHUNK_SIZE) != HISTORY_CHUNK_SIZE) return "read";
            // Treat zero slots as unused and skip corrupt or misplaced records.
            for (unsigned i = start; i < start + BATCH; ++i) {
                // Verify each record before exposing its sequence to the browser.
                history_row_t *row = rows + i;
                if (!row->seq && !memcmp(row, &(history_row_t){0}, sizeof(*row))) continue;
                if (!row->seq || (row->seq - 1) % HISTORY_CAPACITY != i ||
                    row->crc != esp_crc32_le(0, (const uint8_t *)row, offsetof(history_row_t, crc))) {
                    *row = (history_row_t){0};
                    ++invalid;
                } else if (row->seq > newest) newest = row->seq;
            }
        }
        vTaskDelay(1);
    }
    if (create && (fsync(file) || lseek(file, 0, SEEK_SET) != 0 ||
                   write(file, &expected, sizeof(expected)) != sizeof(expected) || fsync(file))) return "write";
    *last = newest;
    *bad = invalid;
    return NULL;
}

// Open only this receiver's file. Never truncate or repair a conflicting file.
static const char *open_ring(history_row_t *rows, uint32_t *last, uint32_t *bad)
{
    // Account for one extra allocation unit when checking the ten percent reserve.
    uint64_t total, available;
    if (esp_vfs_fat_info("/sd", &total, &available) != ESP_OK) return "read";
    file = open("/sd/ADSB.HST", O_RDWR);
    if (file < 0) {
        if (errno != ENOENT) return "read";
        if (available < total / 10 + HISTORY_FILE_SIZE + 65536) return "space";
        file = open("/sd/ADSB.HST", O_RDWR | O_CREAT | O_EXCL, 0666);
        if (file < 0) return errno == EEXIST ? "conflict" : "write";
        return transfer(rows, true, last, bad);
    }
    // Preserve read access through the mirror when space is low.
    const char *error = transfer(rows, false, last, bad);
    if (!error && available < total / 10) return "space";
    return error;
}

// Only one mount attempt is allowed per confirmed boot.
const char *history_open(history_row_t *rows, uint32_t *last, uint32_t *bad)
{
    // A partial scan must never be visible to HTTP.
    *last = *bad = 0;
    // Stop on the first failure and leave the C5 running.
    const char *error = mount_card();
    if (!error) error = open_ring(rows, last, bad);
    if (error) release_card();
    return error;
}

// Overwrite only the slot selected by the next sequence number.
bool history_append(const history_row_t *row)
{
    // Do not touch the immutable header or grow the file.
    const off_t offset = HISTORY_HEADER_SIZE + ((row->seq - 1) % HISTORY_CAPACITY) * sizeof(*row);
    if (lseek(file, offset, SEEK_SET) == offset && write(file, row, sizeof(*row)) == sizeof(*row) && !fsync(file))
        return true;
    release_card();
    return false;
}
