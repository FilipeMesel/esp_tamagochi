#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

#include "board_config.hpp"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "pet_sprites.hpp"
#include "sd_save.hpp"

namespace {

constexpr const char* kTag = "CYD_TAMA";

constexpr uint16_t kScreenW = BOARD_SCREEN_WIDTH;
constexpr uint16_t kScreenH = BOARD_SCREEN_HEIGHT;

constexpr gpio_num_t kLcdMosi = BOARD_LCD_MOSI;
constexpr gpio_num_t kLcdMiso = BOARD_LCD_MISO;
constexpr gpio_num_t kLcdSclk = BOARD_LCD_SCLK;
constexpr gpio_num_t kLcdCs   = BOARD_LCD_CS;
constexpr gpio_num_t kLcdDc   = BOARD_LCD_DC;
constexpr gpio_num_t kLcdBl   = BOARD_LCD_BL;

constexpr gpio_num_t kSdCs    = BOARD_SD_CS;

constexpr gpio_num_t kTouchClk  = BOARD_TOUCH_CLK;
constexpr gpio_num_t kTouchMosi = BOARD_TOUCH_MOSI;
constexpr gpio_num_t kTouchMiso = BOARD_TOUCH_MISO;
constexpr gpio_num_t kTouchCs   = BOARD_TOUCH_CS;
constexpr gpio_num_t kTouchIrq  = BOARD_TOUCH_IRQ;

constexpr gpio_num_t kLedR = BOARD_LED_R;
constexpr gpio_num_t kLedG = BOARD_LED_G;
constexpr gpio_num_t kLedB = BOARD_LED_B;

constexpr gpio_num_t kAudioPin = BOARD_AUDIO_PIN;

constexpr size_t kButtonCount = 5;

constexpr uint16_t rgb565Swapped(uint8_t r, uint8_t g, uint8_t b) noexcept {
    const uint16_t c = static_cast<uint16_t>(((r & 0xF8U) << 8) |
                                             ((g & 0xFCU) << 3) |
                                             (b >> 3));
#if LV_COLOR_16_SWAP
    return static_cast<uint16_t>((c >> 8) | (c << 8));
#else
    return c;
#endif
}

enum class Action : uint8_t {
    None = 0,
    Feed,
    Play,
    ToggleSleep,
    Clean,
    Save,
    Reset
};

enum class Mood : uint8_t {
    Happy = 0,
    Hungry,
    Tired,
    Dirty,
    Sick,
    Sleeping,
    GameOver
};

enum class NoticeKind : uint8_t {
    None = 0,
    SavedOk,
    SaveError
};

struct PetState {
    uint8_t hunger = 80;
    uint8_t happiness = 80;
    uint8_t energy = 85;
    uint8_t hygiene = 85;
    uint8_t health = 100;
    uint32_t age_sec = 0;
    bool sleeping = false;
    bool alive = true;
};

sd_save::PersistedPetState toPersisted(const PetState& p) noexcept {
    sd_save::PersistedPetState out{};
    out.hunger = p.hunger;
    out.happiness = p.happiness;
    out.energy = p.energy;
    out.hygiene = p.hygiene;
    out.health = p.health;
    out.age_sec = p.age_sec;
    out.sleeping = p.sleeping ? 1U : 0U;
    out.alive = p.alive ? 1U : 0U;
    return out;
}

PetState fromPersisted(const sd_save::PersistedPetState& in) noexcept {
    PetState p{};
    p.hunger = in.hunger;
    p.happiness = in.happiness;
    p.energy = in.energy;
    p.hygiene = in.hygiene;
    p.health = in.health;
    p.age_sec = in.age_sec;
    p.sleeping = (in.sleeping != 0U);
    p.alive = (in.alive != 0U);
    return p;
}

struct TouchCal {
    int32_t x_min = 310;
    int32_t x_max = 3840;
    int32_t y_min = 260;
    int32_t y_max = 3820;
    bool swap_xy = true;
    bool inv_x = false;
    bool inv_y = false;
};

struct Rect {
    uint16_t x0;
    uint16_t y0;
    uint16_t x1;
    uint16_t y1;
};

struct ButtonDef {
    Rect bounds;
    Action action;
    const char* label;
    uint32_t hex_color;
};

const char* actionName(Action a) noexcept {
    switch (a) {
        case Action::Feed:        return "EAT";
        case Action::Play:        return "PLAY";
        case Action::ToggleSleep: return "SLP";
        case Action::Clean:       return "CLN";
        case Action::Save:        return "SAVE";
        case Action::Reset:       return "RESET";
        default:                  return "NONE";
    }
}

struct UiWidgets {
    lv_obj_t* screen_main = nullptr;
    lv_obj_t* screen_reset = nullptr;

