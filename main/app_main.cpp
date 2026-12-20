#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

#include "board_config.hpp"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace {

constexpr const char* kTag = "CYD_TAMA";

// ================= Pinout ESP32-2432S028R (CYD) =================
constexpr uint16_t kScreenW = BOARD_SCREEN_WIDTH;
constexpr uint16_t kScreenH = BOARD_SCREEN_HEIGHT;

constexpr gpio_num_t kLcdMosi = BOARD_LCD_MOSI;
constexpr gpio_num_t kLcdMiso = BOARD_LCD_MISO;
constexpr gpio_num_t kLcdSclk = BOARD_LCD_SCLK;
constexpr gpio_num_t kLcdCs   = BOARD_LCD_CS;
constexpr gpio_num_t kLcdDc   = BOARD_LCD_DC;
constexpr gpio_num_t kLcdBl   = BOARD_LCD_BL;

constexpr gpio_num_t kTouchClk  = BOARD_TOUCH_CLK;
constexpr gpio_num_t kTouchMosi = BOARD_TOUCH_MOSI;
constexpr gpio_num_t kTouchMiso = BOARD_TOUCH_MISO;
constexpr gpio_num_t kTouchCs   = BOARD_TOUCH_CS;
constexpr gpio_num_t kTouchIrq  = BOARD_TOUCH_IRQ;

constexpr gpio_num_t kLedR = BOARD_LED_R;   /**< Active in low level */
constexpr gpio_num_t kLedG = BOARD_LED_G;   /**< Active in low level */
constexpr gpio_num_t kLedB = BOARD_LED_B;   /**< Active in low level */

constexpr gpio_num_t kAudioPin = BOARD_AUDIO_PIN;

/**
 * @brief Converts RGB888 values to RGB565 format.
 * 
 * @param r Red component (0-255)
 * @param g Green component (0-255)
 * @param b Blue component (0-255)
 * @return constexpr uint16_t 
 */
constexpr uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) noexcept {
    return static_cast<uint16_t>(((r & 0xF8U) << 8) |
                                  ((g & 0xFCU) << 3) |
                                  (b >> 3));
}

// ================= Tipos do Jogo =================

/**
 * @brief Represents the possible actions the pet can take.
 * 
 */
enum class Action : uint8_t {
    None = 0,
    Feed,        /**< Feed the pet */
    Play,        /**< Play with the pet */
    ToggleSleep, /**< Toggle the pet's sleep state */
    Clean,       /**< Clean the pet */
    Reset        /**< Reset the game */
};

/**
 * @brief Represents the mood of the pet.
 * 
 */
enum class Mood : uint8_t {
    Happy = 0,                  /**< The pet is happy */
    Hungry,                     /**< The pet is hungry */
    Tired,                      /**< The pet is tired */
    Dirty,                      /**< The pet is dirty */
    Sick,                       /**< The pet is sick */
    Sleeping,                   /**< The pet is sleeping */
    GameOver                    /**< The game is over */
};

/**
 * @brief Represents the state of the pet.
 * 
 */
struct PetState {
    uint8_t hunger = 80;            /**< Hunger level of the pet */
    uint8_t happiness = 80;         /**< Happiness level of the pet */
    uint8_t energy = 85;            /**< Energy level of the pet */
    uint8_t hygiene = 85;           /**< Hygiene level of the pet */
    uint8_t health = 100;           /**< Health level of the pet */
    uint32_t age_sec = 0;           /**< Age of the pet in seconds */
    bool sleeping = false;          /**< Indicates if the pet is sleeping */
    bool alive = true;              /**< Indicates if the pet is alive */
};

/**
 * @brief Represents the calibration data for the touch screen.
 * 
 */
struct TouchCal {
    int32_t x_min = 310;            /**< Minimum X value for touch calibration */
    int32_t x_max = 3840;           /**< Maximum X value for touch calibration */
    int32_t y_min = 260;            /**< Minimum Y value for touch calibration */
    int32_t y_max = 3820;           /**< Maximum Y value for touch calibration */
    bool swap_xy = true;            /**< Indicates if X and Y coordinates should be swapped */
    bool inv_x = false;             /**< Indicates if X coordinates should be inverted */
    bool inv_y = false;             /**< Indicates if Y coordinates should be inverted */
};

/**
 * @brief Represents a rectangle in the coordinate system.
 * 
 */
struct Rect {
    uint16_t x0;                    /**< X coordinate of the top-left corner */
    uint16_t y0;                    /**< Y coordinate of the top-left corner */
    uint16_t x1;                    /**< X coordinate of the bottom-right corner */
    uint16_t y1;                    /**< Y coordinate of the bottom-right corner */
};

/**
 * @brief Represents a button in the UI.
 * 
 */
struct Button {
    Rect bounds;                    /**< Bounds of the button */
    Action action;                  /**< Action associated with the button */
    const char* label;              /**< Label for the button */
    uint16_t color;                 /**< Color of the button */
};

/**
 * @brief Returns the name of the action as a string.
 * @param a The action for which to get the name.
 * @return The name of the action.
 */
