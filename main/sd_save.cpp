#include "sd_save.hpp"

#include <cstdio>
#include <cstring>
#include <unistd.h>

#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"

namespace sd_save {
namespace {

constexpr const char* kTag = "SD_SAVE";
constexpr uint32_t kMagic = 0x544D4731U; // "TMG1"
constexpr uint16_t kSchemaVersion = 1U;

#pragma pack(push, 1)
struct SaveHeader {
    uint32_t magic;
    uint16_t version;
    uint16_t payload_size;
    uint32_t crc32;
};

struct SaveRecord {
    SaveHeader header;
    PersistedPetState state;
};
#pragma pack(pop)

uint32_t crc32Iso(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            const uint32_t mask = static_cast<uint32_t>(-(static_cast<int32_t>(crc & 1U)));
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

} // namespace

Manager::~Manager() {
    unmount();
}

bool Manager::lockBus(TickType_t timeout_ticks) const noexcept {
    if (!cfg_.bus_mutex) return true;
    return xSemaphoreTake(cfg_.bus_mutex, timeout_ticks) == pdTRUE;
}

void Manager::unlockBus() const noexcept {
    if (cfg_.bus_mutex) {
        xSemaphoreGive(cfg_.bus_mutex);
    }
}

esp_err_t Manager::mount(const Config& cfg) {
    if (mounted_) return ESP_OK;

    cfg_ = cfg;
    if (!lockBus(pdMS_TO_TICKS(1000))) {
        last_status_ = Status::IoError;
        return ESP_ERR_TIMEOUT;
    }

    // Garante pull-up no CS do SD para evitar flutuar durante o init do SPI2
    if (cfg_.cs_pin != GPIO_NUM_NC) {
        gpio_set_pull_mode(cfg_.cs_pin, GPIO_PULLUP_ONLY);
    }

    esp_vfs_fat_sdmmc_mount_config_t mount_cfg{};
    mount_cfg.format_if_mount_failed = false;
    mount_cfg.max_files = 4;
    mount_cfg.allocation_unit_size = 16 * 1024;

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = cfg_.host_id;
    host.max_freq_khz = (cfg_.max_freq_khz > 0) ? cfg_.max_freq_khz : 4000;

    sdspi_device_config_t slot_cfg = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_cfg.gpio_cs = cfg_.cs_pin;
    slot_cfg.host_id = cfg_.host_id;

    if (cfg_.mosi_pin != GPIO_NUM_NC && cfg_.miso_pin != GPIO_NUM_NC && cfg_.sclk_pin != GPIO_NUM_NC)
    {
        spi_bus_config_t bus_cfg{};
        bus_cfg.mosi_io_num = cfg_.mosi_pin;
        bus_cfg.miso_io_num = cfg_.miso_pin;
        bus_cfg.sclk_io_num = cfg_.sclk_pin;
        bus_cfg.quadwp_io_num = -1;
        bus_cfg.quadhd_io_num = -1;
        bus_cfg.max_transfer_sz = 4096;

        const esp_err_t bus_err = spi_bus_initialize(cfg_.host_id, &bus_cfg, SPI_DMA_CH_AUTO);
        if (bus_err != ESP_OK && bus_err != ESP_ERR_INVALID_STATE)
        {
            unlockBus();
            last_status_ = Status::IoError;
            ESP_LOGE(kTag, "spi_bus_initialize failed on host %d: %s",
                     static_cast<int>(cfg_.host_id), esp_err_to_name(bus_err));
            return bus_err;
        }
        bus_owned_ = (bus_err == ESP_OK);
    }

    esp_err_t err = esp_vfs_fat_sdspi_mount(
        cfg_.mount_point, &host, &slot_cfg, &mount_cfg, &card_);

    // Se falhar em frequência alta no barramento compartilhado, tenta fallback conservador (400 kHz)
    if (err != ESP_OK && host.max_freq_khz > 400) {
        ESP_LOGW(kTag, "retrying SD mount at 400 kHz (prev: %s)", esp_err_to_name(err));
        host.max_freq_khz = 400;
        err = esp_vfs_fat_sdspi_mount(
            cfg_.mount_point, &host, &slot_cfg, &mount_cfg, &card_);
    }

    unlockBus();

    if (err != ESP_OK) {
        mounted_ = false;
        card_ = nullptr;
        last_status_ = Status::NotMounted;
        ESP_LOGW(kTag, "mount failed on %s (CS=%d): %s",
                 cfg_.mount_point, static_cast<int>(cfg_.cs_pin), esp_err_to_name(err));
        return err;
    }

    mounted_ = true;
    last_status_ = Status::Mounted;
    ESP_LOGI(kTag, "SD mounted at %s (CS=%d, freq=%d kHz)",
             cfg_.mount_point, static_cast<int>(cfg_.cs_pin), host.max_freq_khz);
    return ESP_OK;
}

void Manager::unmount() {
    if (!mounted_) return;

    if (lockBus(pdMS_TO_TICKS(1000))) {
        esp_vfs_fat_sdcard_unmount(cfg_.mount_point, card_);
        if (bus_owned_) {
            spi_bus_free(cfg_.host_id);
            bus_owned_ = false;
        }
        unlockBus();
    }
    card_ = nullptr;
    mounted_ = false;
    last_status_ = Status::NotMounted;
}

esp_err_t Manager::load(PersistedPetState& out_state) {
    if (!mounted_) {
        last_status_ = Status::NotMounted;
        return ESP_ERR_INVALID_STATE;
    }

    if (!lockBus(pdMS_TO_TICKS(1500))) {
        last_status_ = Status::IoError;
        return ESP_ERR_TIMEOUT;
    }

    FILE* fp = std::fopen(cfg_.save_path, "rb");
    if (!fp) {
        unlockBus();
        last_status_ = Status::InvalidFile;
        return ESP_ERR_NOT_FOUND;
    }

    SaveRecord rec{};
    const size_t read_n = std::fread(&rec, 1, sizeof(rec), fp);
    std::fclose(fp);
    unlockBus();

    if (read_n != sizeof(rec)) {
        last_status_ = Status::InvalidFile;
        ESP_LOGW(kTag, "short read (%u/%u)", static_cast<unsigned>(read_n),
                 static_cast<unsigned>(sizeof(rec)));
        return ESP_ERR_INVALID_SIZE;
    }

    if (rec.header.magic != kMagic ||
        rec.header.version != kSchemaVersion ||
        rec.header.payload_size != sizeof(PersistedPetState)) {
        last_status_ = Status::InvalidFile;
        ESP_LOGW(kTag, "bad header magic=0x%08X ver=%u size=%u",
                 static_cast<unsigned>(rec.header.magic),
                 static_cast<unsigned>(rec.header.version),
                 static_cast<unsigned>(rec.header.payload_size));
        return ESP_ERR_INVALID_VERSION;
    }

    const uint32_t expected_crc = crc32Iso(
        reinterpret_cast<const uint8_t*>(&rec.state), sizeof(rec.state));
    if (rec.header.crc32 != expected_crc) {
        last_status_ = Status::InvalidFile;
        ESP_LOGW(kTag, "CRC mismatch (got=0x%08X exp=0x%08X)",
                 static_cast<unsigned>(rec.header.crc32),
                 static_cast<unsigned>(expected_crc));
        return ESP_ERR_INVALID_CRC;
    }

    if (rec.state.hunger > 100U) rec.state.hunger = 100U;
    if (rec.state.happiness > 100U) rec.state.happiness = 100U;
    if (rec.state.energy > 100U) rec.state.energy = 100U;
    if (rec.state.hygiene > 100U) rec.state.hygiene = 100U;
    if (rec.state.health > 100U) rec.state.health = 100U;
    rec.state.sleeping = (rec.state.sleeping != 0U) ? 1U : 0U;
    rec.state.alive = (rec.state.alive != 0U) ? 1U : 0U;

    out_state = rec.state;
    last_status_ = Status::Ok;
    ESP_LOGI(kTag, "loaded save age=%u alive=%u",
             static_cast<unsigned>(out_state.age_sec),
             static_cast<unsigned>(out_state.alive));
    return ESP_OK;
}

esp_err_t Manager::save(const PersistedPetState& state) {
    if (!mounted_) {
        last_status_ = Status::NotMounted;
        return ESP_ERR_INVALID_STATE;
    }

    SaveRecord rec{};
    rec.header.magic = kMagic;
    rec.header.version = kSchemaVersion;
    rec.header.payload_size = static_cast<uint16_t>(sizeof(PersistedPetState));
    rec.state = state;
    rec.state.reserved[0] = 0;
    rec.state.reserved[1] = 0;
    rec.header.crc32 = crc32Iso(
        reinterpret_cast<const uint8_t*>(&rec.state), sizeof(rec.state));

    char tmp_path[128];
    std::snprintf(tmp_path, sizeof(tmp_path), "%s/pet_save.tmp", cfg_.mount_point);

    if (!lockBus(pdMS_TO_TICKS(1500))) {
        last_status_ = Status::IoError;
        return ESP_ERR_TIMEOUT;
    }

    FILE* fp = std::fopen(tmp_path, "wb");
    if (!fp) {
        unlockBus();
        last_status_ = Status::IoError;
        ESP_LOGE(kTag, "failed to open %s", tmp_path);
        return ESP_FAIL;
    }

    const size_t written = std::fwrite(&rec, 1, sizeof(rec), fp);
    std::fflush(fp);
    const int fd = fileno(fp);
    if (fd >= 0) {
        fsync(fd);
    }
    std::fclose(fp);

    if (written != sizeof(rec)) {
        std::remove(tmp_path);
        unlockBus();
        last_status_ = Status::IoError;
        ESP_LOGE(kTag, "short write (%u/%u)", static_cast<unsigned>(written),
                 static_cast<unsigned>(sizeof(rec)));
        return ESP_ERR_INVALID_SIZE;
    }

    std::remove(cfg_.save_path);
    const int ren = std::rename(tmp_path, cfg_.save_path);
    unlockBus();

    if (ren != 0) {
        last_status_ = Status::IoError;
        ESP_LOGE(kTag, "rename failed %s -> %s", tmp_path, cfg_.save_path);
        return ESP_FAIL;
    }

    last_status_ = Status::Ok;
    ESP_LOGI(kTag, "saved state age=%u crc=0x%08X",
             static_cast<unsigned>(rec.state.age_sec),
             static_cast<unsigned>(rec.header.crc32));
    return ESP_OK;
}

} // namespace sd_save
