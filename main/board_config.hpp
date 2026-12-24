/**
 * @file board_config.hpp
 * @author Filipe Mesel L. C. Cardoso
 * @brief Board configuration for ESP32-2432S028R (CYD) with shared SPI2 microSD.
 * @version 0.2
 * @date 2026-12-24
 */

#pragma once

#include "driver/gpio.h"
#include "driver/ledc.h"

#define BOARD_SCREEN_WIDTH      320U            /**< Width of the screen */
#define BOARD_SCREEN_HEIGHT     240U            /**< Height of the screen */

#define BOARD_LCD_MOSI          GPIO_NUM_13     /**< Master Out Slave In for LCD */
#define BOARD_LCD_MISO          GPIO_NUM_12     /**< Master In Slave Out for LCD */
#define BOARD_LCD_SCLK          GPIO_NUM_14     /**< Serial Clock for LCD */
#define BOARD_LCD_CS            GPIO_NUM_15     /**< Chip Select for LCD */
#define BOARD_LCD_DC            GPIO_NUM_2      /**< Data/Command for LCD */
#define BOARD_LCD_BL            GPIO_NUM_21     /**< Backlight for LCD */

// PREMISSA DE REVISAO: conferir SD_CS na placa CYD (ex.: GPIO5; algumas revisoes nao populam/roteiam)
#define BOARD_SD_HOST           SPI3_HOST
#define BOARD_SD_MOSI           GPIO_NUM_23
#define BOARD_SD_MISO           GPIO_NUM_19
#define BOARD_SD_SCLK           GPIO_NUM_18
#define BOARD_SD_CS             GPIO_NUM_5
#define BOARD_SD_MAX_FREQ_KHZ   10000

#define BOARD_TOUCH_CLK         GPIO_NUM_25     /**< Clock for Touch Controller */
#define BOARD_TOUCH_MOSI        GPIO_NUM_32     /**< Master Out Slave In for Touch Controller */
#define BOARD_TOUCH_MISO        GPIO_NUM_39     /**< Master In Slave Out for Touch Controller */
#define BOARD_TOUCH_CS          GPIO_NUM_33     /**< Chip Select for Touch Controller */
#define BOARD_TOUCH_IRQ         GPIO_NUM_36     /**< Interrupt Request for Touch Controller */

#define BOARD_LED_R             GPIO_NUM_4      /**< Red LED pin */
#define BOARD_LED_G             GPIO_NUM_16     /**< Green LED pin */
#define BOARD_LED_B             GPIO_NUM_17     /**< Blue LED pin */

#define BOARD_AUDIO_PIN         GPIO_NUM_26     /**< Audio output pin */