const char* actionName(Action a) noexcept {
    switch (a) {
        case Action::Feed:        return "EAT";     /**< Returns the name of the Feed action */
        case Action::Play:        return "PLAY";    /**< Returns the name of the Play action */
        case Action::ToggleSleep: return "SLP";     /**< Returns the name of the ToggleSleep action */
        case Action::Clean:       return "CLN";     /**< Returns the name of the Clean action */
        case Action::Reset:       return "RESET";   /**< Returns the name of the Reset action */
        default:                  return "NONE";    /**< Returns the name of the None action */
    }
}

// ================= Static Global Context =================

/**
 * @brief Global application context containing the state of the pet, touch calibration, and UI elements.
 * 
 */
struct App {
    esp_lcd_panel_io_handle_t io = nullptr;     /**< Handle for the LCD panel I/O */
    esp_lcd_panel_handle_t panel = nullptr;     /**< Handle for the LCD panel */
    spi_device_handle_t touch_spi = nullptr;    /**< Handle for the touch SPI device */

    SemaphoreHandle_t state_mutex = nullptr;        /**< Semaphore for synchronizing access to the application state */
    SemaphoreHandle_t lcd_done_sem = nullptr;       /**< Semaphore for signaling completion of LCD operations */
    QueueHandle_t action_queue = nullptr;           /**< Queue for handling incoming actions */
    TaskHandle_t input_task = nullptr;              /**< Handle for the input processing task */

    PetState pet{};                                 /**< State of the pet */
    TouchCal cal{};                                 /**< Calibration data for the touch screen */

    Action active_reaction = Action::None;          /**< Currently active reaction of the pet */
    TickType_t reaction_until = 0;                  /**< Time until the current reaction expires */
    int pressed_btn = -1;                           /**< Index of the currently pressed button */
    TickType_t pressed_until = 0;                   /**< Time until the current button press expires */
    bool confirm_reset = false;                     /**< Flag indicating if the reset confirmation dialog is active */
    volatile bool ui_dirty = true;                  /**< Flag indicating if the UI needs to be updated */

    static constexpr size_t kStripLines = 24U;                                                  /**< Number of lines to draw in each strip for the LCD */
    static constexpr size_t kStripPixels = static_cast<size_t>(kScreenW) * kStripLines;         /**< Number of pixels in each strip for the LCD */
    alignas(16) uint16_t strip_buf[2][kStripPixels]{};                                          /**< Buffer for storing pixel data for each strip */
    uint8_t buf_idx = 0;

    //---------------------------
    // 4 buttons at the bottom of the 320x240 screen (y: 182..234)
    //---------------------------
    std::array<Button, 4> buttons{{
        {{  8, 182,  82, 234}, Action::Feed,        "EAT",  rgb565(225, 120,  35)},
        {{ 86, 182, 158, 234}, Action::Play,        "PLAY", rgb565( 45, 150, 235)},
        {{162, 182, 234, 234}, Action::ToggleSleep, "SLP",  rgb565(120,  85, 215)},
        {{238, 182, 312, 234}, Action::Clean,       "CLN",  rgb565( 40, 185, 110)},
    }};
};

App g_app;

/**
 * @brief Callback function for handling color transformation completion events
 * 
 * @param user_ctx User context pointer
 * @return true if the event was handled successfully, false otherwise
 */
bool IRAM_ATTR onColorTransDone(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t*, void* user_ctx) {
    auto* sem = static_cast<SemaphoreHandle_t>(user_ctx);
    BaseType_t hp = pdFALSE;
    if (sem) {
        xSemaphoreGiveFromISR(sem, &hp);
    }
    return hp == pdTRUE;
}

// ================= Draw Directly in Strips (Ping-Pong, Zero Heap) =================
/**
 * @brief Fills a rectangle on the screen with a solid color
 * 
 * @param x0 X-coordinate of the top-left corner
 * @param y0 Y-coordinate of the top-left corner
 * @param x1 X-coordinate of the bottom-right corner
 * @param y1 Y-coordinate of the bottom-right corner
 * @param color The color to fill the rectangle with
 */
void fillRect(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint16_t color) {
    if (!g_app.panel) return;
    if (x0 >= kScreenW || y0 >= kScreenH) return;
    x1 = std::min<uint16_t>(x1, kScreenW);
    y1 = std::min<uint16_t>(y1, kScreenH);
    if (x1 <= x0 || y1 <= y0) return;

    const uint16_t w = static_cast<uint16_t>(x1 - x0);
    const uint16_t max_rows = static_cast<uint16_t>(App::kStripPixels / w);
    if (max_rows == 0) return;

    uint16_t cur_y = y0;
    while (cur_y < y1) {
        const uint16_t chunk_h = std::min<uint16_t>(max_rows, static_cast<uint16_t>(y1 - cur_y));
        uint16_t* dst = g_app.strip_buf[g_app.buf_idx];
        g_app.buf_idx ^= 1U;

        std::fill_n(dst, static_cast<size_t>(w) * chunk_h, color);

        if (g_app.lcd_done_sem) {
            xSemaphoreTake(g_app.lcd_done_sem, portMAX_DELAY);
        }
        esp_lcd_panel_draw_bitmap(g_app.panel, x0, cur_y,
                                    static_cast<uint16_t>(x0 + w),
                                    static_cast<uint16_t>(cur_y + chunk_h),
                                    dst);
        cur_y = static_cast<uint16_t>(cur_y + chunk_h);
    }
}

/**
 * @brief Returns the bitmap data for a character
 * 
 * @param c The character for which to retrieve bitmap data
 * @return constexpr std::array<uint8_t, 5> The bitmap data for the character
 */
