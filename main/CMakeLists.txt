idf_component_register(
    SRCS "app_main.cpp" "pet_sprites.cpp" "sd_save.cpp"
    INCLUDE_DIRS "."
    REQUIRES
        esp_driver_gpio
        esp_driver_ledc
        esp_driver_spi
        esp_driver_sdspi
        esp_lcd
        esp_lcd_ili9341
        esp_timer
        fatfs
        lvgl
        nvs_flash
        sdmmc
        vfs
)
