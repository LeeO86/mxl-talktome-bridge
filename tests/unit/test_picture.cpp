#include "video/picture.hpp"

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstdlib>

using namespace ttb;

namespace
{
// One pixel pair of a v210 picture: Y of both and their Cb and Cr.
struct Pair
{
    int y0;
    int y1;
    int cb;
    int cr;
};

int component(std::vector<std::uint8_t> const& v210, int width, int row, int index)
{
    // `index` counts Cb Y Cr Y Cb Y Cr Y … in the line.
    auto const* p = v210.data() + static_cast<std::size_t>(row) * v210Stride(width) + index / 3 * 4;
    std::uint32_t const word = p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
    return static_cast<int>((word >> (10 * (index % 3))) & 0x3FF);
}

Pair at(std::vector<std::uint8_t> const& v210, int width, int x, int row)
{
    int const base = x / 2 * 4;
    return {component(v210, width, row, base + 1), component(v210, width, row, base + 3), component(v210, width, row, base), component(v210, width, row, base + 2)};
}

// 8-bit Y'CbCr of an R'G'B' colour (0..1), by the textbook.
std::array<int, 3> encode(double r, double g, double b, double kr, double kb, bool full)
{
    double const y = kr * r + (1 - kr - kb) * g + kb * b;
    double const pb = (b - y) / (2 * (1 - kb));
    double const pr = (r - y) / (2 * (1 - kr));
    auto const round = [](double v) { return static_cast<int>(std::lround(v)); };
    return full ? std::array{round(255 * y), round(128 + 255 * pb), round(128 + 255 * pr)} : std::array{round(16 + 219 * y), round(128 + 224 * pb), round(128 + 224 * pr)};
}
} // namespace

TEST_CASE("the picture keeps its shape")
{
    auto const check = [](Placement p, int x, int y, int w, int h) {
        CHECK(p.x == x);
        CHECK(p.y == y);
        CHECK(p.width == w);
        CHECK(p.height == h);
    };
    check(fitPicture(1280, 720, 1, 1, 1920, 1080), 0, 0, 1920, 1080);
    check(fitPicture(320, 180, 0, 1, 1280, 720), 0, 0, 1280, 720); // no pixel aspect ratio given
    check(fitPicture(640, 480, 1, 1, 1920, 1080), 240, 0, 1440, 1080);
    check(fitPicture(720, 576, 16, 15, 1920, 1080), 240, 0, 1440, 1080);
    check(fitPicture(720, 1280, 1, 1, 1920, 1080), 656, 0, 608, 1080); // a phone, upright
    check(fitPicture(1920, 800, 1, 1, 1920, 1080), 0, 140, 1920, 800);
    for (int w = 16; w < 3000; w += 37)
    {
        auto const p = fitPicture(w, 500, 1, 1, 1280, 720);
        CHECK(p.x % 2 == 0);
        CHECK(p.width % 4 == 0);
        CHECK(p.x + p.width <= 1280);
        CHECK(p.y + p.height <= 720);
    }
}

