#include "stego.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace stego {

namespace {

// Генератор SplitMix64, начальное значение - хеш FNV-1a от ключа
class KeyStream {
public:
    explicit KeyStream(const std::string& key) {
        state_ = 0xCBF29CE484222325ULL;
        for (unsigned char ch : key) {
            state_ ^= ch;
            state_ *= 0x100000001B3ULL;
        }
    }

    uint64_t next() {
        uint64_t z = (state_ += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }

private:
    uint64_t state_;
};

// Блоки яркостной компоненты в псевдослучайном порядке, зависящем от ключа
template <class Img, class Ptr>
std::vector<Ptr> blockOrder(Img& img, const std::string& key) {
    auto& c = img.comps.at(0);
    std::vector<Ptr> blocks;
    for (int by = 0; by < c.usedH; ++by)
        for (int bx = 0; bx < c.usedW; ++bx) blocks.push_back(&c.at(bx, by));
    KeyStream ks(key);
    for (size_t i = blocks.size(); i > 1; --i)
        std::swap(blocks[i - 1], blocks[ks.next() % i]);
    return blocks;
}

std::vector<uint8_t> withHeader(const std::vector<uint8_t>& message) {
    std::vector<uint8_t> data;
    const uint32_t len = uint32_t(message.size()), crc = crc32(message);
    for (int i = 0; i < 4; ++i) data.push_back(uint8_t(len >> (8 * i)));
    for (int i = 0; i < 4; ++i) data.push_back(uint8_t(crc >> (8 * i)));
    data.insert(data.end(), message.begin(), message.end());
    return data;
}

[[noreturn]] void notFound() {
    throw std::runtime_error(
        "сообщение не найдено (неверный ключ или пустой контейнер)");
}

}

void embedBit(jpeg::Block& b, int bit, int threshold) {
    // бит 0: |C1| - |C2| >= P,   бит 1: |C2| - |C1| >= P
    int& big = bit ? b[C2] : b[C1];
    int& small = bit ? b[C1] : b[C2];
    int a = std::abs(big), s = std::abs(small);
    const int deficit = threshold - (a - s);
    if (deficit <= 0) return;
    const int down = std::min(s, deficit / 2);
    s -= down;
    a += deficit - down;
    big = big < 0 ? -a : a;
    small = small < 0 ? -s : s;
}

int extractBit(const jpeg::Block& b) {
    return std::abs(b[C1]) < std::abs(b[C2]) ? 1 : 0;
}

size_t capacity(const jpeg::Image& img) {
    const jpeg::Component& c = img.comps.at(0);
    const size_t bytes = size_t(c.usedW) * size_t(c.usedH) / 8;
    return bytes > HEADER_BYTES ? bytes - HEADER_BYTES : 0;
}

size_t embed(jpeg::Image& img, const std::vector<uint8_t>& message,
             const std::string& key, int threshold) {
    if (threshold < 1) throw std::invalid_argument("порог P должен быть >= 1");
    if (message.size() > capacity(img))
        throw std::runtime_error(
            "сообщение (" + std::to_string(message.size()) +
            " байт) не помещается в контейнер (" +
            std::to_string(capacity(img)) + " байт)");
    const auto data = withHeader(message);
    auto blocks = blockOrder<jpeg::Image, jpeg::Block*>(img, key);
    size_t changed = 0;
    for (size_t i = 0; i < 8 * data.size(); ++i) {
        const int bit = (data[i / 8] >> (7 - i % 8)) & 1;
        const jpeg::Block before = *blocks[i];
        embedBit(*blocks[i], bit, threshold);
        changed += before != *blocks[i];
    }
    return changed;
}

std::vector<uint8_t> extract(const jpeg::Image& img, const std::string& key) {
    const auto blocks =
        blockOrder<const jpeg::Image, const jpeg::Block*>(img, key);
    size_t next = 0;
    auto readBytes = [&](size_t n) {
        std::vector<uint8_t> out(n, 0);
        for (size_t i = 0; i < 8 * n; ++i)
            out[i / 8] |= uint8_t(extractBit(*blocks[next++]) << (7 - i % 8));
        return out;
    };
    if (blocks.size() < 8 * HEADER_BYTES) notFound();
    const auto header = readBytes(HEADER_BYTES);
    uint32_t len = 0, crc = 0;
    for (int i = 3; i >= 0; --i) {
        len = (len << 8) | header[size_t(i)];
        crc = (crc << 8) | header[size_t(i) + 4];
    }
    if (len > capacity(img)) notFound();
    auto message = readBytes(len);
    if (crc32(message) != crc) notFound();
    return message;
}

double psnr(const jpeg::Image& a, const jpeg::Image& b) {
    const auto pa = jpeg::lumaPlane(a), pb = jpeg::lumaPlane(b);
    if (pa.size() != pb.size())
        throw std::invalid_argument("изображения разного размера");
    double mse = 0;
    for (size_t i = 0; i < pa.size(); ++i) {
        const double d = double(pa[i]) - double(pb[i]);
        mse += d * d;
    }
    mse /= double(pa.size());
    if (mse == 0) return std::numeric_limits<double>::infinity();
    return 10.0 * std::log10(255.0 * 255.0 / mse);
}

uint32_t crc32(const std::vector<uint8_t>& data) {
    uint32_t crc = 0xFFFFFFFFu;
    for (uint8_t byte : data) {
        crc ^= byte;
        for (int k = 0; k < 8; ++k)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

std::vector<uint8_t> readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("не удалось открыть файл " + path);
    return {std::istreambuf_iterator<char>(in),
            std::istreambuf_iterator<char>()};
}

void writeFile(const std::string& path, const std::vector<uint8_t>& data) {
    std::ofstream out(path, std::ios::binary);
    if (!out) throw std::runtime_error("не удалось создать файл " + path);
    out.write(reinterpret_cast<const char*>(data.data()),
              std::streamsize(data.size()));
}

}
