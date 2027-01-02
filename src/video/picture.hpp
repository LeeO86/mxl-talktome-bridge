#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ttb
{
// Where a scaled picture sits in the output raster.
struct Placement
{
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};
// The biggest place for a picture of `width`×`height` pixels with the pixel aspect ratio sarNum:sarDen in
// outWidth×outHeight: centred, without distortion, black bars at the sides or above and below. x and
// width are even (4:2:2).
Placement fitPicture(int width, int height, int sarNum, int sarDen, int outWidth, int outHeight);

enum class YuvMatrix
{
    Bt601,
    Bt709,
    Bt2020,
};

// From one kind of Y'CbCr into BT.709 limited range, 10 bit. The input is an 8-bit picture whose values
// were multiplied by 4 (what swscale gives as yuv422p10 when it is told not to convert the range).
struct ColourTransform
{
    ColourTransform(YuvMatrix matrix, bool fullRange);
    bool identity = false;
    // 14-bit fixed point. y' = (yScale·y + yCb·cb + yCr·cr + yOffset) >> 14, with cb and cr around 0.
    int yScale = 0;
    int yOffset = 0;
    int yCb = 0;
    int yCr = 0;
    int cbCb = 0;
    int cbCr = 0;
    int crCb = 0;
    int crCr = 0;
};

std::size_t v210Stride(int width);
// A black v210 picture (BT.709 limited range: Y 64, Cb and Cr 512).
std::vector<std::uint8_t> blackV210(int width, int height);

// A planar 10-bit 4:2:2 picture (values in the low bits), strides in samples.
struct Planar422
{
    std::uint16_t const* y = nullptr;
    std::uint16_t const* cb = nullptr;
    std::uint16_t const* cr = nullptr;
    std::size_t yStride = 0;
    std::size_t cStride = 0;
};
// Converts the colours and writes the picture at `place` into a v210 picture of outWidth×outHeight; the
// rest is black.
void writeV210(Planar422 const& in, Placement const& place, ColourTransform const& colour, int outWidth, int outHeight, std::uint8_t* out);

// Turns one 8-bit plane clockwise by 90, 180 or 270 degrees. `out` has the turned size, without gaps.
void turnPlane(std::uint8_t const* in, std::ptrdiff_t stride, int width, int height, int degrees, std::uint8_t* out);
} // namespace ttb