constexpr std::array<uint8_t, 5> glyph(char c) noexcept {
    switch (c) {
        case 'A': return {0x7E, 0x11, 0x11, 0x11, 0x7E};
        case 'C': return {0x3C, 0x42, 0x42, 0x42, 0x24};
        case 'E': return {0x7F, 0x49, 0x49, 0x49, 0x41};
        case 'F': return {0x7F, 0x09, 0x09, 0x09, 0x01};
        case 'G': return {0x3E, 0x41, 0x49, 0x49, 0x7A};
        case 'H': return {0x7F, 0x08, 0x08, 0x08, 0x7F};
        case 'I': return {0x00, 0x42, 0x7F, 0x42, 0x00};
        case 'K': return {0x7F, 0x08, 0x14, 0x22, 0x41};
        case 'L': return {0x7F, 0x40, 0x40, 0x40, 0x40};
        case 'M': return {0x7F, 0x02, 0x0C, 0x02, 0x7F};
        case 'N': return {0x7F, 0x04, 0x08, 0x10, 0x7F};
        case 'O': return {0x3E, 0x41, 0x41, 0x41, 0x3E};
        case 'P': return {0x7F, 0x11, 0x11, 0x11, 0x0E};
        case 'R': return {0x7F, 0x11, 0x19, 0x25, 0x42};
        case 'S': return {0x46, 0x49, 0x49, 0x49, 0x31};
        case 'T': return {0x01, 0x01, 0x7F, 0x01, 0x01};
        case 'U': return {0x3F, 0x40, 0x40, 0x40, 0x3F};
        case 'V': return {0x1F, 0x20, 0x40, 0x20, 0x1F};
        case 'W': return {0x7F, 0x20, 0x18, 0x20, 0x7F};
        case 'X': return {0x63, 0x14, 0x08, 0x14, 0x63};
        case 'Y': return {0x07, 0x08, 0x70, 0x08, 0x07};
        case '?': return {0x02, 0x01, 0x51, 0x09, 0x06};
        default:  return {0x00, 0x00, 0x00, 0x00, 0x00};
    }
}

/**
 * @brief Draws text on the screen
 * 
 * @param x X-coordinate of the top-left corner
 * @param y Y-coordinate of the top-left corner
 * @param s The string to draw
 * @param fg Foreground color
 * @param bg Background color
 * @param scale Text scale factor
 */
void drawText(uint16_t x, uint16_t y, const char* s, uint16_t fg, uint16_t bg, uint8_t scale = 1) {
    if (!s) return;
    if (scale == 0) scale = 1;
    uint16_t cx = x;
    for (const char* p = s; *p; ++p) {
        if (cx + 5U * scale > kScreenW) break;
        const auto g = glyph(*p);
        fillRect(cx, y, static_cast<uint16_t>(cx + 5U * scale), static_cast<uint16_t>(y + 7U * scale), bg);
        for (uint8_t col = 0; col < 5; ++col) {
            for (uint8_t row = 0; row < 7; ++row) {
                if (g[col] & (1U << row)) {
                    const uint16_t px = static_cast<uint16_t>(cx + col * scale);
                    const uint16_t py = static_cast<uint16_t>(y + row * scale);
                    fillRect(px, py, static_cast<uint16_t>(px + scale), static_cast<uint16_t>(py + scale), fg);
                }
            }
        }
        cx = static_cast<uint16_t>(cx + 6U * scale);
    }
}

// ================= Feedback (LED RGB + Buzzer) =================
/**
 * @brief Sets the RGB LED color
 * 
 * @param r Red component (true for on, false for off)
 * @param g Green component (true for on, false for off)
 * @param b Blue component (true for on, false for off)
 */
void setLedRgb(bool r, bool g, bool b) {
    gpio_set_level(kLedR, r ? 0 : 1);
    gpio_set_level(kLedG, g ? 0 : 1);
    gpio_set_level(kLedB, b ? 0 : 1);
}

/**
 * @brief Triggers a beep sound
 * 
 * @param freq_hz Frequency of the beep sound in Hz
 * @param ms Duration of the beep sound in milliseconds
 */
void beep(uint32_t freq_hz, uint32_t ms) {
    ledc_set_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_1, freq_hz);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, 128);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1);
    vTaskDelay(pdMS_TO_TICKS(ms));
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1);
}

// ================= Game Logic (No NVS) =================
/**
 * @brief Calculates the mood of the pet based on its state
 * 
 * @param p The pet's current state
 * @return The calculated mood
 */
Mood calcMood(const PetState& p) noexcept {
    if (!p.alive || p.health == 0) return Mood::GameOver;
    if (p.sleeping) return Mood::Sleeping;
    if (p.health < 35) return Mood::Sick;
    if (p.hunger < 30) return Mood::Hungry;
    if (p.energy < 25) return Mood::Tired;
    if (p.hygiene < 30) return Mood::Dirty;
    return Mood::Happy;
}

/**
 * @brief Clamps a value between 0 and 100
 * 
 * @param v The value to clamp
 * @return The clamped value
 */
uint8_t clamp100(int v) noexcept {
    return static_cast<uint8_t>(std::clamp(v, 0, 100));
}

/**
 * @brief Applies an action to the pet
 * 
 * @param p The pet's current state
 * @param act The action to apply
 * @return true if the action was applied successfully, false otherwise
 */