TEST_CASE("colours: BT.601, BT.709 and BT.2020, full and limited range")
{
    struct Kind
    {
        YuvMatrix matrix;
        double kr;
        double kb;
    };
    for (auto const& kind : {Kind{YuvMatrix::Bt601, 0.299, 0.114}, Kind{YuvMatrix::Bt709, 0.2126, 0.0722}, Kind{YuvMatrix::Bt2020, 0.2627, 0.0593}})
    {
        for (bool const full : {false, true})
        {
            for (int c = 0; c < 27; ++c)
            {
                double const r = c % 3 / 2.0;
                double const g = c / 3 % 3 / 2.0;
                double const b = c / 9 / 2.0;
                auto const in = encode(r, g, b, kind.kr, kind.kb, full);
                auto const want = encode(r, g, b, 0.2126, 0.0722, false);
                std::vector<std::uint16_t> y(12 * 4, static_cast<std::uint16_t>(in[0] * 4));
                std::vector<std::uint16_t> cb(6 * 4, static_cast<std::uint16_t>(in[1] * 4));
                std::vector<std::uint16_t> cr(6 * 4, static_cast<std::uint16_t>(in[2] * 4));
                std::vector<std::uint8_t> out(v210Stride(12) * 4);
                writeV210({y.data(), cb.data(), cr.data(), 12, 6}, {0, 0, 12, 4}, ColourTransform(kind.matrix, full), 12, 4, out.data());
                auto const got = at(out, 12, 4, 2);
                CHECK(std::abs(got.y0 - want[0] * 4) <= 6);
                CHECK(std::abs(got.y1 - got.y0) <= 1);
                CHECK(std::abs(got.cb - want[1] * 4) <= 6);
                CHECK(std::abs(got.cr - want[2] * 4) <= 6);
            }
        }
    }
}

TEST_CASE("v210: every pixel at its place, bars around, legal levels")
{
    int const width = 1280; // the last group of 6 is not full
    std::vector<std::uint8_t> out(v210Stride(width) * 8, 0xFF);
    Placement const place{4, 2, 1272, 4};
    std::vector<std::uint16_t> y(1272 * 4);
    std::vector<std::uint16_t> cb(636 * 4);
    std::vector<std::uint16_t> cr(636 * 4);
    for (int i = 0; i < 1272 * 4; ++i)
    {
        y[static_cast<std::size_t>(i)] = static_cast<std::uint16_t>(100 + i % 700);
    }
    for (int i = 0; i < 636 * 4; ++i)
    {
        cb[static_cast<std::size_t>(i)] = static_cast<std::uint16_t>(200 + i % 500);
        cr[static_cast<std::size_t>(i)] = static_cast<std::uint16_t>(800 - i % 500);
    }
    y[0] = 0;
    y[1] = 1023;
    writeV210({y.data(), cb.data(), cr.data(), 1272, 636}, place, ColourTransform(YuvMatrix::Bt709, false), width, 8, out.data());
    for (int row = 0; row < 8; ++row)
    {
        for (int x = 0; x < width; x += 2)
        {
            auto const got = at(out, width, x, row);
            if (row < 2 || row >= 6 || x < 4 || x >= 1276)
            {
                CHECK((got.y0 == 64 && got.y1 == 64 && got.cb == 512 && got.cr == 512));
                continue;
            }
            auto const i = static_cast<std::size_t>((row - 2) * 1272 + x - 4);
            auto const legal = [](int v) { return std::min(std::max(v, 4), 1019); };
            CHECK((got.y0 == legal(y[i]) && got.y1 == legal(y[i + 1])));
            CHECK((got.cb == cb[i / 2] && got.cr == cr[i / 2]));
        }
    }
    auto const black = blackV210(1920, 1080);
    CHECK(black.size() == 5120 * 1080);
    auto const corner = at(black, 1920, 1918, 1079);
    CHECK((corner.y1 == 64 && corner.cb == 512 && corner.cr == 512));
}

TEST_CASE("a turned plane")
{
    // 1 2 3
    // 4 5 6
    std::vector<std::uint8_t> const in{1, 2, 3, 0, 4, 5, 6, 0}; // with a gap after each line
    std::vector<std::uint8_t> out(6);
    turnPlane(in.data(), 4, 3, 2, 90, out.data());
    CHECK(out == std::vector<std::uint8_t>{4, 1, 5, 2, 6, 3});
    turnPlane(in.data(), 4, 3, 2, 180, out.data());
    CHECK(out == std::vector<std::uint8_t>{6, 5, 4, 3, 2, 1});
    turnPlane(in.data(), 4, 3, 2, 270, out.data());
    CHECK(out == std::vector<std::uint8_t>{3, 6, 2, 5, 1, 4});
}