    lv_obj_t* bar_hunger = nullptr;
    lv_obj_t* bar_happiness = nullptr;
    lv_obj_t* bar_energy = nullptr;
    lv_obj_t* bar_hygiene = nullptr;
    lv_obj_t* bar_health = nullptr;

    lv_obj_t* stage = nullptr;
    lv_obj_t* pet_img = nullptr;
    lv_obj_t* status_lbl = nullptr;

    std::array<lv_obj_t*, kButtonCount> btns{};
    std::array<lv_obj_t*, kButtonCount> btn_lbls{};
};

struct App {
    esp_lcd_panel_io_handle_t io = nullptr;
    esp_lcd_panel_handle_t panel = nullptr;

    lv_display_t* disp = nullptr;
    uint16_t* lv_buf1 = nullptr;
    uint16_t* lv_buf2 = nullptr;

    uint16_t* sprite_buf = nullptr;
    lv_image_dsc_t sprite_dsc{};

    SemaphoreHandle_t state_mutex = nullptr;
    SemaphoreHandle_t spi2_mutex = nullptr;
    SemaphoreHandle_t flush_done_sem = nullptr;
    QueueHandle_t action_queue = nullptr;
    TaskHandle_t input_task = nullptr;
    esp_timer_handle_t lv_tick_timer = nullptr;

    sd_save::Manager sd{};

    PetState pet{};
    TouchCal cal{};

    Action active_reaction = Action::None;
    TickType_t reaction_until = 0;
    NoticeKind notice = NoticeKind::None;
    TickType_t notice_until = 0;

    int pressed_btn = -1;
    TickType_t pressed_until = 0;
    bool confirm_reset = false;
    volatile bool ui_dirty = true;

    UiWidgets ui{};

    // 5 botoes dentro de 320px (largura 60px + gap 4px, ultimo 48px -> 8..312)
    std::array<ButtonDef, kButtonCount> buttons{{
        {{  8, 184,  68, 232}, Action::Feed,        "EAT",  0xE17823},
        {{ 72, 184, 132, 232}, Action::Play,        "PLAY", 0x2D96EB},
        {{136, 184, 196, 232}, Action::ToggleSleep, "SLP",  0x7855D7},
        {{200, 184, 260, 232}, Action::Clean,       "CLN",  0x28B96E},
        {{264, 184, 312, 232}, Action::Save,        "SAVE", 0xC89D1A},
    }};
};

App g_app;

bool IRAM_ATTR onColorTransDone(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t*, void* user_ctx) {
    auto* disp = static_cast<lv_display_t*>(user_ctx);
    if (disp) {
        lv_display_flush_ready(disp);
    }
    BaseType_t hp = pdFALSE;
    if (g_app.flush_done_sem) {
        xSemaphoreGiveFromISR(g_app.flush_done_sem, &hp);
    }
    return hp == pdTRUE;
}

void lvFlushCb(lv_display_t* disp, const lv_area_t* area, uint8_t* px_map) {
    (void)disp;
    if (g_app.spi2_mutex) {
        xSemaphoreTake(g_app.spi2_mutex, portMAX_DELAY);
    }
    if (g_app.flush_done_sem) {
        xSemaphoreTake(g_app.flush_done_sem, 0);
    }
    esp_lcd_panel_draw_bitmap(g_app.panel,
                              area->x1,
                              area->y1,
                              area->x2 + 1,
                              area->y2 + 1,
                              px_map);
    if (g_app.flush_done_sem) {
        xSemaphoreTake(g_app.flush_done_sem, pdMS_TO_TICKS(100));
        xSemaphoreGive(g_app.flush_done_sem);
    }
    if (g_app.spi2_mutex) {
        xSemaphoreGive(g_app.spi2_mutex);
    }
}

void lvTickCb(void* arg) {
    (void)arg;
    lv_tick_inc(2);
}

void setLedRgb(bool r, bool g, bool b) {
    gpio_set_level(kLedR, r ? 0 : 1);
    gpio_set_level(kLedG, g ? 0 : 1);
    gpio_set_level(kLedB, b ? 0 : 1);
}

void beep(uint32_t freq_hz, uint32_t ms) {
    ledc_set_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_1, freq_hz);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, 128);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1);
    vTaskDelay(pdMS_TO_TICKS(ms));
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1);
}