bool applyAction(PetState& p, Action act) noexcept {
    if (act == Action::Reset) {
        p = PetState{};
        return true;
    }
    if (!p.alive) return false;

    switch (act) {
        case Action::Feed:
            if (p.sleeping) return false;
            p.hunger = clamp100(p.hunger + 25);
            p.energy = clamp100(p.energy + 4);
            p.hygiene = clamp100(p.hygiene - 4);
            return true;
        case Action::Play:
            if (p.sleeping || p.energy < 10) return false;
            p.happiness = clamp100(p.happiness + 25);
            p.energy = clamp100(p.energy - 14);
            p.hunger = clamp100(p.hunger - 8);
            return true;
        case Action::ToggleSleep:
            p.sleeping = !p.sleeping;
            return true;
        case Action::Clean:
            p.hygiene = clamp100(p.hygiene + 35);
            p.happiness = clamp100(p.happiness + 5);
            return true;
        default:
            return false;
    }
}

/**
 * @brief Updates the pet's state each game tick
 * 
 * @param p The pet's current state
 */
void tickPet(PetState& p) noexcept {
    p.age_sec += 1U;
    if (!p.alive) return;

    if (p.sleeping) {
        p.energy = clamp100(p.energy + 2);
        p.hunger = clamp100(p.hunger - 1);
    } else if ((p.age_sec % 4U) == 0U) {
        p.hunger = clamp100(p.hunger - 2);
        p.happiness = clamp100(p.happiness - 2);
        p.hygiene = clamp100(p.hygiene - 1);
        p.energy = clamp100(p.energy - 1);
    }

    if (p.hunger == 0 || p.hygiene == 0) {
        p.health = clamp100(static_cast<int>(p.health) - 3);
    } else if (p.hunger > 40 && p.hygiene > 40 && (p.age_sec % 5U) == 0U) {
        p.health = clamp100(p.health + 1);
    }

    if (p.health == 0) {
        p.alive = false;
        p.sleeping = false;
    }
}

// ================= Rendering (320x240) =================
/**
 * @brief Draws a status bar
 * 
 * @param x X-coordinate of the top-left corner
 * @param y Y-coordinate of the top-left corner
 * @param w Width of the bar
 * @param tag Label for the bar
 * @param pct Percentage to fill the bar
 * @param col Color of the filled portion
 */
void drawBar(uint16_t x, uint16_t y, uint16_t w, const char* tag, uint8_t pct, uint16_t col) {
    drawText(x, static_cast<uint16_t>(y + 3), tag, rgb565(220, 225, 235), rgb565(18, 20, 28), 1);
    const uint16_t bx = static_cast<uint16_t>(x + 24);
    const uint16_t bw = static_cast<uint16_t>(w - 24);
    fillRect(bx, y, static_cast<uint16_t>(bx + bw), static_cast<uint16_t>(y + 13), rgb565(50, 56, 70));
    const uint16_t fw = static_cast<uint16_t>((static_cast<uint32_t>(bw - 4) * std::min<uint8_t>(pct, 100)) / 100U);
    if (fw > 0) {
        fillRect(static_cast<uint16_t>(bx + 2), static_cast<uint16_t>(y + 2),
                 static_cast<uint16_t>(bx + 2 + fw), static_cast<uint16_t>(y + 11), col);
    }
}

/**
 * @brief Draws the heads-up display (HUD)
 * 
 * @param p The pet's current state
 */
void drawHud(const PetState& p) {
    fillRect(0, 0, kScreenW, 56, rgb565(18, 20, 28));
    drawBar(  8,  8, 150, "FOM", p.hunger,    rgb565(240, 130,  40));
    drawBar(164,  8, 148, "FEL", p.happiness, rgb565(245, 210,  50));
    drawBar(  8, 26, 150, "ENE", p.energy,    rgb565( 60, 175, 245));
    drawBar(164, 26, 148, "HIG", p.hygiene,   rgb565( 65, 210, 120));
    drawBar(  8, 43, 304, "SAU", p.health,    rgb565(230,  70, 100));
}

/**
 * @brief Draws the pet on the screen
 * 
 * @param p The pet's current state
 * @param reaction The action to display
 * @param alt Alternate sprite variant
 */
