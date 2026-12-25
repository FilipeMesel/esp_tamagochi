#pragma once

#include <cstdint>
#include "driver/spi_common.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "hal/gpio_types.h"
#include "sdmmc_cmd.h"

namespace sd_save {

struct PersistedPetState {
    uint8_t hunger = 80;
    uint8_t happiness = 80;
    uint8_t energy = 85;
    uint8_t hygiene = 85;
    uint8_t health = 100;
    uint32_t age_sec = 0;
    uint8_t sleeping = 0;
    uint8_t alive = 1;
    uint8_t reserved[2] = {0, 0};
};

struct Config {
    spi_host_device_t host_id = SPI3_HOST;
    gpio_num_t mosi_pin = GPIO_NUM_23;
    gpio_num_t miso_pin = GPIO_NUM_19;
    gpio_num_t sclk_pin = GPIO_NUM_18;
    gpio_num_t cs_pin = GPIO_NUM_5;
    int max_freq_khz = 10000;
    const char* mount_point = "/sdcard";
    const char* save_path = "/sdcard/pet_save.bin";
    SemaphoreHandle_t bus_mutex = nullptr;
};

enum class Status : uint8_t {
    NotMounted = 0,
    Mounted,
    Ok,
    InvalidFile,
    IoError,
};

class Manager {
public:
    Manager() = default;
    ~Manager();

    Manager(const Manager&) = delete;
    Manager& operator=(const Manager&) = delete;

    esp_err_t mount(const Config& cfg);
    void unmount();

    bool isMounted() const noexcept { return mounted_; }
    Status lastStatus() const noexcept { return last_status_; }

    /**
     * @brief Tenta carregar o save do microSD.
     * @return ESP_OK se valido; ESP_ERR_NOT_FOUND se ausente; ESP_ERR_INVALID_CRC/STATE se corrupto.
     */
    esp_err_t load(PersistedPetState& out_state);

    /**
     * @brief Salva o estado de forma atomica (tmp + rename) no microSD.
     */
    esp_err_t save(const PersistedPetState& state);

private:
    Config cfg_{};
    sdmmc_card_t* card_ = nullptr;
    bool mounted_ = false;
    bool bus_owned_ = false;
    Status last_status_ = Status::NotMounted;

    bool lockBus(TickType_t timeout_ticks) const noexcept;
    void unlockBus() const noexcept;

};

} // namespace sd_save