Mood calcMood(const PetState& p) noexcept {
    if (!p.alive || p.health == 0) return Mood::GameOver;
    if (p.sleeping) return Mood::Sleeping;
    if (p.health < 35) return Mood::Sick;
    if (p.hunger < 30) return Mood::Hungry;
    if (p.energy < 25) return Mood::Tired;
    if (p.hygiene < 30) return Mood::Dirty;
    return Mood::Happy;
}

uint8_t clamp100(int v) noexcept {
    return static_cast<uint8_t>(std::clamp(v, 0, 100));
}

bool applyAction(PetState& p, Action act) noexcept {
    if (act == Action::Reset) {
        p = PetState{};
        return true;
    }
    if (act == Action::Save) {
        return true; // Persistencia tratada fora do mutex de estado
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

const lv_font_t* hudFont() noexcept {
#if LV_FONT_MONTSERRAT_12
    return &lv_font_montserrat_12;
#else
    return &lv_font_montserrat_14;
#endif
}

const lv_font_t* titleFont() noexcept {
#if LV_FONT_MONTSERRAT_20
    return &lv_font_montserrat_20;
#else
    return &lv_font_montserrat_14;
#endif
}

lv_obj_t* createHudBar(lv_obj_t* parent, const char* tag, int x, int y, int w, uint32_t hex_color) {
    lv_obj_t* lbl = lv_label_create(parent);
    lv_label_set_text(lbl, tag);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xDCE1EB), 0);
    lv_obj_set_style_text_font(lbl, hudFont(), 0);
    lv_obj_set_pos(lbl, x, y + 1);

    lv_obj_t* bar = lv_bar_create(parent);
    lv_obj_set_size(bar, w - 34, 12);
    lv_obj_set_pos(bar, x + 34, y);
    lv_bar_set_range(bar, 0, 100);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x323846), LV_PART_MAIN);
    lv_obj_set_style_radius(bar, 3, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, lv_color_hex(hex_color), LV_PART_INDICATOR);
    lv_obj_set_style_radius(bar, 3, LV_PART_INDICATOR);
    return bar;
}