void drawPet(const PetState& p, Action reaction, bool alt) {
    const Mood mood = calcMood(p);
    const bool sleeping = p.sleeping || mood == Mood::Sleeping;
    const uint16_t bg = sleeping ? rgb565(12, 16, 36) : rgb565(24, 28, 38);
    const uint16_t body = (mood == Mood::Sick || mood == Mood::GameOver)
        ? rgb565(140, 195, 110) : rgb565(255, 214, 70);

    fillRect(0, 56, kScreenW, 178, bg);

    int ox = 0;
    int by = alt ? 4 : 0;
    if (sleeping) {
        by = alt ? 2 : 0;
    } else if (reaction == Action::Play) {
        ox = alt ? 22 : -22;
        by = alt ? 8 : 0;
    } else if (reaction == Action::Clean) {
        ox = alt ? -10 : 10;
        by = alt ? 4 : 1;
    }

    const int cx = std::clamp(160 + ox, 72, 248);
    const int cy = 116 + by;

    fillRect(static_cast<uint16_t>(cx - 38), static_cast<uint16_t>(cy - 32),
             static_cast<uint16_t>(cx + 38), static_cast<uint16_t>(cy + 32), body);

    const uint16_t eye = rgb565(20, 20, 25);
    if (sleeping) {
        fillRect(static_cast<uint16_t>(cx - 22), static_cast<uint16_t>(cy - 2),
                 static_cast<uint16_t>(cx - 8),  static_cast<uint16_t>(cy + 2), eye);
        fillRect(static_cast<uint16_t>(cx + 8),  static_cast<uint16_t>(cy - 2),
                 static_cast<uint16_t>(cx + 22), static_cast<uint16_t>(cy + 2), eye);
    } else {
        fillRect(static_cast<uint16_t>(cx - 20), static_cast<uint16_t>(cy - 12),
                 static_cast<uint16_t>(cx - 8),  static_cast<uint16_t>(cy + 4), eye);
        fillRect(static_cast<uint16_t>(cx + 8),  static_cast<uint16_t>(cy - 12),
                 static_cast<uint16_t>(cx + 20), static_cast<uint16_t>(cy + 4), eye);
    }

    if (reaction == Action::Feed && !sleeping) {
        const uint16_t mh = alt ? 14U : 6U;
        fillRect(static_cast<uint16_t>(cx - 10), static_cast<uint16_t>(cy + 10),
                 static_cast<uint16_t>(cx + 10), static_cast<uint16_t>(cy + 10 + mh), rgb565(190, 50, 70));
        fillRect(static_cast<uint16_t>(cx - 26), 158, static_cast<uint16_t>(cx + 26), 172, rgb565(215, 220, 230));
        fillRect(static_cast<uint16_t>(cx - 16), 150, static_cast<uint16_t>(cx + 16), 159, rgb565(245, 145, 45));
    } else if (reaction == Action::Play && !sleeping) {
        fillRect(static_cast<uint16_t>(cx - 18), static_cast<uint16_t>(cy + 14),
                 static_cast<uint16_t>(cx + 18), static_cast<uint16_t>(cy + 20), rgb565(230, 70, 95));
        const uint16_t sy = alt ? 68U : 84U;
        fillRect(36, sy, 50, static_cast<uint16_t>(sy + 14), rgb565(255, 235, 80));
        fillRect(270, sy, 284, static_cast<uint16_t>(sy + 14), rgb565(255, 235, 80));
    } else if (reaction == Action::Clean && !sleeping) {
        fillRect(static_cast<uint16_t>(cx - 10), static_cast<uint16_t>(cy + 14),
                 static_cast<uint16_t>(cx + 10), static_cast<uint16_t>(cy + 20), rgb565(190, 50, 70));
        const uint16_t by_b = alt ? 72U : 90U;
        fillRect(static_cast<uint16_t>(cx - 60), by_b, static_cast<uint16_t>(cx - 44), static_cast<uint16_t>(by_b + 14), rgb565(90, 220, 255));
        fillRect(static_cast<uint16_t>(cx + 44), static_cast<uint16_t>(by_b + 10), static_cast<uint16_t>(cx + 60), static_cast<uint16_t>(by_b + 24), rgb565(90, 220, 255));
    } else {
        const uint16_t mouth = (mood == Mood::GameOver) ? rgb565(215, 60, 60) : rgb565(190, 50, 70);
        fillRect(static_cast<uint16_t>(cx - 10), static_cast<uint16_t>(cy + 14),
                 static_cast<uint16_t>(cx + 10), static_cast<uint16_t>(cy + 20), mouth);
    }

    if (sleeping || reaction == Action::ToggleSleep) {
        const uint16_t zy = alt ? 66U : 80U;
        fillRect(static_cast<uint16_t>(cx + 48), zy, static_cast<uint16_t>(cx + 66), static_cast<uint16_t>(zy + 5), rgb565(180, 215, 255));
        fillRect(static_cast<uint16_t>(cx + 48), zy + 11, static_cast<uint16_t>(cx + 66), static_cast<uint16_t>(zy + 16), rgb565(180, 215, 255));
    }

    if (!p.alive) {
        drawText(94, 66, "GAME OVER", rgb565(255, 90, 90), bg, 2);
    }
}

/**
 * @brief Draws the on-screen buttons
 * 
 * @param pet The pet's current state
 * @param pressed_btn The index of the currently pressed button
 * @param confirm_reset Whether to display the reset confirmation dialog
 */
