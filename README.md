# esp_tamagochi

A C++ virtual pet firmware for the **ESP32-2432S028R (CYD)** (`320x240`) built with **ESP-IDF v6.0.1**, FreeRTOS tasks, **LVGL v9.2**, pixel-art sprites, strip-based ping-pong LCD rendering, **microSD Save/Load persistence**, RGB LED feedback, and PWM buzzer audio.

## Hardware & Pinout (CYD `320x240`)

* **Display (ILI9341 on `SPI2_HOST`)**: MOSI `GPIO13`, MISO `GPIO12`, SCLK `GPIO14`, CS `GPIO15`, DC `GPIO2`, Backlight PWM `GPIO21`.
* **microSD (SDSPI on shared `SPI2_HOST`)**: shares `MOSI=GPIO13`, `MISO=GPIO12`, `SCLK=GPIO14` with the LCD, using `BOARD_SD_CS = GPIO5` (`10 MHz` max safe shared-bus clock in `board_config.hpp`).
  * *Note:* Verify `BOARD_SD_CS` against your CYD board revision schematic/silkscreen before use.
* **Touch (XPT2046 on `SPI3_HOST`)**: CLK `GPIO25`, MOSI `GPIO32`, MISO `GPIO39`, CS `GPIO33`, IRQ `GPIO36`.
* **Feedback**: RGB LED (active-low) on `GPIO4` (R), `GPIO16` (G), `GPIO17` (B); Buzzer PWM on `GPIO26`.

## Architecture

* `uiTask` (pinned to Core 1): LVGL v9.2 UI, HUD bars, pixel-art sprite animations, 5-button bottom action bar (`EAT`, `PLAY`, `SLP`/`WAKE`, `CLN`, `SAVE`), status notices (`SAVED`, `SD ERR`, `GAME OVER`), and RGB LED updates.
* `gameTask` (pinned to Core 0): action queue processing (`EAT`, `PLAY`, `SLP`/`WAKE`, `CLN`, `SAVE`, `RESET`), periodic stat decay, blocking microSD I/O via `sd_save::Manager`, and buzzer feedback.
* `inputTask` (pinned to Core 1): `T_IRQ` interrupt notification + `SPI3_HOST` polling, debouncing, and long-press reset confirmation.
* **Shared `SPI2_HOST` synchronization**: `spi2_mutex` + `flush_done_sem` serialize `esp_lcd` DMA flushes and `sdspi` transfers so they never overlap or corrupt the bus.
* **Touch mapping (`TouchCal`)**: default landscape mapping uses `swap_xy = true`, `inv_x = false`, and `inv_y = false` to match the `320x240` bottom action bar.

## Persistence (microSD Save/Load)

* Save file: `/sdcard/pet_save.bin` (atomic write via `/sdcard/pet_save.tmp` + `rename()`).
* Binary format: versioned header (`magic = "TMG1"`, `version = 1`, `payload_size`, IEEE 802.3 `crc32`) + POD `PersistedPetState`.
* **Boot behavior**: `app_main` attempts to mount the microSD and load `/sdcard/pet_save.bin`. If the card is missing, mount fails, or the file is invalid/corrupted, the firmware cleanly falls back to default `PetState{}` without crashing.
* **Reset behavior**: confirming `RESET` resets `PetState` in memory only. It does **not** automatically overwrite the microSD save until the user taps `SAVE`.
* **UI feedback**: tapping `SAVE` shows `SAVED` (green + high beep) on success or `SD ERR` (red + low beep) on failure for \~1.4 s.

## Building

This project targets `esp32` on **ESP-IDF v6.0.1** and manages `espressif/esp_lcd_ili9341` and `lvgl/lvgl` (`^9.2.0`) through the **ESP-IDF Component Manager**.

### Prerequisites

* ESP-IDF v6.0.1 PowerShell environment (`venv`) activated.
* Network access to `components.espressif.com` when resolving managed dependencies (or a pre-populated `managed_components/` cache).

### Dependency Setup

Ensure `main/idf_component.yml` declares the managed dependencies:

```yaml
dependencies:
  idf:
    version: '>=5.5.0'
  espressif/esp_lcd_ili9341: '*'
  lvgl/lvgl: ^9.2.0
```

