#include "jpeg.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <functional>
#include <stdexcept>
#include <string>

namespace jpeg {

const int ZIGZAG[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

namespace {

[[noreturn]] void bad(const std::string& what) {
    throw std::runtime_error("JPEG: " + what);
}

int ceilDiv(int a, int b) { return (a + b - 1) / b; }

void layout(Image& img) {
    if (img.width <= 0 || img.height <= 0 || img.comps.empty())
        bad("неверный заголовок кадра");
    img.hmax = img.vmax = 1;
    for (const Component& c : img.comps) {
        if (c.h < 1 || c.h > 4 || c.v < 1 || c.v > 4 || c.tq > 3)
            bad("неверные параметры компоненты");
        img.hmax = std::max(img.hmax, c.h);
        img.vmax = std::max(img.vmax, c.v);
    }
    img.mcusX = ceilDiv(img.width, 8 * img.hmax);
    img.mcusY = ceilDiv(img.height, 8 * img.vmax);
    for (Component& c : img.comps) {
        c.blocksW = img.mcusX * c.h;
        c.blocksH = img.mcusY * c.v;
        c.usedW = ceilDiv(ceilDiv(img.width * c.h, img.hmax), 8);
        c.usedH = ceilDiv(ceilDiv(img.height * c.v, img.vmax), 8);
        c.blocks.assign(size_t(c.blocksW) * c.blocksH, Block{});
    }
}

// ---------------------------------------------------------------------------
// Коды Хаффмана

struct Huffman {
    std::array<int, 17> bits{};    // число кодов длины 1..16
    std::vector<uint8_t> vals;     // символы в порядке возрастания кодов
    int mincode[17]{}, maxcode[17]{}, valptr[17]{};
    std::array<uint32_t, 256> code{};
    std::array<int, 256> size{};

    void build() {
        int c = 0, k = 0;
        for (int l = 1; l <= 16; ++l) {
            valptr[l] = k;
            mincode[l] = c;
            for (int i = 0; i < bits[l]; ++i, ++k, ++c) {
                code[vals[k]] = uint32_t(c);
                size[vals[k]] = l;
            }
            maxcode[l] = bits[l] ? c - 1 : -1;
            c <<= 1;
        }
    }
};

// Построение оптимальной таблицы по частотам символов (ISO/IEC 10918-1, K.2)
Huffman optimalTable(const std::array<long, 256>& counts) {
    long freq[257];
    int codesize[257] = {}, others[257];
    std::copy(counts.begin(), counts.end(), freq);
    freq[256] = 1;  // резерв, чтобы не было кода из одних единиц
    std::fill(others, others + 257, -1);
    while (true) {
        int c1 = -1, c2 = -1;
        long v = LONG_MAX;
        for (int i = 0; i <= 256; ++i)
            if (freq[i] && freq[i] <= v) v = freq[i], c1 = i;
        v = LONG_MAX;
        for (int i = 0; i <= 256; ++i)
            if (freq[i] && freq[i] <= v && i != c1) v = freq[i], c2 = i;
        if (c2 < 0) break;
        freq[c1] += freq[c2];
        freq[c2] = 0;
        for (++codesize[c1]; others[c1] >= 0; ++codesize[c1])
            c1 = others[c1];
        others[c1] = c2;
        for (++codesize[c2]; others[c2] >= 0; ++codesize[c2])
            c2 = others[c2];
    }
    int bits[33] = {};
    for (int i = 0; i <= 256; ++i)
        if (codesize[i]) ++bits[std::min(codesize[i], 32)];
    for (int i = 32; i > 16; --i)
        while (bits[i] > 0) {
            int j = i - 2;
            while (bits[j] == 0) --j;
            bits[i] -= 2;
            bits[i - 1]++;
            bits[j + 1] += 2;
            bits[j]--;
        }
    int last = 16;
    while (bits[last] == 0) --last;
    bits[last]--;  // убрать резервный символ

    Huffman t;
    for (int l = 1; l <= 16; ++l) t.bits[l] = bits[l];
    for (int len = 1; len <= 32; ++len)
        for (int s = 0; s < 256; ++s)
            if (codesize[s] == len) t.vals.push_back(uint8_t(s));
    t.build();
    return t;
}

// ---------------------------------------------------------------------------
// Чтение энтропийно-кодированных данных

class BitReader {
public:
    BitReader(const std::vector<uint8_t>& d, size_t pos) : d_(d), pos_(pos) {}

    int bit() {
        if (n_ == 0) fill();
        --n_;
        return (acc_ >> n_) & 1;
    }

    int receive(int s) {
        int v = 0;
        for (int i = 0; i < s; ++i) v = (v << 1) | bit();
        return v;
    }

    int decode(const Huffman& t) {
        if (t.vals.empty()) bad("не задана таблица Хаффмана");
        int c = 0;
        for (int l = 1; l <= 16; ++l) {
            c = (c << 1) | bit();
            if (c <= t.maxcode[l]) return t.vals[t.valptr[l] + c - t.mincode[l]];
        }
        bad("неверный код Хаффмана");
    }

    void restart() {
        n_ = 0;
        while (pos_ + 1 < d_.size() &&
               !(d_[pos_] == 0xFF && d_[pos_ + 1] >= 0xD0 && d_[pos_ + 1] <= 0xD7))
            ++pos_;
        pos_ += 2;
    }

    size_t position() const { return pos_; }

private:
    void fill() {
        acc_ = 0;
        n_ = 8;
        if (pos_ >= d_.size()) return;
        const uint8_t b = d_[pos_];
        if (b != 0xFF) {
            acc_ = b, ++pos_;
        } else if (pos_ + 1 < d_.size() && d_[pos_ + 1] == 0x00) {
            acc_ = 0xFF, pos_ += 2;  // байт-заполнитель 0xFF 0x00
        }  // иначе встретился маркер: дополняем нулями
    }

    const std::vector<uint8_t>& d_;
    size_t pos_;
    uint32_t acc_ = 0;
    int n_ = 0;
};

int extend(int v, int s) {
    return s && v < (1 << (s - 1)) ? v - (1 << s) + 1 : v;
}

void decodeBlock(BitReader& br, Block& b, int& pred, const Huffman& dc,
                 const Huffman& ac) {
    b.fill(0);
    const int s = br.decode(dc);
    if (s > 11) bad("неверная категория DC");
    pred += extend(br.receive(s), s);
    b[0] = pred;
    for (int k = 1; k < 64;) {
        const int rs = br.decode(ac), r = rs >> 4, sz = rs & 15;
        if (sz == 0) {
            if (r != 15) break;  // EOB
            k += 16;             // ZRL
            continue;
        }
        k += r;
        if (k > 63) bad("выход за пределы блока");
        b[ZIGZAG[k]] = extend(br.receive(sz), sz);
        ++k;
    }
}

struct ScanComp {
    int index, td, ta;
};

size_t decodeScan(Image& img, const std::vector<ScanComp>& sc,
                  const Huffman dc[4], const Huffman ac[4], int restart,
                  const std::vector<uint8_t>& d, size_t pos) {
    BitReader br(d, pos);
    std::vector<int> pred(sc.size(), 0);
    const bool single = sc.size() == 1;
    const Component& first = img.comps[size_t(sc[0].index)];
    const int mcusX = single ? first.usedW : img.mcusX;
    const int mcusY = single ? first.usedH : img.mcusY;
    for (int m = 0; m < mcusX * mcusY; ++m) {
        if (restart && m && m % restart == 0) {
            br.restart();
            std::fill(pred.begin(), pred.end(), 0);
        }
        const int mx = m % mcusX, my = m / mcusX;
        for (size_t i = 0; i < sc.size(); ++i) {
            Component& c = img.comps[size_t(sc[i].index)];
            const Huffman &tdc = dc[sc[i].td], &tac = ac[sc[i].ta];
            if (single) {
                decodeBlock(br, c.at(mx, my), pred[i], tdc, tac);
                continue;
            }
            for (int y = 0; y < c.v; ++y)
                for (int x = 0; x < c.h; ++x)
                    decodeBlock(br, c.at(mx * c.h + x, my * c.v + y), pred[i],
                                tdc, tac);
        }
    }
    return br.position();
}

// ---------------------------------------------------------------------------
// Запись

class BitWriter {
public:
    explicit BitWriter(std::vector<uint8_t>& out) : out_(out) {}

    void put(uint32_t code, int size) {
        for (int i = size - 1; i >= 0; --i) {
            acc_ = (acc_ << 1) | ((code >> i) & 1);
            if (++n_ == 8) emit();
        }
    }

    void flush() {
        while (n_ != 0) put(1, 1);
    }

private:
    void emit() {
        out_.push_back(uint8_t(acc_));
        if (acc_ == 0xFF) out_.push_back(0x00);
        acc_ = 0;
        n_ = 0;
    }

    std::vector<uint8_t>& out_;
    uint32_t acc_ = 0;
    int n_ = 0;
};

int category(int v) {
    int s = 0;
    for (v = std::abs(v); v; v >>= 1) ++s;
    return s;
}

// Обход всех блоков в порядке записи с выдачей символов:
// emit(таблица 0..3 = DC0, DC1, AC0, AC1, символ, значение, число бит)
void walk(const Image& img,
          const std::function<void(int, int, int, int)>& emit) {
    std::vector<int> pred(img.comps.size(), 0);
    auto block = [&](size_t ci, const Block& b) {
        const int t = ci == 0 ? 0 : 1;
        const int diff = b[0] - pred[ci];
        pred[ci] = b[0];
        const int s = category(diff);
        if (s > 11) bad("слишком большой коэффициент DC");
        emit(t, s, diff, s);
        int run = 0;
        for (int k = 1; k < 64; ++k) {
            const int v = b[ZIGZAG[k]];
            if (v == 0) {
                ++run;
                continue;
            }
            for (; run > 15; run -= 16) emit(2 + t, 0xF0, 0, 0);
            const int sz = category(v);
            if (sz > 10) bad("слишком большой коэффициент AC");
            emit(2 + t, (run << 4) | sz, v, sz);
            run = 0;
        }
        if (run) emit(2 + t, 0x00, 0, 0);
    };
    if (img.comps.size() == 1) {
        const Component& c = img.comps[0];
        for (int by = 0; by < c.usedH; ++by)
            for (int bx = 0; bx < c.usedW; ++bx) block(0, c.at(bx, by));
        return;
    }
    for (int my = 0; my < img.mcusY; ++my)
        for (int mx = 0; mx < img.mcusX; ++mx)
            for (size_t ci = 0; ci < img.comps.size(); ++ci) {
                const Component& c = img.comps[ci];
                for (int y = 0; y < c.v; ++y)
                    for (int x = 0; x < c.h; ++x)
                        block(ci, c.at(mx * c.h + x, my * c.v + y));
            }
}

void put16(std::vector<uint8_t>& out, int v) {
    out.push_back(uint8_t(v >> 8));
    out.push_back(uint8_t(v));
}

void segment(std::vector<uint8_t>& out, int marker,
             const std::vector<uint8_t>& body) {
    out.push_back(0xFF);
    out.push_back(uint8_t(marker));
    put16(out, int(body.size()) + 2);
    out.insert(out.end(), body.begin(), body.end());
}

const double PI = std::acos(-1.0);

const std::array<std::array<double, 8>, 8>& cosTable() {
    static const auto t = [] {
        std::array<std::array<double, 8>, 8> c{};
        for (int u = 0; u < 8; ++u)
            for (int x = 0; x < 8; ++x)
                c[u][x] = (u ? 0.5 : 0.5 / std::sqrt(2.0)) *
                          std::cos((2 * x + 1) * u * PI / 16);
        return c;
    }();
    return t;
}

}  // namespace

// ---------------------------------------------------------------------------

Image decode(const std::vector<uint8_t>& d) {
    auto u8 = [&](size_t p) -> int {
        if (p >= d.size()) bad("неожиданный конец файла");
        return d[p];
    };
    auto u16 = [&](size_t p) { return (u8(p) << 8) | u8(p + 1); };

    if (d.size() < 4 || u16(0) != 0xFFD8) bad("файл не является изображением");
    Image img;
    Huffman dc[4], ac[4];
    int restart = 0;
    bool frame = false, scanned = false;
    size_t pos = 2;
    while (true) {
        if (u8(pos) != 0xFF) bad("ожидался маркер");
        while (u8(pos) == 0xFF) ++pos;
        const int marker = u8(pos++);
        if (marker == 0xD9) break;  // EOI
        if ((marker >= 0xD0 && marker <= 0xD7) || marker == 0x01) continue;
        const size_t seg = pos + 2, end = pos + size_t(u16(pos));
        if (end > d.size()) bad("сегмент выходит за конец файла");

        if (marker == 0xDB) {  // DQT
            for (size_t p = seg; p < end;) {
                const int pq = u8(p) >> 4, tq = u8(p) & 15;
                ++p;
                if (tq > 3) bad("неверный номер таблицы квантования");
                for (int k = 0; k < 64; ++k, p += pq ? 2 : 1)
                    img.qt[tq][ZIGZAG[k]] = pq ? u16(p) : u8(p);
            }
        } else if (marker == 0xC0 || marker == 0xC1) {  // SOF0, SOF1
            if (u8(seg) != 8) bad("поддерживается только точность 8 бит");
            img.height = u16(seg + 1);
            img.width = u16(seg + 3);
            const int n = u8(seg + 5);
            img.comps.assign(size_t(n), Component{});
            for (int i = 0; i < n; ++i) {
                Component& c = img.comps[size_t(i)];
                c.id = u8(seg + 6 + 3 * i);
                c.h = u8(seg + 7 + 3 * i) >> 4;
                c.v = u8(seg + 7 + 3 * i) & 15;
                c.tq = u8(seg + 8 + 3 * i);
            }
            layout(img);
            frame = true;
        } else if (marker >= 0xC2 && marker <= 0xCF && marker != 0xC4 &&
                   marker != 0xC8 && marker != 0xCC) {
            bad("поддерживается только базовый (baseline) JPEG");
        } else if (marker == 0xC4) {  // DHT
            for (size_t p = seg; p < end;) {
                const int tc = u8(p) >> 4, th = u8(p) & 15;
                if (tc > 1 || th > 3) bad("неверная таблица Хаффмана");
                Huffman& t = tc ? ac[th] : dc[th];
                int total = 0;
                for (int l = 1; l <= 16; ++l) total += t.bits[l] = u8(p + size_t(l));
                p += 17;
                if (p + size_t(total) > end) bad("неверная таблица Хаффмана");
                t.vals.assign(d.begin() + long(p), d.begin() + long(p) + total);
                p += size_t(total);
                t.build();
            }
        } else if (marker == 0xDD) {  // DRI
            restart = u16(seg);
        } else if (marker == 0xDA) {  // SOS
            if (!frame) bad("скан до заголовка кадра");
            const int ns = u8(seg);
            std::vector<ScanComp> sc;
            for (int i = 0; i < ns; ++i) {
                const int id = u8(seg + 1 + 2 * size_t(i));
                const int t = u8(seg + 2 + 2 * size_t(i));
                int index = -1;
                for (size_t j = 0; j < img.comps.size(); ++j)
                    if (img.comps[j].id == id) index = int(j);
                if (index < 0 || (t >> 4) > 3 || (t & 15) > 3)
                    bad("неверный заголовок скана");
                sc.push_back({index, t >> 4, t & 15});
            }
            if (sc.empty()) bad("пустой скан");
            pos = decodeScan(img, sc, dc, ac, restart, d, end);
            scanned = true;
            while (pos + 1 < d.size() &&
                   !(d[pos] == 0xFF && d[pos + 1] != 0x00 &&
                     !(d[pos + 1] >= 0xD0 && d[pos + 1] <= 0xD7)))
                ++pos;
            continue;
        }
        pos = end;
    }
    if (!frame || !scanned) bad("нет данных изображения");
    return img;
}

std::vector<uint8_t> encode(const Image& img) {
    std::array<std::array<long, 256>, 4> freq{};
    walk(img, [&](int t, int sym, int, int) { ++freq[size_t(t)][size_t(sym)]; });
    Huffman tables[4];
    for (int t = 0; t < 4; ++t)
        if (std::any_of(freq[t].begin(), freq[t].end(), [](long f) { return f; }))
            tables[t] = optimalTable(freq[size_t(t)]);

    std::vector<uint8_t> out = {0xFF, 0xD8};
    segment(out, 0xE0, {'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0});

    bool used[4] = {}, wide = false;
    for (const Component& c : img.comps) used[c.tq] = true;
    for (int t = 0; t < 4; ++t) {
        if (!used[t]) continue;
        const bool w = *std::max_element(img.qt[t].begin(), img.qt[t].end()) > 255;
        wide = wide || w;
        std::vector<uint8_t> body = {uint8_t((w ? 0x10 : 0) | t)};
        for (int k = 0; k < 64; ++k) {
            const int q = img.qt[t][ZIGZAG[k]];
            if (w) body.push_back(uint8_t(q >> 8));
            body.push_back(uint8_t(q));
        }
        segment(out, 0xDB, body);
    }

    std::vector<uint8_t> sof = {8, uint8_t(img.height >> 8), uint8_t(img.height),
                                uint8_t(img.width >> 8), uint8_t(img.width),
                                uint8_t(img.comps.size())};
    for (const Component& c : img.comps) {
        sof.push_back(uint8_t(c.id));
        sof.push_back(uint8_t((c.h << 4) | c.v));
        sof.push_back(uint8_t(c.tq));
    }
    segment(out, wide ? 0xC1 : 0xC0, sof);

    for (int t = 0; t < 4; ++t) {
        if (tables[t].vals.empty()) continue;
        std::vector<uint8_t> body = {uint8_t(((t >> 1) << 4) | (t & 1))};
        for (int l = 1; l <= 16; ++l) body.push_back(uint8_t(tables[t].bits[l]));
        body.insert(body.end(), tables[t].vals.begin(), tables[t].vals.end());
        segment(out, 0xC4, body);
    }

    std::vector<uint8_t> sos = {uint8_t(img.comps.size())};
    for (size_t i = 0; i < img.comps.size(); ++i) {
        sos.push_back(uint8_t(img.comps[i].id));
        sos.push_back(i == 0 ? 0x00 : 0x11);
    }
    sos.insert(sos.end(), {0, 63, 0});
    segment(out, 0xDA, sos);

    BitWriter bw(out);
    walk(img, [&](int t, int sym, int value, int nbits) {
        const Huffman& h = tables[t];
        bw.put(h.code[size_t(sym)], h.size[size_t(sym)]);
        if (nbits)
            bw.put(uint32_t(value < 0 ? value + (1 << nbits) - 1 : value), nbits);
    });
    bw.flush();
    out.push_back(0xFF);
    out.push_back(0xD9);
    return out;
}

void fdct(const double in[64], double out[64]) {
    const auto& c = cosTable();
    double tmp[64];
    for (int u = 0; u < 8; ++u)
        for (int y = 0; y < 8; ++y) {
            double s = 0;
            for (int x = 0; x < 8; ++x) s += c[u][x] * in[y * 8 + x];
            tmp[y * 8 + u] = s;
        }
    for (int v = 0; v < 8; ++v)
        for (int u = 0; u < 8; ++u) {
            double s = 0;
            for (int y = 0; y < 8; ++y) s += c[v][y] * tmp[y * 8 + u];
            out[v * 8 + u] = s;
        }
}

void idct(const double in[64], double out[64]) {
    const auto& c = cosTable();
    double tmp[64];
    for (int v = 0; v < 8; ++v)
        for (int x = 0; x < 8; ++x) {
            double s = 0;
            for (int u = 0; u < 8; ++u) s += c[u][x] * in[v * 8 + u];
            tmp[v * 8 + x] = s;
        }
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) {
            double s = 0;
            for (int v = 0; v < 8; ++v) s += c[v][y] * tmp[v * 8 + x];
            out[y * 8 + x] = s;
        }
}

Image fromGray(int width, int height, const std::vector<uint8_t>& pixels,
               int quality) {
    static const int base[64] = {
        16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,
        14, 13, 16, 24, 40,  57,  69,  56,  14, 17, 22, 29, 51,  87,  80,  62,
        18, 22, 37, 56, 68,  109, 103, 77,  24, 35, 55, 64, 81,  104, 113, 92,
        49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
    if (pixels.size() != size_t(width) * size_t(height))
        bad("неверный размер массива пикселей");
    quality = std::clamp(quality, 1, 100);
    const int scale = quality < 50 ? 5000 / quality : 200 - 2 * quality;

    Image img;
    img.width = width;
    img.height = height;
    img.comps.push_back(Component{});
    img.comps[0].id = 1;
    for (int i = 0; i < 64; ++i)
        img.qt[0][i] = std::clamp((base[i] * scale + 50) / 100, 1, 255);
    layout(img);

    Component& c = img.comps[0];
    for (int by = 0; by < c.blocksH; ++by)
        for (int bx = 0; bx < c.blocksW; ++bx) {
            double in[64], out[64];
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x) {
                    const int px = std::min(bx * 8 + x, width - 1);
                    const int py = std::min(by * 8 + y, height - 1);
                    in[y * 8 + x] = pixels[size_t(py) * width + px] - 128.0;
                }
            fdct(in, out);
            for (int i = 0; i < 64; ++i)
                c.at(bx, by)[i] = int(std::lround(out[i] / img.qt[0][i]));
        }
    return img;
}

std::vector<uint8_t> lumaPlane(const Image& img) {
    const Component& c = img.comps[0];
    const int w = (img.width * c.h + img.hmax - 1) / img.hmax;
    const int h = (img.height * c.v + img.vmax - 1) / img.vmax;
    std::vector<uint8_t> plane(size_t(w) * size_t(h));
    for (int by = 0; by < c.usedH; ++by)
        for (int bx = 0; bx < c.usedW; ++bx) {
            double in[64], out[64];
            for (int i = 0; i < 64; ++i)
                in[i] = double(c.at(bx, by)[i]) * img.qt[c.tq][i];
            idct(in, out);
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x) {
                    const int px = bx * 8 + x, py = by * 8 + y;
                    if (px >= w || py >= h) continue;
                    const long v = std::lround(out[y * 8 + x] + 128.0);
                    plane[size_t(py) * w + px] = uint8_t(std::clamp(v, 0L, 255L));
                }
        }
    return plane;
}

}
