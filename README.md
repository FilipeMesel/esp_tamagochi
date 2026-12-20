# esp_tamagochi

A C++ virtual pet firmware for the **ESP32-2432S028R (CYD)** (`320x240`) built with **ESP-IDF v6.0.1**, FreeRTOS tasks, strip-based ping-pong LCD rendering, RGB LED feedback, and PWM buzzer audio.

## Hardware & Pinout (CYD `320x240`)

- **Display (ILI9341 on `SPI2_HOST`)**: MOSI `GPIO13`, MISO `GPIO12`, SCLK `GPIO14`, CS `GPIO15`, DC `GPIO2`, Backlight PWM `GPIO21`.
- **Touch (XPT2046 on `SPI3_HOST`)**: CLK `GPIO25`, MOSI `GPIO32`, MISO `GPIO39`, CS `GPIO33`, IRQ `GPIO36`.
- **Feedback**: RGB LED (active-low) on `GPIO4` (R), `GPIO16` (G), `GPIO17` (B); Buzzer PWM on `GPIO26`.

## Architecture

- `uiTask` (pinned to Core 1): HUD bars, pet animations, button states, and RGB LED status updates.
- `gameTask` (pinned to Core 0): action queue processing (`EAT`, `PLAY`, `SLP`/`WAKE`, `CLN`, `RESET`), periodic stat decay, and audio feedback.
- `inputTask` (pinned to Core 1): `T_IRQ` interrupt notification + SPI polling, debouncing, and long-press reset confirmation.
- **Touch mapping (`TouchCal`)**: default landscape mapping uses `swap_xy = true`, `inv_x = false`, and `inv_y = false` to match the `320x240` bottom action bar (`EAT`, `PLAY`, `SLP`, `CLN`).

## Building

This project targets `esp32` on **ESP-IDF v6.0.1** and manages `espressif/esp_lcd_ili9341` through the **ESP-IDF Component Manager**.

### Prerequisites

- ESP-IDF v6.0.1 PowerShell environment (`venv`) activated
- Network access to `components.espressif.com` when resolving managed dependencies (or a pre-populated `managed_components/` cache)

### Dependency Setup

If `esp_lcd_ili9341` is not yet declared in `main/idf_component.yml`, add it once:

```powershell
idf.py add-dependency --component main "espressif/esp_lcd_ili9341"
```

### Build, Flash & Monitor

```powershell
idf.py set-target esp32
idf.py build
idf.py flash monitor
```

### Clean Builds & Troubleshooting

- **`idf.py fullclean` removes `managed_components/`**: after a full clean, run `idf.py reconfigure` or `idf.py build` so the Component Manager restores `espressif/esp_lcd_ili9341`.
- **`Failed to resolve component 'esp_lcd_ili9341'`**: confirm `espressif/esp_lcd_ili9341` is listed in `main/idf_component.yml` and that your environment can reach the IDF Component Registry.
- **Axis mismatch after hardware/panel changes**: adjust `TouchCal` (`swap_xy`, `inv_x`, `inv_y`, `x_min`, `x_max`, `y_min`, `y_max`) and/or `esp_lcd_panel_swap_xy` / `esp_lcd_panel_mirror` in `main/app_main.cpp`.