void buildUi() {
    g_app.ui.screen_main = lv_obj_create(nullptr);
    lv_obj_set_style_bg_color(g_app.ui.screen_main, lv_color_hex(0x12141C), 0);
    lv_obj_set_scrollbar_mode(g_app.ui.screen_main, LV_SCROLLBAR_MODE_OFF);

    lv_obj_t* hud = lv_obj_create(g_app.ui.screen_main);
    lv_obj_set_size(hud, kScreenW, 56);
    lv_obj_set_pos(hud, 0, 0);
    lv_obj_set_style_bg_color(hud, lv_color_hex(0x12141C), 0);
    lv_obj_set_style_border_width(hud, 0, 0);
    lv_obj_set_style_pad_all(hud, 0, 0);
    lv_obj_set_scrollbar_mode(hud, LV_SCROLLBAR_MODE_OFF);

    g_app.ui.bar_hunger    = createHudBar(hud, "FOM",   8,  6, 148, 0xF08228);
    g_app.ui.bar_happiness = createHudBar(hud, "FEL", 164,  6, 148, 0xF5D232);
    g_app.ui.bar_energy    = createHudBar(hud, "ENE",   8, 22, 148, 0x3CAFF5);
    g_app.ui.bar_hygiene   = createHudBar(hud, "HIG", 164, 22, 148, 0x41D278);
    g_app.ui.bar_health    = createHudBar(hud, "SAU",   8, 39, 304, 0xE64664);

    g_app.ui.stage = lv_obj_create(g_app.ui.screen_main);
    lv_obj_set_size(g_app.ui.stage, kScreenW, 122);
    lv_obj_set_pos(g_app.ui.stage, 0, 56);
    lv_obj_set_style_bg_color(g_app.ui.stage, lv_color_hex(0x181C26), 0);
    lv_obj_set_style_border_width(g_app.ui.stage, 0, 0);
    lv_obj_set_style_radius(g_app.ui.stage, 0, 0);
    lv_obj_set_style_pad_all(g_app.ui.stage, 0, 0);
    lv_obj_set_scrollbar_mode(g_app.ui.stage, LV_SCROLLBAR_MODE_OFF);

    g_app.ui.pet_img = lv_image_create(g_app.ui.stage);
    pet_gfx::renderSprite(pet_gfx::SpritePose::Idle0, rgb565Swapped(24, 28, 38), g_app.sprite_buf);
    pet_gfx::initImageDsc(g_app.sprite_dsc, g_app.sprite_buf);
    lv_image_set_src(g_app.ui.pet_img, &g_app.sprite_dsc);
    lv_obj_align(g_app.ui.pet_img, LV_ALIGN_CENTER, 0, 6);

    g_app.ui.status_lbl = lv_label_create(g_app.ui.stage);
    lv_label_set_text(g_app.ui.status_lbl, "");
    lv_obj_set_style_text_color(g_app.ui.status_lbl, lv_color_hex(0xFF5A5A), 0);
    lv_obj_set_style_text_font(g_app.ui.status_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align(g_app.ui.status_lbl, LV_ALIGN_TOP_MID, 0, 4);

    for (size_t i = 0; i < g_app.buttons.size(); ++i) {
        const auto& b = g_app.buttons[i];
        lv_obj_t* btn = lv_button_create(g_app.ui.screen_main);
        lv_obj_set_pos(btn, b.bounds.x0, b.bounds.y0);
        lv_obj_set_size(btn, b.bounds.x1 - b.bounds.x0, b.bounds.y1 - b.bounds.y0);
        lv_obj_set_style_bg_color(btn, lv_color_hex(b.hex_color), 0);
        lv_obj_set_style_border_color(btn, lv_color_hex(0xE1E6F0), 0);
        lv_obj_set_style_border_width(btn, 2, 0);
        lv_obj_set_style_radius(btn, 8, 0);

        lv_obj_t* lbl = lv_label_create(btn);
        lv_label_set_text(lbl, b.label);
        lv_obj_set_style_text_color(lbl, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_text_font(lbl, hudFont(), 0);
        lv_obj_center(lbl);

        g_app.ui.btns[i] = btn;
        g_app.ui.btn_lbls[i] = lbl;
    }

    g_app.ui.screen_reset = lv_obj_create(nullptr);
    lv_obj_set_style_bg_color(g_app.ui.screen_reset, lv_color_hex(0x1E0C10), 0);
    lv_obj_set_scrollbar_mode(g_app.ui.screen_reset, LV_SCROLLBAR_MODE_OFF);

    lv_obj_t* title = lv_label_create(g_app.ui.screen_reset);
    lv_label_set_text(title, "RESET PET?");
    lv_obj_set_style_text_color(title, lv_color_hex(0xFFDC50), 0);
    lv_obj_set_style_text_font(title, titleFont(), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 44);

    lv_obj_t* btn_cancel = lv_button_create(g_app.ui.screen_reset);
    lv_obj_set_pos(btn_cancel, 24, 118);
    lv_obj_set_size(btn_cancel, 126, 80);
    lv_obj_set_style_bg_color(btn_cancel, lv_color_hex(0x46825A), 0);
    lv_obj_t* lbl_c = lv_label_create(btn_cancel);
    lv_label_set_text(lbl_c, "VOLTAR");
    lv_obj_set_style_text_font(lbl_c, &lv_font_montserrat_14, 0);
    lv_obj_center(lbl_c);

    lv_obj_t* btn_ok = lv_button_create(g_app.ui.screen_reset);
    lv_obj_set_pos(btn_ok, 170, 118);
    lv_obj_set_size(btn_ok, 126, 80);
    lv_obj_set_style_bg_color(btn_ok, lv_color_hex(0xD23232), 0);
    lv_obj_t* lbl_o = lv_label_create(btn_ok);
    lv_label_set_text(lbl_o, "RESET");
    lv_obj_set_style_text_font(lbl_o, &lv_font_montserrat_14, 0);
    lv_obj_center(lbl_o);

    lv_screen_load(g_app.ui.screen_main);
}

pet_gfx::SpritePose selectPose(const PetState& p, Action reaction, bool alt) noexcept {
    const Mood mood = calcMood(p);
    if (mood == Mood::GameOver) return pet_gfx::SpritePose::GameOver;
    if (p.sleeping || mood == Mood::Sleeping) {
        return alt ? pet_gfx::SpritePose::Sleep1 : pet_gfx::SpritePose::Sleep0;
    }
    if (reaction == Action::Feed)  return alt ? pet_gfx::SpritePose::Feed1  : pet_gfx::SpritePose::Feed0;
    if (reaction == Action::Play)  return alt ? pet_gfx::SpritePose::Play1  : pet_gfx::SpritePose::Play0;
    if (reaction == Action::Clean) return alt ? pet_gfx::SpritePose::Clean1 : pet_gfx::SpritePose::Clean0;
    if (mood == Mood::Sick)        return alt ? pet_gfx::SpritePose::Sick1  : pet_gfx::SpritePose::Sick0;
    return alt ? pet_gfx::SpritePose::Idle1 : pet_gfx::SpritePose::Idle0;
}

void IRAM_ATTR touchIsr(void* arg) {
    auto* th = static_cast<TaskHandle_t>(arg);
    BaseType_t hp = pdFALSE;
    vTaskNotifyGiveFromISR(th, &hp);
    if (hp == pdTRUE) portYIELD_FROM_ISR();
}

void initTouchBitBang() {
    gpio_config_t out_cfg{};
    out_cfg.pin_bit_mask = (1ULL << kTouchClk) | (1ULL << kTouchMosi) | (1ULL << kTouchCs);
    out_cfg.mode = GPIO_MODE_OUTPUT;
    ESP_ERROR_CHECK(gpio_config(&out_cfg));

    gpio_config_t in_cfg{};
    in_cfg.pin_bit_mask = (1ULL << kTouchMiso);
    in_cfg.mode = GPIO_MODE_INPUT;
    ESP_ERROR_CHECK(gpio_config(&in_cfg));

    gpio_set_level(kTouchCs, 1);
    gpio_set_level(kTouchClk, 0);
    gpio_set_level(kTouchMosi, 0);
}

uint16_t readTouchCmd(uint8_t cmd) {
    gpio_set_level(kTouchCs, 0);
    uint16_t rx = 0;

    for (int i = 7; i >= 0; --i) {
        gpio_set_level(kTouchMosi, (cmd >> i) & 0x1U);
        esp_rom_delay_us(1);
        gpio_set_level(kTouchClk, 1);
        esp_rom_delay_us(1);
        gpio_set_level(kTouchClk, 0);
        esp_rom_delay_us(1);
    }

    for (int i = 15; i >= 0; --i) {
        gpio_set_level(kTouchClk, 1);
        esp_rom_delay_us(1);
        if (gpio_get_level(kTouchMiso)) {
            rx |= static_cast<uint16_t>(1U << i);
        }
        gpio_set_level(kTouchClk, 0);
        esp_rom_delay_us(1);
    }

    gpio_set_level(kTouchCs, 1);
    return static_cast<uint16_t>(rx >> 3);
}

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

void inputTask(void* arg) {
    (void)arg;
    TickType_t press_start = 0;
    TickType_t last_fire = 0;
    bool down = false;
    bool long_fired = false;
    uint8_t release_cnt = 0;

    for (;;) {
        ulTaskNotifyTake(pdTRUE, down ? pdMS_TO_TICKS(8) : portMAX_DELAY);

        uint16_t x = 0, y = 0;
        const bool active = readTouchPx(x, y);
        const TickType_t now = xTaskGetTickCount();

        if (active) {
            release_cnt = 0;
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
            }
        }
    }
}

void gameTask(void* arg) {
    (void)arg;
    Action act = Action::None;
    uint32_t tick_div = 0;

    for (;;) {
        if (xQueueReceive(g_app.action_queue, &act, pdMS_TO_TICKS(250)) == pdTRUE) {
            const TickType_t now = xTaskGetTickCount();

            if (act == Action::Save) {
                PetState snapshot{};
                if (xSemaphoreTake(g_app.state_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                    snapshot = g_app.pet;
                    xSemaphoreGive(g_app.state_mutex);
                }

                const esp_err_t err = g_app.sd.save(toPersisted(snapshot));
                const bool ok = (err == ESP_OK);

                if (xSemaphoreTake(g_app.state_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                    g_app.notice = ok ? NoticeKind::SavedOk : NoticeKind::SaveError;
                    g_app.notice_until = now + pdMS_TO_TICKS(1400);
                    g_app.ui_dirty = true;
                    xSemaphoreGive(g_app.state_mutex);
                }

                ESP_LOGI(kTag, "save -> %s", esp_err_to_name(err));
                if (ok) {
                    beep(1560, 45);
                } else {
                    beep(320, 120);
                }
                continue;
            }

            bool ok = false;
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

void uiTask(void* arg) {
    (void)arg;
    buildUi();

    PetState last_pet{};
    bool last_pet_valid = false;
    bool last_confirm = false;
    int last_pressed_btn = -1;
    bool last_sleeping_lbl = false;
    NoticeKind last_notice = NoticeKind::None;
    auto last_pose = pet_gfx::SpritePose::Count;
    bool alt = false;
    TickType_t last_anim = xTaskGetTickCount();

    for (;;) {
        PetState pet{};
        Action reaction = Action::None;
        NoticeKind notice = NoticeKind::None;
        int pressed_btn = -1;
        bool confirm_reset = false;
        const TickType_t now = xTaskGetTickCount();

        if (xSemaphoreTake(g_app.state_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
            if (g_app.active_reaction != Action::None && now >= g_app.reaction_until) {
                g_app.active_reaction = Action::None;
            }
            if (g_app.pressed_btn >= 0 && now >= g_app.pressed_until) {
                g_app.pressed_btn = -1;
            }
            if (g_app.notice != NoticeKind::None && now >= g_app.notice_until) {
                g_app.notice = NoticeKind::None;
            }
            pet = g_app.pet;
            reaction = g_app.active_reaction;
            notice = g_app.notice;
            pressed_btn = g_app.pressed_btn;
            confirm_reset = g_app.confirm_reset;
            g_app.ui_dirty = false;
            xSemaphoreGive(g_app.state_mutex);
        }

        if ((now - last_anim) >= pdMS_TO_TICKS(350)) {
            last_anim = now;
            alt = !alt;
        }

        if (confirm_reset != last_confirm) {
            last_confirm = confirm_reset;
            lv_screen_load(confirm_reset ? g_app.ui.screen_reset : g_app.ui.screen_main);
        }

        if (!confirm_reset) {
            if (!last_pet_valid || pet.hunger != last_pet.hunger) {
                lv_bar_set_value(g_app.ui.bar_hunger, pet.hunger, LV_ANIM_OFF);
            }
            if (!last_pet_valid || pet.happiness != last_pet.happiness) {
                lv_bar_set_value(g_app.ui.bar_happiness, pet.happiness, LV_ANIM_OFF);
            }
            if (!last_pet_valid || pet.energy != last_pet.energy) {
                lv_bar_set_value(g_app.ui.bar_energy, pet.energy, LV_ANIM_OFF);
            }
            if (!last_pet_valid || pet.hygiene != last_pet.hygiene) {
                lv_bar_set_value(g_app.ui.bar_hygiene, pet.hygiene, LV_ANIM_OFF);
            }
            if (!last_pet_valid || pet.health != last_pet.health) {
                lv_bar_set_value(g_app.ui.bar_health, pet.health, LV_ANIM_OFF);
            }

            if (!last_pet_valid || pet.sleeping != last_sleeping_lbl) {
                last_sleeping_lbl = pet.sleeping;
                lv_label_set_text(g_app.ui.btn_lbls[2], pet.sleeping ? "WAKE" : "SLP");
                lv_obj_set_style_bg_color(g_app.ui.stage,
                                          lv_color_hex(pet.sleeping ? 0x0C1024 : 0x181C26), 0);
            }

            if (pressed_btn != last_pressed_btn) {
                for (size_t i = 0; i < g_app.buttons.size(); ++i) {
                    const bool is_p = (pressed_btn == static_cast<int>(i));
                    lv_obj_set_style_bg_color(g_app.ui.btns[i],
                                              lv_color_hex(is_p ? 0xFAFAFF : g_app.buttons[i].hex_color), 0);
                    lv_obj_set_style_text_color(g_app.ui.btn_lbls[i],
                                                lv_color_hex(is_p ? 0x0F121A : 0xFFFFFF), 0);
                }
                last_pressed_btn = pressed_btn;
            }

            const auto pose = selectPose(pet, reaction, alt);
            if (pose != last_pose) {
                last_pose = pose;
                const uint16_t stage_bg = pet.sleeping
                    ? rgb565Swapped(12, 16, 36)
                    : rgb565Swapped(24, 28, 38);
                pet_gfx::renderSprite(pose, stage_bg, g_app.sprite_buf);
                lv_image_set_src(g_app.ui.pet_img, &g_app.sprite_dsc);
                lv_obj_invalidate(g_app.ui.pet_img);
            }

            if (!last_pet_valid || pet.alive != last_pet.alive ||
                pet.sleeping != last_pet.sleeping || notice != last_notice) {
                last_notice = notice;
                if (!pet.alive) {
                    lv_label_set_text(g_app.ui.status_lbl, "GAME OVER");
                    lv_obj_set_style_text_color(g_app.ui.status_lbl, lv_color_hex(0xFF5A5A), 0);
                    setLedRgb(true, false, false);
                } else if (notice == NoticeKind::SavedOk) {
                    lv_label_set_text(g_app.ui.status_lbl, "SAVED");
                    lv_obj_set_style_text_color(g_app.ui.status_lbl, lv_color_hex(0x56F08A), 0);
                } else if (notice == NoticeKind::SaveError) {
                    lv_label_set_text(g_app.ui.status_lbl, "SD ERR");
                    lv_obj_set_style_text_color(g_app.ui.status_lbl, lv_color_hex(0xFF5A5A), 0);
                } else {
                    lv_label_set_text(g_app.ui.status_lbl, "");
                    if (pet.sleeping) {
                        setLedRgb(false, false, true);
                    } else {
                        setLedRgb(false, true, false);
                    }
                }
            }

            last_pet = pet;
            last_pet_valid = true;
        }

        const uint32_t delay_ms = lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(std::clamp<uint32_t>(delay_ms, 5, 30)));
    }
}

} // namespace

extern "C" void app_main(void) {
    g_app.pet = PetState{};
    g_app.state_mutex = xSemaphoreCreateMutex();
    g_app.spi2_mutex = xSemaphoreCreateMutex();
    g_app.flush_done_sem = xSemaphoreCreateBinary();
    xSemaphoreGive(g_app.flush_done_sem);
    g_app.action_queue = xQueueCreate(8, sizeof(Action));

    gpio_config_t led_cfg{};
    led_cfg.pin_bit_mask = (1ULL << kLedR) | (1ULL << kLedG) | (1ULL << kLedB);
    led_cfg.mode = GPIO_MODE_OUTPUT;
    ESP_ERROR_CHECK(gpio_config(&led_cfg));
    setLedRgb(false, false, false);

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
    bl_ch.duty = 150;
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

    constexpr size_t kBufLines = 24U;
    constexpr size_t kBufBytes = static_cast<size_t>(kScreenW) * kBufLines * sizeof(uint16_t);
    g_app.lv_buf1 = static_cast<uint16_t*>(heap_caps_malloc(kBufBytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    g_app.lv_buf2 = static_cast<uint16_t*>(heap_caps_malloc(kBufBytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    assert(g_app.lv_buf1 && g_app.lv_buf2);

    constexpr size_t kSpriteBytes = static_cast<size_t>(pet_gfx::kSpriteW) * pet_gfx::kSpriteH * sizeof(uint16_t);
    g_app.sprite_buf = static_cast<uint16_t*>(heap_caps_malloc(kSpriteBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    assert(g_app.sprite_buf);

    lv_init();
    g_app.disp = lv_display_create(kScreenW, kScreenH);
    lv_display_set_flush_cb(g_app.disp, lvFlushCb);
    lv_display_set_buffers(g_app.disp, g_app.lv_buf1, g_app.lv_buf2, kBufBytes, LV_DISPLAY_RENDER_MODE_PARTIAL);

    const esp_timer_create_args_t tick_args = {
        .callback = lvTickCb,
        .arg = nullptr,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "lv_tick",
        .skip_unhandled_events = true
    };
    ESP_ERROR_CHECK(esp_timer_create(&tick_args, &g_app.lv_tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(g_app.lv_tick_timer, 2000));

    // SPI2 -> ILI9341
    spi_bus_config_t lcd_bus{};
    lcd_bus.mosi_io_num = kLcdMosi;
    lcd_bus.miso_io_num = kLcdMiso;
    lcd_bus.sclk_io_num = kLcdSclk;
    lcd_bus.quadwp_io_num = -1;
    lcd_bus.quadhd_io_num = -1;
    lcd_bus.max_transfer_sz = static_cast<int>(kBufBytes);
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
    io_cfg.user_ctx = g_app.disp;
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

    // SPI3 -> microSD (barramento dedicado: CLK=18, MISO=19, MOSI=23, CS=5)
    sd_save::Config sd_cfg{};
    sd_cfg.host_id = BOARD_SD_HOST;
    sd_cfg.mosi_pin = BOARD_SD_MOSI;
    sd_cfg.miso_pin = BOARD_SD_MISO;
    sd_cfg.sclk_pin = BOARD_SD_SCLK;
    sd_cfg.cs_pin = kSdCs;
    sd_cfg.max_freq_khz = BOARD_SD_MAX_FREQ_KHZ;
    sd_cfg.bus_mutex = nullptr;

    if (g_app.sd.mount(sd_cfg) == ESP_OK) {
        sd_save::PersistedPetState loaded{};
        if (g_app.sd.load(loaded) == ESP_OK) {
            g_app.pet = fromPersisted(loaded);
        }
    }

    // Touch XPT2046 em bit-bang (sem disputar SPI3_HOST com o microSD)
    initTouchBitBang();

    xTaskCreatePinnedToCore(uiTask, "ui", 8192, nullptr, 4, nullptr, 1);
    xTaskCreatePinnedToCore(gameTask, "game", 6144, nullptr, 5, nullptr, 0);
    xTaskCreatePinnedToCore(inputTask, "input", 4096, nullptr, 6, &g_app.input_task, 1);

    gpio_config_t irq_cfg{};
    irq_cfg.pin_bit_mask = (1ULL << kTouchIrq);
    irq_cfg.mode = GPIO_MODE_INPUT;
    irq_cfg.intr_type = GPIO_INTR_NEGEDGE;
    ESP_ERROR_CHECK(gpio_config(&irq_cfg));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(kTouchIrq, touchIsr, g_app.input_task));

    ESP_LOGI(kTag, "CYD Tamagotchi (LVGL + Pixel Art + microSD) 320x240 started");
}