void drawButtons(const PetState& pet, int pressed_btn, bool confirm_reset) {
    if (confirm_reset) {
        fillRect(0, 0, kScreenW, kScreenH, rgb565(30, 12, 16));
        drawText(68, 44, "RESET PET?", rgb565(255, 220, 80), rgb565(30, 12, 16), 3);
        fillRect(24, 118, 150, 198, rgb565(70, 130, 90));
        drawText(48, 150, "VOLTAR", rgb565(255, 255, 255), rgb565(70, 130, 90), 2);
        fillRect(170, 118, 296, 198, rgb565(210, 50, 50));
        drawText(202, 150, "RESET", rgb565(255, 255, 255), rgb565(210, 50, 50), 2);
        return;
    }

    fillRect(0, 178, kScreenW, kScreenH, rgb565(14, 16, 22));
    for (size_t i = 0; i < g_app.buttons.size(); ++i) {
        const auto& b = g_app.buttons[i];
        const bool is_pressed = (pressed_btn == static_cast<int>(i));
        const uint16_t bg = is_pressed ? rgb565(250, 250, 255) : b.color;
        const uint16_t fg = is_pressed ? rgb565(15, 18, 26) : rgb565(255, 255, 255);

        fillRect(b.bounds.x0, b.bounds.y0, b.bounds.x1, b.bounds.y1, rgb565(225, 230, 240));
        fillRect(static_cast<uint16_t>(b.bounds.x0 + 2), static_cast<uint16_t>(b.bounds.y0 + 2),
                 static_cast<uint16_t>(b.bounds.x1 - 2), static_cast<uint16_t>(b.bounds.y1 - 2), bg);

        const char* lbl = (b.action == Action::ToggleSleep && pet.sleeping) ? "WAKE" : b.label;
        const uint16_t mid_x = static_cast<uint16_t>((b.bounds.x0 + b.bounds.x1) / 2);
        const uint16_t tx = static_cast<uint16_t>(mid_x - (std::strlen(lbl) * 12U) / 2U);
        drawText(tx, static_cast<uint16_t>(b.bounds.y0 + 20), lbl, fg, bg, 2);
    }
}

// ================= Touch XPT2046 =================
/**
 * @brief Interrupt service routine for touch events
 * 
 * @param arg Pointer to the task handle
 */
void IRAM_ATTR touchIsr(void* arg) {
    auto* th = static_cast<TaskHandle_t>(arg);
    BaseType_t hp = pdFALSE;
    vTaskNotifyGiveFromISR(th, &hp);
    if (hp == pdTRUE) portYIELD_FROM_ISR();
}

/**
 * @brief Reads a command from the touch screen
 * 
 * @param cmd The command to read
 * @return uint16_t The result of the read operation
 */
uint16_t readTouchCmd(uint8_t cmd) {
    uint8_t tx[3] = {cmd, 0, 0};
    uint8_t rx[3] = {0, 0, 0};
    spi_transaction_t t{};
    t.length = 24;
    t.tx_buffer = tx;
    t.rx_buffer = rx;
    if (spi_device_polling_transmit(g_app.touch_spi, &t) != ESP_OK) return 0;
    return static_cast<uint16_t>(((rx[1] << 8) | rx[2]) >> 3);
}

/**
 * @brief Reads the touch position with debouncing and filtering
 * 
 * In readTouchPx(), the function reads the touch position from the touch screen controller. 
 * It performs multiple readings to filter out noise and ensure a valid touch position is obtained. 
 * The function checks if the touch interrupt pin is active, and if so, it reads the raw X and Y 
 * coordinates multiple times. Valid readings are stored, sorted, and the median value is calculated 
 * to reduce the effect of outliers. The final touch coordinates are then scaled and adjusted based on 
 * the calibration settings before being returned.
 * 
 * @param out_x output parameter for the X-coordinate of the touch position
 * @param out_y output parameter for the Y-coordinate of the touch position
 * @return true if a valid touch position is obtained
 * @return false if no valid touch position is obtained
 */
bool readTouchPx(uint16_t& out_x, uint16_t& out_y) {
    if (gpio_get_level(kTouchIrq) != 0) return false;

    std::array<uint16_t, 3> xs{};
    std::array<uint16_t, 3> ys{};
    int valid = 0;

    for (int i = 0; i < 3; ++i) {
        const uint16_t raw_y = readTouchCmd(0x90U);
        const uint16_t raw_x = readTouchCmd(0xD0U);
        if (raw_x > 40U && raw_x < 4080U && raw_y > 40U && raw_y < 4080U) {
            xs[valid] = raw_x;
            ys[valid] = raw_y;
            ++valid;
        }
    }
    if (valid == 0) return false;

    std::sort(xs.begin(), xs.begin() + valid);
    std::sort(ys.begin(), ys.begin() + valid);
    int32_t rx = xs[valid / 2];
    int32_t ry = ys[valid / 2];

    if (g_app.cal.swap_xy) std::swap(rx, ry);
    const int32_t dx = std::max<int32_t>(1, g_app.cal.x_max - g_app.cal.x_min);
    const int32_t dy = std::max<int32_t>(1, g_app.cal.y_max - g_app.cal.y_min);

    int32_t px = ((rx - g_app.cal.x_min) * static_cast<int32_t>(kScreenW)) / dx;
    int32_t py = ((ry - g_app.cal.y_min) * static_cast<int32_t>(kScreenH)) / dy;
    if (g_app.cal.inv_x) px = static_cast<int32_t>(kScreenW) - px;
    if (g_app.cal.inv_y) py = static_cast<int32_t>(kScreenH) - py;

    out_x = static_cast<uint16_t>(std::clamp<int32_t>(px, 0, kScreenW - 1));
    out_y = static_cast<uint16_t>(std::clamp<int32_t>(py, 0, kScreenH - 1));
    return true;
}

// ================= Tasks FreeRTOS =================
/**
 * @brief Input task for handling touch input
 * 
 * @param arg 
 */
