#pragma once

#include <cstdint>
#include "lvgl.h"

namespace pet_gfx {

enum class SpritePose : uint8_t {
    Idle0 = 0,     // Respiração normal, olhos abertos com brilho
    Idle1,         // Respiração alta / piscando
    Feed0,         // Tigela + boca aberta
    Feed1,         // Tigela + mastigando feliz
    Play0,         // Pulando com estrelas (frame A)
    Play1,         // Pulando com estrelas (frame B)
    Sleep0,        // Dormindo + Zzz baixo
    Sleep1,        // Dormindo + Zzz alto
    Clean0,        // Banho de bolhas (frame A)
    Clean1,        // Banho de bolhas (frame B)
    Sick0,         // Doente / tom esverdeado, gota de suor
    Sick1,         // Doente / tremor leve
    GameOver,      // Olhos em X, fantasma/coração partido
    Count
};

constexpr uint16_t kSpriteLogicalSize = 32;  // Matriz 32x32 de pixel art
constexpr uint16_t kSpriteScale = 3;         // 96x96 px na tela CYD
constexpr uint16_t kSpriteW = kSpriteLogicalSize * kSpriteScale;
constexpr uint16_t kSpriteH = kSpriteLogicalSize * kSpriteScale;

/**
 * @brief Renderiza um sprite pixel art 32x32 em escala 3x para um buffer RGB565.
 *        Mantém silhueta de criatura (orelhas, contorno escuro, sombreamento,
 *        bochechas, cauda, patinhas, olhos com brilho e acessórios por pose).
 */
void renderSprite(SpritePose pose, uint16_t bg_rgb565, uint16_t* out_buf);

/**
 * @brief Inicializa o descritor LVGL para um buffer RGB565 de 96x96.
 */
void initImageDsc(lv_image_dsc_t& dsc, const uint16_t* buf);

} // namespace pet_gfx
