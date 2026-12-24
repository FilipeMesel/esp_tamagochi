#include "pet_sprites.hpp"
#include <algorithm>
#include <cstring>

namespace pet_gfx {
namespace {

constexpr uint16_t swap16(uint16_t c) noexcept {
#if LV_COLOR_16_SWAP
    return static_cast<uint16_t>((c >> 8) | (c << 8));
#else
    return c;
#endif
}

constexpr uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) noexcept {
    const uint16_t c = static_cast<uint16_t>(((r & 0xF8U) << 8) |
                                             ((g & 0xFCU) << 3) |
                                             (b >> 3));
    return swap16(c);
}

// Matriz base 32x32 da criatura (silhueta com orelhas, cauda, corpo e patinhas)
// Legenda:
//   '.' = transparente (fundo)
//   '#' = contorno escuro
//   'Y' = corpo principal
//   'L' = destaque / barriga clara
//   'S' = sombra do corpo
//   'P' = interior da orelha / boca
//   'B' = bochecha rosada
//   'E' = olho escuro
//   'W' = brilho do olho / espuma
//   'F' = patinha
//   'A' = acessório (tigela/estrela/bolha/Z)
//   'C' = comida / destaque do acessório
constexpr const char* kBasePet[32] = {
    "................................",
    "................................",
    "................................",
    "......####............####......",
    ".....#PPPP#..........#PPPP#.....",
    "....#PYYYYP#........#PYYYYP#....",
    "....#PYLLYP#..####..#PYLLYP#....",
    "....#PYYYYP###YYYY###PYYYYP#....",
    ".....#YYYYYYYYYYYYYYYYYYYY#.....",
    ".....#YYLLLLLLLLLLLLLLYYYY#.....",
    "....#YYYYYYYYYYYYYYYYYYYYYY#....",
    "....#YYYYYYYYYYYYYYYYYYYYYY#....",
    "...#YYYYYYYYYYYYYYYYYYYYYYYY#...",
    "...#YYYYYYYYYYYYYYYYYYYYYYYY#...",
    "...#YYYYYYYYYYYYYYYYYYYYYYYY#...",
    "...#YYYBBBBYYYYYYYYYYBBBBYYY#...",
    "...#YYYYYYYYYYYYYYYYYYYYYYYY#...",
    "...#YYYYYYYYYYYYYYYYYYYYYYYY#...",
    "..##SYYYYYYLLLLLLLLLLYYYYYYS##..",
    ".#YY#SYYYYLLLLLLLLLLLLYYYYS#YY#.",
    ".#YY#SYYYYLLLLLLLLLLLLYYYYS#YY#.",
    "..##.SYYYYLLLLLLLLLLLLYYYYS.##..",
    ".....#SYYYYLLLLLLLLLLYYYYS#.....",
    "......#SSYYYYYYYYYYYYYYSS#......",
    ".......#SSSYYYYYYYYYYSSS#.......",
    "........###SSSSSSSSSS###........",
    "........#FF#........#FF#........",
    "........####........####........",
    "................................",
    "................................",
    "................................",
    "................................"
};

inline void setLogicalPx(char grid[32][33], int x, int y, char ch) {
    if (x >= 0 && x < 32 && y >= 0 && y < 32) {
        grid[y][x] = ch;
    }
}

void drawOpenEyes(char g[32][33], int dy) {
    // Olho esquerdo
    setLogicalPx(g, 10, 12 + dy, 'E'); setLogicalPx(g, 11, 12 + dy, 'E');
    setLogicalPx(g, 10, 13 + dy, 'W'); setLogicalPx(g, 11, 13 + dy, 'E');
    setLogicalPx(g, 10, 14 + dy, 'E'); setLogicalPx(g, 11, 14 + dy, 'E');
    // Olho direito
    setLogicalPx(g, 20, 12 + dy, 'E'); setLogicalPx(g, 21, 12 + dy, 'E');
    setLogicalPx(g, 20, 13 + dy, 'W'); setLogicalPx(g, 21, 13 + dy, 'E');
    setLogicalPx(g, 20, 14 + dy, 'E'); setLogicalPx(g, 21, 14 + dy, 'E');
}

void drawClosedEyes(char g[32][33], int dy) {
    for (int x = 9; x <= 12; ++x) setLogicalPx(g, x, 13 + dy, 'E');
    for (int x = 19; x <= 22; ++x) setLogicalPx(g, x, 13 + dy, 'E');
}

void drawXEyes(char g[32][33]) {
    // Esquerdo
    setLogicalPx(g, 10, 12, 'E'); setLogicalPx(g, 12, 12, 'E');
    setLogicalPx(g, 11, 13, 'E');
    setLogicalPx(g, 10, 14, 'E'); setLogicalPx(g, 12, 14, 'E');
    // Direito
    setLogicalPx(g, 19, 12, 'E'); setLogicalPx(g, 21, 12, 'E');
    setLogicalPx(g, 20, 13, 'E');
    setLogicalPx(g, 19, 14, 'E'); setLogicalPx(g, 21, 14, 'E');
}

void drawStar(char g[32][33], int cx, int cy, char ch) {
    setLogicalPx(g, cx, cy, ch);
    setLogicalPx(g, cx - 1, cy, ch); setLogicalPx(g, cx + 1, cy, ch);
    setLogicalPx(g, cx, cy - 1, ch); setLogicalPx(g, cx, cy + 1, ch);
}

void drawBubble(char g[32][33], int cx, int cy) {
    setLogicalPx(g, cx, cy - 1, 'A');
    setLogicalPx(g, cx - 1, cy, 'A'); setLogicalPx(g, cx + 1, cy, 'A');
    setLogicalPx(g, cx, cy + 1, 'A');
    setLogicalPx(g, cx, cy, 'W');
}

void drawZ(char g[32][33], int x, int y) {
    setLogicalPx(g, x, y, 'A'); setLogicalPx(g, x + 1, y, 'A'); setLogicalPx(g, x + 2, y, 'A');
    setLogicalPx(g, x + 1, y + 1, 'A');
    setLogicalPx(g, x, y + 2, 'A'); setLogicalPx(g, x + 1, y + 2, 'A'); setLogicalPx(g, x + 2, y + 2, 'A');
}

void drawBowl(char g[32][33], bool full) {
    // Tigela na base central
    for (int x = 10; x <= 21; ++x) setLogicalPx(g, x, 29, 'A');
    for (int x = 9; x <= 22; ++x) setLogicalPx(g, x, 28, 'A');
    if (full) {
        for (int x = 11; x <= 20; ++x) setLogicalPx(g, x, 27, 'C');
        for (int x = 13; x <= 18; ++x) setLogicalPx(g, x, 26, 'C');
    }
}

uint16_t colorForPixel(char ch, SpritePose pose, uint16_t bg) noexcept {
    const bool is_sick = (pose == SpritePose::Sick0 || pose == SpritePose::Sick1);
    const bool is_dead = (pose == SpritePose::GameOver);

    switch (ch) {
        case '.': return bg;
        case '#': return rgb565(32, 24, 38);
        case 'Y':
            if (is_dead) return rgb565(155, 160, 175);
            if (is_sick) return rgb565(145, 200, 115);
            return rgb565(255, 214, 70);
        case 'L':
            if (is_dead) return rgb565(190, 195, 205);
            if (is_sick) return rgb565(180, 225, 145);
            return rgb565(255, 242, 170);
        case 'S':
            if (is_dead) return rgb565(110, 115, 130);
            if (is_sick) return rgb565(100, 155, 75);
            return rgb565(225, 155, 35);
        case 'P': return is_dead ? rgb565(135, 125, 140) : rgb565(245, 130, 155);
        case 'B': return is_dead ? rgb565(155, 145, 160) : rgb565(255, 135, 160);
        case 'E': return rgb565(22, 20, 28);
        case 'W': return rgb565(255, 255, 255);
        case 'F': return is_sick ? rgb565(110, 155, 80) : rgb565(215, 130, 45);
        case 'A':
            if (pose == SpritePose::Play0 || pose == SpritePose::Play1) return rgb565(255, 240, 90);
            if (pose == SpritePose::Clean0 || pose == SpritePose::Clean1) return rgb565(100, 225, 255);
            if (pose == SpritePose::Sleep0 || pose == SpritePose::Sleep1) return rgb565(175, 210, 255);
            return rgb565(205, 215, 230); // Tigela
        case 'C': return rgb565(245, 125, 45); // Ração / comida
        default:  return bg;
    }
}

} // namespace

