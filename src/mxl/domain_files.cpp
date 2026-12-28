#include "mxl/domain.hpp"

#include "util/jsonutil.hpp"
#include "util/logging.hpp"
#include "util/uuid.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace ttb
{
namespace
{
std::string readText(std::filesystem::path const& path)
{
    std::ifstream in(path);
    if (!in)
    {
        return {};
    }
    std::stringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

void writeText(std::filesystem::path const& path, std::string const& text)
{
    std::ofstream out(path, std::ios::trunc);
    if (out)
    {
        out << text;
    }
}

// True when a process has a flow of this domain open for writing: MXL writers hold a shared lock
// on the flow's data file, readers none (mxlGarbageCollectFlows tests the same way).
bool hasActiveWriter(std::string const& path)
{
    std::error_code ec;
    for (auto const& entry : std::filesystem::directory_iterator(path, ec))
    {
        if (entry.path().extension() != ".mxl-flow")
        {
            continue;
        }
        int const fd = ::open((entry.path() / "data").c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0)
        {
            continue;
        }
        bool const active = ::flock(fd, LOCK_EX | LOCK_NB) != 0;
        ::close(fd);
        if (active)
        {
            return true;
        }
    }
    return false;
}
} // namespace

bool ensureOutputDomain(std::string const& path, std::string const& id, std::int64_t historyNs, std::string* error)
{
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    if (ec)
    {
        if (error != nullptr)
        {
            *error = "cannot create MXL domain " + path;
        }
        return false;
    }
    auto const def = std::filesystem::path(path) / "domain_def.json";
    if (std::filesystem::exists(def))
    {
        std::string parseError;
        auto const existing = json::fieldString(json::parse(readText(def), &parseError), "id", "");
        if (!sameId(existing, id))
        {
            if (error != nullptr)
            {
                *error = "domain " + path + " already has id " + existing + "; refusing to overwrite it with " + id;
            }
            log::error("mxl_domain_id_mismatch", {{"path", path}, {"existing", existing}, {"wanted", id}});
            return false;
        }
    }
    else
    {
        // BCP-007-03 requires id, label, description and tags.
        writeText(def, std::string("{\"id\":\"") + id + "\",\"label\":\"mxl-talktome-bridge\",\"description\":\"Output domain of mxl-talktome-bridge\",\"tags\":{}}\n");
    }
    auto const options = std::filesystem::path(path) / "options.json";
    if (!std::filesystem::exists(options))
    {
        writeText(options, std::string("{\"urn:x-mxl:option:history_duration/v1.0\":") + std::to_string(historyNs) + "}\n");
    }
    return true;
}

bool removeOwnDomain(std::string const& path, std::string const& id)
{
    if (path.empty() || path == "/" || id.empty())
    {
        return false;
    }
    std::string parseError;
    auto const existing = json::fieldString(json::parse(readText(std::filesystem::path(path) / "domain_def.json"), &parseError), "id", "");
    if (!sameId(existing, id))
    {
        log::error("mxl_domain_cleanup_refused", {{"path", path}, {"existing", existing}, {"wanted", id}});
        return false;
    }
    std::error_code ec;
    // Another domain inside: the path is the MXL root or a parent of it, not only our domain.
    for (auto const& entry : std::filesystem::directory_iterator(path, ec))
    {
        if (std::filesystem::exists(entry.path() / "domain_def.json", ec))
        {
            log::error("mxl_domain_cleanup_refused", {{"path", path}, {"contains", entry.path().string()}});
            return false;
        }
    }
    if (hasActiveWriter(path))
    {
        // The own writers are released: another instance with the same settings (the replacement
        // that started before this one ended) writes here.
        log::warn("domain_cleanup_skipped", {{"path", path}, {"reason", "another process writes a flow in it"}});
        return false;
    }
    std::filesystem::remove_all(path, ec);
    if (ec)
    {
        log::error("mxl_domain_cleanup_failed", {{"path", path}, {"error", ec.message()}});
        return false;
    }
    log::info("mxl_domain_removed", {{"path", path}, {"id", id}});
    return true;
}

bool removeDeadFlow(std::string const& path, std::string const& flowId)
{
    auto const flow = std::filesystem::path(path) / (flowId + ".mxl-flow");
    int const fd = ::open((flow / "data").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return false;
    }
    std::error_code ec;
    // The lock is kept until the files are gone, so no writer can take the flow over in between.
    bool const removed = ::flock(fd, LOCK_EX | LOCK_NB) == 0 && std::filesystem::remove_all(flow, ec) > 0 && !ec;
    ::close(fd);
    return removed;
}

std::string domainsJson(std::vector<DomainRecord> const& domains, std::string const& ownId)
{
    std::string const suffix = ".mxl-flow";
    picojson::array list;
    for (auto const& domain : domains)
    {
        std::string error;
        auto const def = json::parse(readText(std::filesystem::path(domain.path) / "domain_def.json"), &error);
        picojson::object item;
        item["id"] = picojson::value(domain.id);
        item["label"] = picojson::value(json::fieldString(def, "label", ""));
        item["path"] = picojson::value(domain.path);
        item["mirror"] = picojson::value(domain.mirror);
        item["own"] = picojson::value(domain.id == ownId);
        picojson::array flows;
        std::error_code ec;
        for (auto const& entry : std::filesystem::directory_iterator(domain.path, ec))
        {
            auto const name = entry.path().filename().string();
            if (name.size() <= suffix.size() || name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0 || !entry.is_directory(ec))
            {
                continue;
            }
            auto const flowDef = json::parse(readText(entry.path() / "flow_def.json"), &error);
            picojson::object flow;
            flow["id"] = picojson::value(json::fieldString(flowDef, "id", name.substr(0, name.size() - suffix.size())));
            for (char const* key : {"label", "format", "media_type", "frame_width", "frame_height", "interlace_mode", "grain_rate", "channel_count", "sample_rate"})
            {
                if (auto const value = json::field(flowDef, key))
                {
                    flow[key] = *value;
                }
            }
            flows.emplace_back(flow);
        }
        item["flows"] = picojson::value(flows);
        list.emplace_back(item);
    }
    picojson::object root;
    root["domains"] = picojson::value(list);
    return picojson::value(root).serialize();
}

void interleaveSlice(SampleFragment const& first, SampleFragment const& second, std::size_t stride, std::size_t planes, int count, float* out, int channels)
{
    int const head = std::min(count, static_cast<int>(first.bytes / sizeof(float)));
    int const end = std::min(count, head + static_cast<int>(second.bytes / sizeof(float)));
    for (int channel = 0; channel < channels && channel < static_cast<int>(planes) && first.data != nullptr; ++channel)
    {
        auto const* src = reinterpret_cast<float const*>(first.data + static_cast<std::size_t>(channel) * stride);
        for (int frame = 0; frame < head; ++frame)
        {
            out[frame * channels + channel] = src[frame];
        }
        if (second.data == nullptr)
        {
            continue;
        }
        auto const* wrapped = reinterpret_cast<float const*>(second.data + static_cast<std::size_t>(channel) * stride);
        for (int frame = head; frame < end; ++frame)
        {
            out[frame * channels + channel] = wrapped[frame - head];
        }
    }
}

bool flowFileId(std::string const& domainPath, std::string const& flowId, FlowFileId* id)
{
    auto const path = std::filesystem::path(domainPath) / (flowId + ".mxl-flow") / "data";
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0)
    {
        return false;
    }
    id->dev = static_cast<std::uint64_t>(st.st_dev);
    id->ino = static_cast<std::uint64_t>(st.st_ino);
    return true;
}
} // namespace ttb
