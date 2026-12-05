/*
cmake -S . -B build && cmake --build build -j
./build/stego encode examples/cover.jpg examples/message.txt examples/stego.jpg    # -k ключ, -p порог
./build/stego decode examples/stego.jpg examples/output.txt                        # -k ключ
./build/stego test
*/

#include "jpeg.h"
#include "stego.h"

#include <cmath>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

struct Options {
    std::string key;
    int threshold = 2;
    std::vector<std::string> files;
};

Options parse(const std::vector<std::string>& args) {
    Options o;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "-k" && i + 1 < args.size())
            o.key = args[++i];
        else if (args[i] == "-p" && i + 1 < args.size())
            o.threshold = std::stoi(args[++i]);
        else
            o.files.push_back(args[i]);
    }
    return o;
}

std::vector<uint8_t> bytes(const std::string& s) {
    return {s.begin(), s.end()};
}

std::string sampling(const jpeg::Image& img) {
    std::string s;
    for (const jpeg::Component& c : img.comps)
        s += (s.empty() ? "" : " ") + std::to_string(c.h) + "x" +
             std::to_string(c.v);
    return s;
}

int cmdEncode(const std::vector<std::string>& args) {
    const Options o = parse(args);
    if (o.files.size() != 3)
        throw std::invalid_argument(
            "encode [-k ключ] [-p порог] <контейнер.jpg> <сообщение> <выход.jpg>");
    const jpeg::Image cover = jpeg::decode(stego::readFile(o.files[0]));
    const auto message = stego::readFile(o.files[1]);
    jpeg::Image img = cover;
    const size_t changed = stego::embed(img, message, o.key, o.threshold);
    stego::writeFile(o.files[2], jpeg::encode(img));

    const jpeg::Component& y = img.comps[0];
    std::printf("Изображение: %dx%d, компонент: %zu, дискретизация: %s\n",
                img.width, img.height, img.comps.size(), sampling(img).c_str());
    std::printf("Блоков яркости: %d, ёмкость: %zu байт\n", y.usedW * y.usedH,
                stego::capacity(img));
    std::printf("Сообщение: %zu байт, изменено блоков: %zu, порог P = %d\n",
                message.size(), changed, o.threshold);
    std::printf("PSNR (яркость): %.2f дБ\n", stego::psnr(cover, img));
    std::printf("Сообщение скрыто: %s\n", o.files[2].c_str());
    return 0;
}

int cmdDecode(const std::vector<std::string>& args) {
    const Options o = parse(args);
    if (o.files.size() != 2)
        throw std::invalid_argument("decode [-k ключ] <вход.jpg> <выход>");
    const jpeg::Image img = jpeg::decode(stego::readFile(o.files[0]));
    const auto message = stego::extract(img, o.key);
    stego::writeFile(o.files[1], message);
    std::printf("Извлечено %zu байт: %s\n", message.size(), o.files[1].c_str());
    return 0;
}

// Тестовое полутоновое изображение 256x256: плавные области и текстура
jpeg::Image testImage() {
    const int n = 256;
    std::vector<uint8_t> px(n * n);
    uint32_t seed = 12345;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            seed = seed * 1103515245u + 12345u;
            const double v = 100 + 0.3 * x + 50 * std::sin(x / 9.0) *
                                                 std::cos(y / 13.0) +
                             double((seed >> 16) % 21) - 10;
            px[size_t(y) * n + x] = uint8_t(std::lround(std::fmin(255, std::fmax(0, v))));
        }
    return jpeg::fromGray(n, n, px, 75);
}

bool dctInverse() {
    double in[64], freq[64], out[64], sum = 0;
    for (int i = 0; i < 64; ++i) sum += in[i] = (i * 37) % 255 - 128;
    jpeg::fdct(in, freq);
    jpeg::idct(freq, out);
    for (int i = 0; i < 64; ++i)
        if (std::fabs(in[i] - out[i]) > 1e-9) return false;
    return std::fabs(freq[0] - sum / 8) < 1e-9;  // F(0,0) = 8 * среднее
}

