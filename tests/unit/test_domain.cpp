#include "mxl/domain.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>

#include <fcntl.h>
#include <stdlib.h>
#include <sys/file.h>
#include <unistd.h>

using namespace ttb;

TEST_CASE("clean-up removes only the own domain")
{
    char root[] = "/tmp/ttb-domain-XXXXXX";
    REQUIRE(::mkdtemp(root) != nullptr);
    std::filesystem::path const own = std::filesystem::path(root) / "own";
    auto const def = own / "domain_def.json";
    std::string error;
    REQUIRE(ensureOutputDomain(own.string(), "id-1", 200'000'000, &error));

    CHECK_FALSE(removeOwnDomain(own.string(), "id-2"));
    CHECK(std::filesystem::exists(def));

    // Another domain inside.
    REQUIRE(ensureOutputDomain((own / "other").string(), "id-3", 200'000'000, &error));
    CHECK_FALSE(removeOwnDomain(own.string(), "id-1"));
    CHECK(std::filesystem::exists(own / "other" / "domain_def.json"));
    CHECK(removeOwnDomain((own / "other").string(), "id-3"));

    // Another instance writes a flow: MXL writers hold a shared lock on its data file.
    auto const flow = own / "f.mxl-flow";
    std::filesystem::create_directory(flow);
    std::ofstream(flow / "data") << "x";
    int const writer = ::open((flow / "data").c_str(), O_RDONLY);
    REQUIRE(::flock(writer, LOCK_SH) == 0);
    CHECK_FALSE(removeOwnDomain(own.string(), "id-1"));
    CHECK(std::filesystem::exists(flow / "data"));
    ::close(writer);

    CHECK(removeOwnDomain(own.string(), "id-1"));
    CHECK_FALSE(std::filesystem::exists(own));

    // No domain_def.json: not known to be ours.
    std::filesystem::create_directory(own);
    CHECK_FALSE(removeOwnDomain(own.string(), "id-1"));
    CHECK(std::filesystem::exists(own));
    std::filesystem::remove(own);
    std::filesystem::remove(root);
}
