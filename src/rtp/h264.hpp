#pragma once

#include <cstdint>
#include <vector>

namespace ttb
{
// Splits an Annex B byte stream (00 00 01 / 00 00 00 01 start codes) into NAL units, without the
// start codes.
std::vector<std::vector<std::uint8_t>> splitAnnexB(std::uint8_t const* data, std::size_t size);

// RTP payloads for one H.264 access unit, packetization-mode 1 (RFC 6184): a NAL unit that fits
// `mtu` goes alone (single NAL unit packet), a bigger one is split into FU-A fragments. The last
// payload of the access unit gets the RTP marker bit (the caller sets it on the last packet).
std::vector<std::vector<std::uint8_t>> packetizeH264(std::vector<std::vector<std::uint8_t>> const& nals, std::size_t mtu = 1200);
} // namespace ttb
