#pragma once

#include "jpeg.h"

#include <cstdint>
#include <string>
#include <vector>

namespace stego {

constexpr int C1 = 1 * 8 + 2;
constexpr int C2 = 2 * 8 + 1;
constexpr size_t HEADER_BYTES = 8;

void embedBit(jpeg::Block& b, int bit, int threshold);
int extractBit(const jpeg::Block& b);

size_t capacity(const jpeg::Image& img);
size_t embed(jpeg::Image& img, const std::vector<uint8_t>& message,
             const std::string& key, int threshold);
std::vector<uint8_t> extract(const jpeg::Image& img, const std::string& key);

double psnr(const jpeg::Image& a, const jpeg::Image& b);
uint32_t crc32(const std::vector<uint8_t>& data);

std::vector<uint8_t> readFile(const std::string& path);
void writeFile(const std::string& path, const std::vector<uint8_t>& data);

}
