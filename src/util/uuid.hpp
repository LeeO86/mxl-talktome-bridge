#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace ttb
{
inline constexpr char kUuidNamespaceUrl[] = "6ba7b811-9dad-11d1-80b4-00c04fd430c8";

std::optional<std::string> parseUuid(std::string_view text);
bool isUuid(std::string_view text);
std::string uuidV5(std::string_view namespaceUuid, std::string_view name);
// Whether two ids are the same UUID: capital letters do not matter.
bool sameId(std::string_view a, std::string_view b);
std::string shortId(std::string_view uuid);
} // namespace ttb