If needed, add them via CLI:

```powershell
idf.py add-dependency --component main "espressif/esp_lcd_ili9341"
idf.py add-dependency --component main "lvgl/lvgl^9.2.0"
```

### `menuconfig` / `sdkconfig.defaults` Configuration

Recommended defaults in `sdkconfig.defaults`:

```ini
CONFIG_VFS_SUPPORT_IO=y
CONFIG_FATFS_LFN_NONE=y
CONFIG_FATFS_MAX_LFN=255
CONFIG_ESP_MAIN_TASK_STACK_SIZE=6144
CONFIG_FREERTOS_HZ=1000
```

To review or adjust these settings interactively, run:

```powershell
idf.py menuconfig
```

And check the following paths:

1. **FAT Filesystem support** (`Component config` → `FAT Filesystem support`):
   * **Long filename support**: set to `No long filenames` (`CONFIG_FATFS_LFN_NONE=y`), or `Long filename buffer on stack` if you later use long filenames (the current file names `pet_save.bin` and `pet_save.tmp` are 8.3-compatible).
   * **Max open files**: ensure at least `4` files can be open concurrently.
2. **VFS support** (`Component config` → `Virtual file system`):
   * Enable **VFS standard I/O support** (`CONFIG_VFS_SUPPORT_IO=y`).
3. **ESP System Settings** (`Component config` → `ESP System Settings`):
   * **Main task stack size**: increase to at least `6144` (`CONFIG_ESP_MAIN_TASK_STACK_SIZE=6144`) to safely accommodate SD mounting and initial load during `app_main`.
4. **FreeRTOS** (`Component config` → `FreeRTOS` → `Kernel`):
   * **Tick rate (`Hz`)**: `1000` (`CONFIG_FREERTOS_HZ=1000`) for responsive UI/debounce timings.
5. **LVGL** (`Component config` → `LVGL configuration`):
   * Keep `CONFIG_LV_COLOR_16_SWAP` matching the panel byte order.
   * Ensure `Montserrat 12` (or `14`) and `Montserrat 20` fonts are enabled for the HUD, 5-button labels, and reset title.

### Build, Flash & Monitor

```powershell
idf.py set-target esp32
idf.py build
idf.py flash monitor
```

## Testing the microSD Save/Load Flow

1. **No SD card at boot**: remove the microSD card and boot. Confirm serial log shows `mount failed on /sdcard` and the pet starts cleanly with default `PetState{}`.
2. **Save & restore**: insert a FAT32-formatted microSD card, interact with the pet (`EAT`, `PLAY`, `CLN`), tap **`SAVE`** (expect **`SAVED`** + high beep), reboot, and confirm serial log shows `loaded save age=...` with restored HUD bars.
3. **Save error handling**: eject the card after boot (or test with a wrong `BOARD_SD_CS`) and tap **`SAVE`**. Expect **`SD ERR`** + low beep without freezing `uiTask` or touch input.
4. **Corrupted/deleted save file**: delete or modify bytes in `/sdcard/pet_save.bin` on a PC, reboot, and confirm serial log reports `CRC mismatch` / `fopen` failure with clean fallback to default `PetState{}`.
5. **5-button touch check**: verify `EAT`, `PLAY`, `SLP`/`WAKE`, `CLN`, and `SAVE` all fit across the `320px` bottom bar with no clipping and respond accurately to touch.

## Clean Builds & Troubleshooting

* **`idf.py fullclean` removes `managed_components/`**: after a full clean, run `idf.py reconfigure` or `idf.py build` so the Component Manager restores `espressif/esp_lcd_ili9341` and `lvgl/lvgl`.
* **SD card fails to mount**: double-check `BOARD_SD_CS` in `main/board_config.hpp`, ensure the card is formatted as **FAT32**, and try lowering `BOARD_SD_MAX_FREQ_KHZ` (e.g., to `4000` kHz) if your wiring/revision is noisy.
* **Axis mismatch after hardware/panel changes**: adjust `TouchCal` (`swap_xy`, `inv_x`, `inv_y`, `x_min`, `x_max`, `y_min`, `y_max`) and/or `esp_lcd_panel_swap_xy` / `esp_lcd_panel_mirror` in `main/app_main.cpp`.