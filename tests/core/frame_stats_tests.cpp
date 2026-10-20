#include "stok/core/frame_stats.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>

namespace {

nlohmann::json readJson(const std::filesystem::path &path) {
    std::ifstream file(path, std::ios::binary);
    return nlohmann::json::parse(file);
}

std::filesystem::path tempFile(const char *name) {
    return std::filesystem::temp_directory_path() / "stok_tests" / name;
}

} // namespace

TEST_CASE("FrameStats: no frames gives an all-zero summary") {
    stok::FrameStats stats;
    const auto s = stats.summary();
    CHECK(stats.frameCount() == 0);
    CHECK(stats.totalMs() == 0.0);
    CHECK(s.minMs == 0.0);
    CHECK(s.avgMs == 0.0);
    CHECK(s.maxMs == 0.0);
    CHECK(s.p95Ms == 0.0);
}

TEST_CASE("FrameStats: min, avg, max and nearest-rank p95") {
    stok::FrameStats stats;
    for (int i = 1; i <= 20; ++i) { // 1..20 ms, in shuffled order
        stats.addFrame(static_cast<double>((i * 7) % 20 + 1));
    }
    const auto s = stats.summary();
    CHECK(stats.frameCount() == 20);
    CHECK(stats.totalMs() == doctest::Approx(210.0));
    CHECK(s.minMs == doctest::Approx(1.0));
    CHECK(s.maxMs == doctest::Approx(20.0));
    CHECK(s.avgMs == doctest::Approx(10.5));
    CHECK(s.p95Ms == doctest::Approx(19.0)); // ceil(0.95 * 20) = rank 19
}

TEST_CASE("FrameStats: a single frame is its own min, avg, max and p95") {
    stok::FrameStats stats;
    stats.addFrame(2.5);
    const auto s = stats.summary();
    CHECK(s.minMs == 2.5);
    CHECK(s.avgMs == 2.5);
    CHECK(s.maxMs == 2.5);
    CHECK(s.p95Ms == 2.5);
}

TEST_CASE("FrameStats: JSON file has the documented schema") {
    stok::FrameStats stats;
    stats.addFrame(1.0);
    stats.addFrame(3.0);
    stats.setCounter("inputEvents", 3);
    stats.setRunValue("headless", true);
    stats.setRunValue("seed", int64_t{42});
    stats.setRunValue("project", std::string("Sandbox"));

    const auto path = tempFile("schema/stats.json"); // parent folder does not exist yet
    std::filesystem::remove_all(path.parent_path());
    std::string error;
    REQUIRE(stats.writeJson(path, &error));
    CHECK(error.empty());

    const auto json = readJson(path);
    CHECK(json["schemaVersion"] == 1);
    CHECK(json["engineVersion"].is_string());
    CHECK(json["frames"] == 2);
    CHECK(json["totalTimeMs"].get<double>() == doctest::Approx(4.0));
    CHECK(json["frameTimeMs"]["min"].get<double>() == doctest::Approx(1.0));
    CHECK(json["frameTimeMs"]["avg"].get<double>() == doctest::Approx(2.0));
    CHECK(json["frameTimeMs"]["max"].get<double>() == doctest::Approx(3.0));
    CHECK(json["frameTimeMs"]["p95"].get<double>() == doctest::Approx(3.0));
    CHECK(json["counters"]["inputEvents"] == 3);
    CHECK(json["run"]["headless"] == true);
    CHECK(json["run"]["seed"] == 42);
    CHECK(json["run"]["project"] == "Sandbox");
}

TEST_CASE("FrameStats: an empty run still writes valid JSON") {
    const auto path = tempFile("empty/stats.json");
    std::string error;
    REQUIRE(stok::FrameStats{}.writeJson(path, &error));
    const auto json = readJson(path);
    CHECK(json["frames"] == 0);
    CHECK(json["counters"].is_object());
    CHECK(json["run"].is_object());
}

TEST_CASE("FrameStats: an unwritable path returns false and explains why") {
    // a regular file where a folder is needed
    const auto blocker = tempFile("blocked/file.txt");
    std::filesystem::create_directories(blocker.parent_path());
    std::ofstream(blocker) << "x";

    stok::FrameStats stats;
    std::string error;
    CHECK_FALSE(stats.writeJson(blocker / "stats.json", &error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(stats.writeJson(blocker / "stats.json", nullptr)); // error pointer is optional
}
