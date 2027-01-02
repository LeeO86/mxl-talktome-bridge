#include "video/picture.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ttb
{
namespace
{
constexpr int kShift = 14;
constexpr int kBlackY = 64;
constexpr int kNoColour = 512;

struct Weights
{
    double kr;
    double kb;
};

Weights weightsOf(YuvMatrix matrix)
{
    switch (matrix)
    {
    case YuvMatrix::Bt601:
        return {0.299, 0.114};
    case YuvMatrix::Bt2020:
        return {0.2627, 0.0593};
    case YuvMatrix::Bt709:
        break;
    }
    return {0.2126, 0.0722};
}

// SDI keeps 0–3 and 1020–1023 for the timing.
std::uint16_t legal(int value)
{
    return static_cast<std::uint16_t>(std::clamp(value, 4, 1019));
}

void put32le(std::uint8_t* p, std::uint32_t v)
{
    p[0] = static_cast<std::uint8_t>(v);
    p[1] = static_cast<std::uint8_t>(v >> 8);
    p[2] = static_cast<std::uint8_t>(v >> 16);
    p[3] = static_cast<std::uint8_t>(v >> 24);
}

// 6 pixels in 16 bytes: Cb0 Y0 Cr0 | Y1 Cb1 Y2 | Cr1 Y3 Cb2 | Y4 Cr2 Y5. `y` has room for a multiple of 6.
void packLine(std::uint16_t const* y, std::uint16_t const* cb, std::uint16_t const* cr, int width, std::uint8_t* out)
{
    auto const word = [](std::uint32_t a, std::uint32_t b, std::uint32_t c) { return a | (b << 10) | (c << 20); };
    for (int x = 0; x < width; x += 6, y += 6, cb += 3, cr += 3, out += 16)
    {
        put32le(out, word(cb[0], y[0], cr[0]));
        put32le(out + 4, word(y[1], cb[1], y[2]));
        put32le(out + 8, word(cr[1], y[3], cb[2]));
        put32le(out + 12, word(y[4], cr[2], y[5]));
    }
}
} // namespace

Placement fitPicture(int width, int height, int sarNum, int sarDen, int outWidth, int outHeight)
{
    if (width <= 0 || height <= 0)
    {
        return {0, 0, outWidth, outHeight};
    }
    double const pixel = sarNum > 0 && sarDen > 0 ? static_cast<double>(sarNum) / sarDen : 1.0;
    double const aspect = std::clamp(width * pixel / height, 0.05, 20.0);
    Placement p;
    p.width = outWidth;
    p.height = outHeight;
    if (aspect * outHeight < outWidth)
    {
        p.width = std::clamp(static_cast<int>(std::lround(aspect * outHeight / 4.0)) * 4, 4, outWidth);
    }
    else
    {
        p.height = std::clamp(static_cast<int>(std::lround(outWidth / aspect / 2.0)) * 2, 2, outHeight);
    }
    p.x = (outWidth - p.width) / 2;
    p.y = (outHeight - p.height) / 2;
    return p;
}

ColourTransform::ColourTransform(YuvMatrix matrix, bool fullRange)
{
    identity = matrix == YuvMatrix::Bt709 && !fullRange;
    auto const in = weightsOf(matrix);
    auto const out = weightsOf(YuvMatrix::Bt709);
    // R', G', B' from y (0..1), pb and pr (−0.5..0.5), then the BT.709 sums of them. Grey stays grey, so y
    // does not appear in the colour differences.
    double const rPr = 2 * (1 - in.kr);
    double const bPb = 2 * (1 - in.kb);
    double const inKg = 1 - in.kr - in.kb;
    double const gPr = -rPr * in.kr / inKg;
    double const gPb = -bPb * in.kb / inKg;
    double const outKg = 1 - out.kr - out.kb;
    double const yPb = outKg * gPb + out.kb * bPb;
    double const yPr = out.kr * rPr + outKg * gPr;
    double const bScale = 1 / (2 * (1 - out.kb));
    double const rScale = 1 / (2 * (1 - out.kr));
    // One step of the input as a part of the whole range: 8-bit values times 4.
    double const yStep = fullRange ? 1 / 1020.0 : 1 / 876.0;
    double const cStep = fullRange ? 1 / 1020.0 : 1 / 896.0;
    double const one = 1 << kShift;
    auto const fixed = [&](double v) { return static_cast<int>(std::lround(v * one)); };
    yScale = fixed(876 * yStep);
    yCb = fixed(876 * yPb * cStep);
    yCr = fixed(876 * yPr * cStep);
    cbCb = fixed(896 * (bPb - yPb) * bScale * cStep);
    cbCr = fixed(896 * -yPr * bScale * cStep);
    crCb = fixed(896 * -yPb * rScale * cStep);
    crCr = fixed(896 * (rPr - yPr) * rScale * cStep);
    yOffset = kBlackY * (1 << kShift) - (fullRange ? 0 : kBlackY * yScale) + (1 << (kShift - 1));
}

std::size_t v210Stride(int width)
{
    return static_cast<std::size_t>((width + 47) / 48) * 128;
}

std::vector<std::uint8_t> blackV210(int width, int height)
{
    std::vector<std::uint8_t> out(v210Stride(width) * static_cast<std::size_t>(height));
    writeV210({}, {0, 0, 0, 0}, ColourTransform(YuvMatrix::Bt709, false), width, height, out.data());
    return out;
}

void writeV210(Planar422 const& in, Placement const& place, ColourTransform const& t, int outWidth, int outHeight, std::uint8_t* out)
{
    std::size_t const stride = v210Stride(outWidth);
    std::size_t const lineBytes = static_cast<std::size_t>((outWidth + 5) / 6) * 16;
    std::size_t const pixels = static_cast<std::size_t>((outWidth + 5) / 6) * 6;
    std::vector<std::uint16_t> y(pixels, kBlackY);
    std::vector<std::uint16_t> cb(pixels / 2, kNoColour);
    std::vector<std::uint16_t> cr(pixels / 2, kNoColour);
    std::vector<std::uint8_t> black(stride, 0);
    packLine(y.data(), cb.data(), cr.data(), outWidth, black.data());
    int const pairs = place.width / 2;
    // The part of the luma that comes from the colour, at every colour sample and one after the last.
    std::vector<int> shift(static_cast<std::size_t>(pairs) + 1);
    constexpr int half = 1 << (kShift - 1);
    for (int row = 0; row < outHeight; ++row)
    {
        auto* line = out + static_cast<std::size_t>(row) * stride;
        int const from = row - place.y;
        if (from < 0 || from >= place.height || pairs == 0)
        {
            std::memcpy(line, black.data(), stride);
            continue;
        }
        auto const* inY = in.y + static_cast<std::size_t>(from) * in.yStride;
        auto const* inCb = in.cb + static_cast<std::size_t>(from) * in.cStride;
        auto const* inCr = in.cr + static_cast<std::size_t>(from) * in.cStride;
        auto* outY = y.data() + place.x;
        auto* outCb = cb.data() + place.x / 2;
        auto* outCr = cr.data() + place.x / 2;
        if (t.identity)
        {
            for (int i = 0; i < 2 * pairs; ++i)
            {
                outY[i] = legal(inY[i]);
            }
            for (int i = 0; i < pairs; ++i)
            {
                outCb[i] = legal(inCb[i]);
                outCr[i] = legal(inCr[i]);
            }
        }
        else
        {
            for (int i = 0; i < pairs; ++i)
            {
                int const b = inCb[i] - kNoColour;
                int const r = inCr[i] - kNoColour;
                shift[static_cast<std::size_t>(i)] = t.yCb * b + t.yCr * r;
                outCb[i] = legal(kNoColour + ((t.cbCb * b + t.cbCr * r + half) >> kShift));
                outCr[i] = legal(kNoColour + ((t.crCb * b + t.crCr * r + half) >> kShift));
            }
            shift[static_cast<std::size_t>(pairs)] = shift[static_cast<std::size_t>(pairs) - 1];
            for (int i = 0; i < pairs; ++i)
            {
                // The colour sits on the even pixels; between two of them it is their mean.
                int const here = shift[static_cast<std::size_t>(i)];
                int const next = shift[static_cast<std::size_t>(i) + 1];
                outY[2 * i] = legal((t.yScale * inY[2 * i] + here + t.yOffset) >> kShift);
                outY[2 * i + 1] = legal((t.yScale * inY[2 * i + 1] + (here + next) / 2 + t.yOffset) >> kShift);
            }
        }
        packLine(y.data(), cb.data(), cr.data(), outWidth, line);
        if (lineBytes < stride)
        {
            std::memset(line + lineBytes, 0, stride - lineBytes);
        }
    }
}

void turnPlane(std::uint8_t const* in, std::ptrdiff_t stride, int width, int height, int degrees, std::uint8_t* out)
{
    for (int row = 0; row < height; ++row)
    {
        auto const* line = in + row * stride;
        for (int x = 0; x < width; ++x)
        {
            std::ptrdiff_t at = 0;
            if (degrees == 90)
            {
                at = static_cast<std::ptrdiff_t>(x) * height + (height - 1 - row);
            }
            else if (degrees == 180)
            {
                at = static_cast<std::ptrdiff_t>(height - 1 - row) * width + (width - 1 - x);
            }
            else
            {
                at = static_cast<std::ptrdiff_t>(width - 1 - x) * height + row;
            }
            out[at] = line[x];
        }
    }
}
} // namespace ttb