void renderSprite(SpritePose pose, uint16_t bg_rgb565, uint16_t* out_buf) {
    char grid[32][33];
    const int y_shift = (pose == SpritePose::Idle1 || pose == SpritePose::Sleep1) ? 1 :
                        (pose == SpritePose::Play0 ? -2 : (pose == SpritePose::Play1 ? -1 : 0));

    for (int y = 0; y < 32; ++y) {
        std::memset(grid[y], '.', 32);
        grid[y][32] = '\0';
    }

    // Copia corpo com deslocamento vertical de respiração / pulo
    for (int y = 0; y < 32; ++y) {
        const int dst_y = y + y_shift;
        if (dst_y < 0 || dst_y >= 32) continue;
        for (int x = 0; x < 32; ++x) {
            grid[dst_y][x] = kBasePet[y][x];
        }
    }

    // Expressão facial e acessórios por pose
    switch (pose) {
        case SpritePose::Idle0:
            drawOpenEyes(grid, 0);
            setLogicalPx(grid, 14, 16, 'E'); setLogicalPx(grid, 15, 17, 'E');
            setLogicalPx(grid, 16, 17, 'E'); setLogicalPx(grid, 17, 16, 'E');
            break;

        case SpritePose::Idle1:
            drawClosedEyes(grid, 1);
            setLogicalPx(grid, 14, 17, 'E'); setLogicalPx(grid, 15, 18, 'E');
            setLogicalPx(grid, 16, 18, 'E'); setLogicalPx(grid, 17, 17, 'E');
            break;

        case SpritePose::Feed0:
            drawOpenEyes(grid, 0);
            // Boca aberta "O"
            for (int y = 16; y <= 18; ++y)
                for (int x = 14; x <= 17; ++x)
                    setLogicalPx(grid, x, y, 'P');
            drawBowl(grid, true);
            break;

        case SpritePose::Feed1:
            drawClosedEyes(grid, 0);
            // Mastigando sorriso
            setLogicalPx(grid, 14, 17, 'P'); setLogicalPx(grid, 15, 17, 'P');
            setLogicalPx(grid, 16, 17, 'P'); setLogicalPx(grid, 17, 17, 'P');
            drawBowl(grid, false);
            break;

        case SpritePose::Play0:
            drawOpenEyes(grid, -2);
            for (int x = 14; x <= 17; ++x) setLogicalPx(grid, x, 15, 'P');
            drawStar(grid, 4, 5, 'A');
            drawStar(grid, 27, 7, 'A');
            break;

        case SpritePose::Play1:
            drawClosedEyes(grid, -1);
            for (int x = 13; x <= 18; ++x) setLogicalPx(grid, x, 16, 'P');
            drawStar(grid, 5, 9, 'A');
            drawStar(grid, 26, 4, 'A');
            break;

        case SpritePose::Sleep0:
            drawClosedEyes(grid, 0);
            setLogicalPx(grid, 15, 17, 'E'); setLogicalPx(grid, 16, 17, 'E');
            drawZ(grid, 25, 4);
            break;

        case SpritePose::Sleep1:
            drawClosedEyes(grid, 1);
            setLogicalPx(grid, 15, 18, 'E'); setLogicalPx(grid, 16, 18, 'E');
            drawZ(grid, 26, 2);
            drawZ(grid, 22, 6);
            break;

        case SpritePose::Clean0:
            drawClosedEyes(grid, 0);
            setLogicalPx(grid, 14, 17, 'E'); setLogicalPx(grid, 15, 18, 'E');
            setLogicalPx(grid, 16, 18, 'E'); setLogicalPx(grid, 17, 17, 'E');
            drawBubble(grid, 4, 10);
            drawBubble(grid, 27, 14);
            drawBubble(grid, 6, 20);
            break;

        case SpritePose::Clean1:
            drawOpenEyes(grid, 0);
            setLogicalPx(grid, 14, 17, 'E'); setLogicalPx(grid, 15, 18, 'E');
            setLogicalPx(grid, 16, 18, 'E'); setLogicalPx(grid, 17, 17, 'E');
            drawBubble(grid, 5, 6);
            drawBubble(grid, 26, 9);
            drawBubble(grid, 25, 22);
            break;

        case SpritePose::Sick0:
        case SpritePose::Sick1:
            drawOpenEyes(grid, 0);
            // Boca triste/trêmula
            setLogicalPx(grid, 14, 18, 'E'); setLogicalPx(grid, 15, 17, 'E');
            setLogicalPx(grid, 16, 17, 'E'); setLogicalPx(grid, 17, 18, 'E');
            // Gota de suor azul
            setLogicalPx(grid, 24, (pose == SpritePose::Sick0 ? 8 : 9), 'A');
            setLogicalPx(grid, 24, (pose == SpritePose::Sick0 ? 9 : 10), 'A');
            break;

        case SpritePose::GameOver:
            drawXEyes(grid);
            for (int x = 14; x <= 17; ++x) setLogicalPx(grid, x, 18, 'E');
            break;

        default:
            break;
    }

    // Escala 3x (nearest-neighbor) para o buffer de saída 96x96
    for (int ly = 0; ly < kSpriteLogicalSize; ++ly) {
        for (int lx = 0; lx < kSpriteLogicalSize; ++lx) {
            const uint16_t col = colorForPixel(grid[ly][lx], pose, bg_rgb565);
            for (int sy = 0; sy < kSpriteScale; ++sy) {
                uint16_t* row = out_buf + (ly * kSpriteScale + sy) * kSpriteW + (lx * kSpriteScale);
                for (int sx = 0; sx < kSpriteScale; ++sx) {
                    row[sx] = col;
                }
            }
        }
    }
}

void initImageDsc(lv_image_dsc_t& dsc, const uint16_t* buf) {
    std::memset(&dsc, 0, sizeof(dsc));
    dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    dsc.header.w = kSpriteW;
    dsc.header.h = kSpriteH;
    dsc.header.stride = kSpriteW * sizeof(uint16_t);
    dsc.data_size = static_cast<uint32_t>(kSpriteW) * kSpriteH * sizeof(uint16_t);
    dsc.data = reinterpret_cast<const uint8_t*>(buf);
}

} // namespace pet_gfx
