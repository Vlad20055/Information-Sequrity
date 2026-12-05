#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace jpeg {

// Квантованные коэффициенты ДКП блока 8x8 в построчном порядке:
// элемент [u * 8 + v] соответствует частоте u по вертикали и v по горизонтали.
using Block = std::array<int, 64>;

extern const int ZIGZAG[64];

struct Component {
    int id = 0;
    int h = 1, v = 1;              // коэффициенты дискретизации
    int tq = 0;                    // номер таблицы квантования
    int blocksW = 0, blocksH = 0;  // блоки с учётом выравнивания по MCU
    int usedW = 0, usedH = 0;      // блоки, покрывающие само изображение
    std::vector<Block> blocks;

    Block& at(int bx, int by) { return blocks[size_t(by) * blocksW + bx]; }
    const Block& at(int bx, int by) const {
        return blocks[size_t(by) * blocksW + bx];
    }
};

struct Image {
    int width = 0, height = 0;
    int hmax = 1, vmax = 1, mcusX = 0, mcusY = 0;
    std::array<Block, 4> qt{};     // таблицы квантования
    std::vector<Component> comps;
};

Image decode(const std::vector<uint8_t>& data);
std::vector<uint8_t> encode(const Image& img);

void fdct(const double in[64], double out[64]);
void idct(const double in[64], double out[64]);

Image fromGray(int width, int height, const std::vector<uint8_t>& pixels,
               int quality);
std::vector<uint8_t> lumaPlane(const Image& img);

}