void inputTask(void* arg) {
    (void)arg;
    TickType_t press_start = 0;
    TickType_t last_fire = 0;
    bool down = false;
    bool long_fired = false;
    uint8_t release_cnt = 0;
    uint16_t last_x = 0, last_y = 0;

    for (;;) {
        ulTaskNotifyTake(pdTRUE, down ? pdMS_TO_TICKS(8) : portMAX_DELAY);

        uint16_t x = 0, y = 0;
        const bool active = readTouchPx(x, y);
        const TickType_t now = xTaskGetTickCount();

        if (active) {
            release_cnt = 0;
            last_x = x;
            last_y = y;

            if (!down) {
                down = true;
                long_fired = false;
                press_start = now;

                if ((now - last_fire) >= pdMS_TO_TICKS(180)) {
                    Action act = Action::None;
                    if (xSemaphoreTake(g_app.state_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
                        if (g_app.confirm_reset) {
                            g_app.confirm_reset = false;
                            if (x >= 170U && x <= 296U && y >= 118U && y <= 198U) {
                                act = Action::Reset;
                            }
                            g_app.ui_dirty = true;
                        } else {
                            for (size_t i = 0; i < g_app.buttons.size(); ++i) {
                                const auto& r = g_app.buttons[i].bounds;
                                if (x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1) {
                                    act = g_app.buttons[i].action;
                                    g_app.pressed_btn = static_cast<int>(i);
                                    g_app.pressed_until = now + pdMS_TO_TICKS(180);
                                    g_app.ui_dirty = true;
                                    break;
                                }
                            }
                        }
                        xSemaphoreGive(g_app.state_mutex);
                    }
                    if (act != Action::None) {
                        last_fire = now;
                        ESP_LOGI(kTag, "touch (%u,%u) -> %s", x, y, actionName(act));
                        xQueueSend(g_app.action_queue, &act, 0);
                    }
                }
            } else if (!long_fired && (now - press_start) >= pdMS_TO_TICKS(850)) {
                long_fired = true;
                if (xSemaphoreTake(g_app.state_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
                    g_app.confirm_reset = !g_app.confirm_reset;
                    g_app.ui_dirty = true;
                    xSemaphoreGive(g_app.state_mutex);
                }
            }
        } else if (down) {
            if (++release_cnt >= 2U) {
                down = false;
                release_cnt = 0;
                (void)last_x;
                (void)last_y;
            }
        }
    }
}

/**
 * @brief Game task for handling game logic
 * 
 * @param arg 
 */
void gameTask(void* arg) {
    (void)arg;
    Action act = Action::None;
    uint32_t tick_div = 0;

    for (;;) {
        if (xQueueReceive(g_app.action_queue, &act, pdMS_TO_TICKS(250)) == pdTRUE) {
            bool ok = false;
            const TickType_t now = xTaskGetTickCount();
            if (xSemaphoreTake(g_app.state_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                ok = applyAction(g_app.pet, act);
                if (ok) {
                    g_app.active_reaction = act;
                    g_app.reaction_until = now + pdMS_TO_TICKS(1400);
                    g_app.ui_dirty = true;
                }
                xSemaphoreGive(g_app.state_mutex);
            }
            ESP_LOGI(kTag, "act=%u (%s) ok=%d",
                     static_cast<unsigned>(act), actionName(act), ok ? 1 : 0);
            if (ok) beep(act == Action::ToggleSleep ? 520 : 1200, 35);
        } else if (++tick_div >= 4U) {
            tick_div = 0;
            if (xSemaphoreTake(g_app.state_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                tickPet(g_app.pet);
                g_app.ui_dirty = true;
                xSemaphoreGive(g_app.state_mutex);
            }
        }
    }
}

/**
 * @brief UI task for handling display updates
 * 
 * @param arg 
 */
void uiTask(void* arg) {
    (void)arg;
    bool alt = false;
    bool last_confirm = false;
    uint8_t anim_div = 0;

    for (;;) {
        PetState pet{};
        Action reaction = Action::None;
        int pressed_btn = -1;
        bool confirm_reset = false;
        bool should_draw = false;
        const TickType_t now = xTaskGetTickCount();

        if (xSemaphoreTake(g_app.state_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (g_app.active_reaction != Action::None && now >= g_app.reaction_until) {
                g_app.active_reaction = Action::None;
                g_app.ui_dirty = true;
            }
            if (g_app.pressed_btn >= 0 && now >= g_app.pressed_until) {
                g_app.pressed_btn = -1;
                g_app.ui_dirty = true;
            }
            if (++anim_div >= 3U) {
                anim_div = 0;
                alt = !alt;
                g_app.ui_dirty = true;
            }
            should_draw = g_app.ui_dirty;
            g_app.ui_dirty = false;
            pet = g_app.pet;
            reaction = g_app.active_reaction;
            pressed_btn = g_app.pressed_btn;
            confirm_reset = g_app.confirm_reset;
            xSemaphoreGive(g_app.state_mutex);
        }

        if (should_draw) {
            if (confirm_reset != last_confirm) {
                fillRect(0, 0, kScreenW, kScreenH, rgb565(14, 16, 22));
                last_confirm = confirm_reset;
            }

            drawButtons(pet, pressed_btn, confirm_reset);
            if (!confirm_reset) {
                drawHud(pet);
                drawPet(pet, reaction, alt);

                if (!pet.alive) {
                    setLedRgb(true, false, false);
                } else if (pet.sleeping) {
                    setLedRgb(false, false, true);
                } else {
                    setLedRgb(false, true, false);
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(90));
    }
}

} // namespace

/**
 * @brief Main application task
 */
extern "C" void app_main(void) {
    g_app.pet = PetState{};

    g_app.lcd_done_sem = xSemaphoreCreateBinary();
    xSemaphoreGive(g_app.lcd_done_sem);

    // LED RGB
    gpio_config_t led_cfg{};
    led_cfg.pin_bit_mask = (1ULL << kLedR) | (1ULL << kLedG) | (1ULL << kLedB);
    led_cfg.mode = GPIO_MODE_OUTPUT;
    ESP_ERROR_CHECK(gpio_config(&led_cfg));
    setLedRgb(false, false, false);

    // Backlight PWM (Canal 0) + Buzzer PWM (Canal 1)
    ledc_timer_config_t tcfg{};
    tcfg.speed_mode = LEDC_LOW_SPEED_MODE;
    tcfg.duty_resolution = LEDC_TIMER_8_BIT;
    tcfg.timer_num = LEDC_TIMER_0;
    tcfg.freq_hz = 5000;
    tcfg.clk_cfg = LEDC_AUTO_CLK;
    ESP_ERROR_CHECK(ledc_timer_config(&tcfg));

    ledc_channel_config_t bl_ch{};
    bl_ch.gpio_num = kLcdBl;
    bl_ch.speed_mode = LEDC_LOW_SPEED_MODE;
    bl_ch.channel = LEDC_CHANNEL_0;
    bl_ch.timer_sel = LEDC_TIMER_0;
    bl_ch.duty = 220;
    ESP_ERROR_CHECK(ledc_channel_config(&bl_ch));

    ledc_timer_config_t atcfg = tcfg;
    atcfg.timer_num = LEDC_TIMER_1;
    atcfg.freq_hz = 1000;
    ESP_ERROR_CHECK(ledc_timer_config(&atcfg));

    ledc_channel_config_t a_ch{};
    a_ch.gpio_num = kAudioPin;
    a_ch.speed_mode = LEDC_LOW_SPEED_MODE;
    a_ch.channel = LEDC_CHANNEL_1;
    a_ch.timer_sel = LEDC_TIMER_1;
    a_ch.duty = 0;
    ESP_ERROR_CHECK(ledc_channel_config(&a_ch));

    // SPI2 -> ILI9341
    spi_bus_config_t lcd_bus{};
    lcd_bus.mosi_io_num = kLcdMosi;
    lcd_bus.miso_io_num = kLcdMiso;
    lcd_bus.sclk_io_num = kLcdSclk;
    lcd_bus.quadwp_io_num = -1;
    lcd_bus.quadhd_io_num = -1;
    lcd_bus.max_transfer_sz = static_cast<int>(App::kStripPixels * sizeof(uint16_t));
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &lcd_bus, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_spi_config_t io_cfg{};
    io_cfg.dc_gpio_num = kLcdDc;
    io_cfg.cs_gpio_num = kLcdCs;
    io_cfg.pclk_hz = 26 * 1000 * 1000;
    io_cfg.spi_mode = 0;
    io_cfg.trans_queue_depth = 2;
    io_cfg.lcd_cmd_bits = 8;
    io_cfg.lcd_param_bits = 8;
    io_cfg.on_color_trans_done = onColorTransDone;
    io_cfg.user_ctx = g_app.lcd_done_sem;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI2_HOST, &io_cfg, &g_app.io));

    esp_lcd_panel_dev_config_t p_cfg{};
    p_cfg.bits_per_pixel = 16;
    p_cfg.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR;
    ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(g_app.io, &p_cfg, &g_app.panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(g_app.panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(g_app.panel));

    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(g_app.panel, false));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(g_app.panel, false, true));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(g_app.panel, true));

    // SPI3 -> XPT2046
    spi_bus_config_t t_bus{};
    t_bus.mosi_io_num = kTouchMosi;
    t_bus.miso_io_num = kTouchMiso;
    t_bus.sclk_io_num = kTouchClk;
    t_bus.quadwp_io_num = -1;
    t_bus.quadhd_io_num = -1;
    t_bus.max_transfer_sz = 32;
    ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &t_bus, SPI_DMA_DISABLED));

    spi_device_interface_config_t t_dev{};
    t_dev.clock_speed_hz = 1 * 1000 * 1000;
    t_dev.mode = 0;
    t_dev.spics_io_num = kTouchCs;
    t_dev.queue_size = 2;
    ESP_ERROR_CHECK(spi_bus_add_device(SPI3_HOST, &t_dev, &g_app.touch_spi));

    g_app.state_mutex = xSemaphoreCreateMutex();
    g_app.action_queue = xQueueCreate(8, sizeof(Action));

    xTaskCreatePinnedToCore(uiTask, "ui", 6144, nullptr, 4, nullptr, 1);
    xTaskCreatePinnedToCore(gameTask, "game", 4096, nullptr, 5, nullptr, 0);
    xTaskCreatePinnedToCore(inputTask, "input", 4096, nullptr, 6, &g_app.input_task, 1);

    gpio_config_t irq_cfg{};
    irq_cfg.pin_bit_mask = (1ULL << kTouchIrq);
    irq_cfg.mode = GPIO_MODE_INPUT;
    irq_cfg.intr_type = GPIO_INTR_NEGEDGE;
    ESP_ERROR_CHECK(gpio_config(&irq_cfg));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(kTouchIrq, touchIsr, g_app.input_task));

    ESP_LOGI(kTag, "CYD Tamagotchi 320x240 started");
}