bool codecRoundTrip() {
    const jpeg::Image a = testImage();
    const jpeg::Image b = jpeg::decode(jpeg::encode(a));
    return a.width == b.width && a.height == b.height &&
           a.qt[0] == b.qt[0] && a.comps[0].blocks == b.comps[0].blocks;
}

bool kochZhaoBits() {
    uint32_t seed = 1;
    for (int t = 0; t < 1000; ++t) {
        jpeg::Block b{};
        seed = seed * 1103515245u + 12345u;
        b[stego::C1] = int(seed >> 16) % 13 - 6;
        b[stego::C2] = int(seed >> 8) % 13 - 6;
        const int bit = t & 1, p = 1 + t % 4;
        stego::embedBit(b, bit, p);
        const int d = std::abs(b[stego::C1]) - std::abs(b[stego::C2]);
        if (stego::extractBit(b) != bit || (bit ? -d : d) < p) return false;
    }
    return true;
}

const std::string MESSAGE =
    "Лабораторная работа №8. Метод Коха-Жао, JPEG. 0123456789";

bool embedExtract() {
    jpeg::Image img = testImage();
    stego::embed(img, bytes(MESSAGE), "ключ", 2);
    const jpeg::Image back = jpeg::decode(jpeg::encode(img));
    return stego::extract(back, "ключ") == bytes(MESSAGE);
}

bool tooLong() {
    jpeg::Image img = testImage();
    try {
        stego::embed(img, std::vector<uint8_t>(stego::capacity(img) + 1, 'A'),
                     "", 2);
    } catch (const std::runtime_error&) {
        return true;
    }
    return false;
}

bool fails(const jpeg::Image& img, const std::string& key) {
    try {
        return stego::extract(img, key) != bytes(MESSAGE);
    } catch (const std::runtime_error&) {
        return true;
    }
}

bool wrongKey() {
    jpeg::Image img = testImage();
    stego::embed(img, bytes(MESSAGE), "ключ", 2);
    return fails(img, "другой ключ");
}

bool emptyCover() { return fails(testImage(), ""); }

bool invisible() {
    const jpeg::Image cover = testImage();
    jpeg::Image img = cover;
    stego::embed(img, bytes(MESSAGE), "", 2);
    return stego::psnr(cover, img) > 35.0;
}

int cmdTest() {
    struct Case {
        const char* name;
        bool ok;
    };
    const Case cases[] = {
        {"DCT -> IDCT", dctInverse()},
        {"JPEG encode/decode", codecRoundTrip()},
        {"Koch-Zhao bit", kochZhaoBits()},
        {"Embed/extract", embedExtract()},
        {"Message too long", tooLong()},
        {"Wrong key", wrongKey()},
        {"Empty container", emptyCover()},
        {"PSNR > 35 dB", invisible()},
    };

    int failed = 0;
    for (const Case& t : cases) {
        failed += !t.ok;
        std::printf("%-24s%s\n", t.name, t.ok ? "OK" : "FAIL");
    }
    std::printf("%s\n", failed == 0 ? "Все тесты пройдены" : "Есть ошибки");
    return failed == 0 ? 0 : 1;
}

void usage() {
    std::printf(
        "stego encode [-k ключ] [-p порог] <контейнер.jpg> <сообщение> <выход.jpg>\n"
        "stego decode [-k ключ] <вход.jpg> <выход>\n"
        "stego test\n");
}

}

int main(int argc, char** argv) {
    if (argc < 2) {
        usage();
        return 1;
    }
    const std::string cmd = argv[1];
    const std::vector<std::string> args(argv + 2, argv + argc);
    try {
        if (cmd == "encode") return cmdEncode(args);
        if (cmd == "decode") return cmdDecode(args);
        if (cmd == "test") return cmdTest();
        usage();
        return 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Ошибка: %s\n", e.what());
        return 2;
    }
}
