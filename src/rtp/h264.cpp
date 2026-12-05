#include "rtp/h264.hpp"

namespace ttb
{
std::vector<std::vector<std::uint8_t>> splitAnnexB(std::uint8_t const* data, std::size_t size)
{
    std::vector<std::vector<std::uint8_t>> out;
    std::size_t i = 0;
    std::size_t start = std::size_t(-1);
    auto flush = [&](std::size_t end) {
        if (start != std::size_t(-1) && end > start)
        {
            // Trailing zero bytes belong to the next start code.
            while (end > start && data[end - 1] == 0)
            {
                --end;
            }
            if (end > start)
            {
                out.emplace_back(data + start, data + end);
            }
        }
    };
    while (i + 2 < size)
    {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)
        {
            flush(i);
            i += 3;
            start = i;
            continue;
        }
        ++i;
    }
    flush(size);
    return out;
}

std::vector<std::vector<std::uint8_t>> packetizeH264(std::vector<std::vector<std::uint8_t>> const& nals, std::size_t mtu)
{
    std::vector<std::vector<std::uint8_t>> out;
    for (auto const& nal : nals)
    {
        if (nal.empty())
        {
            continue;
        }
        if (nal.size() <= mtu)
        {
            out.push_back(nal);
            continue;
        }
        // FU-A: indicator (F, NRI of the NAL, type 28), header (S, E, original type), fragment.
        std::uint8_t const indicator = static_cast<std::uint8_t>((nal[0] & 0xE0) | 28);
        std::uint8_t const type = nal[0] & 0x1F;
        std::size_t offset = 1;
        std::size_t const chunk = mtu - 2;
        while (offset < nal.size())
        {
            std::size_t const n = std::min(chunk, nal.size() - offset);
            std::vector<std::uint8_t> p;
            p.reserve(n + 2);
            p.push_back(indicator);
            std::uint8_t header = type;
            if (offset == 1)
            {
                header |= 0x80; // start
            }
            if (offset + n == nal.size())
            {
                header |= 0x40; // end
            }
            p.push_back(header);
            p.insert(p.end(), nal.begin() + static_cast<std::ptrdiff_t>(offset), nal.begin() + static_cast<std::ptrdiff_t>(offset + n));
            out.push_back(std::move(p));
            offset += n;
        }
    }
    return out;
}
} // namespace ttb
