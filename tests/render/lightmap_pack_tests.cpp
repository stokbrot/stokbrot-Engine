#include "stok/render/lightmap_baker.hpp"

#include <doctest/doctest.h>

#include <bit>
#include <string>
#include <vector>

using stok::LightmapBakeInstance;
using stok::LightmapPacking;

namespace {

// every rectangle lies inside its atlas, two rectangles of one atlas are at least 2 texels apart, and scaleOffset maps uv 0..1 onto the rectangle
void checkPacking(const std::vector<LightmapBakeInstance> &sizes, const LightmapPacking &packing) {
    REQUIRE(packing.placements.size() == sizes.size());
    for (const auto &[w, h] : packing.atlasSizes) {
        CHECK(std::has_single_bit(w));
        CHECK(std::has_single_bit(h));
        CHECK(w >= 4);
        CHECK(h >= 4);
    }
    for (size_t i = 0; i < sizes.size(); ++i) {
        const stok::LightmapPlacement &p = packing.placements[i];
        REQUIRE(p.atlas >= 0);
        REQUIRE(static_cast<size_t>(p.atlas) < packing.atlasSizes.size());
        const auto [aw, ah] = packing.atlasSizes[static_cast<size_t>(p.atlas)];
        CHECK(p.width == sizes[i].width);
        CHECK(p.height == sizes[i].height);
        CHECK(p.x + p.width <= aw);
        CHECK(p.y + p.height <= ah);
        CHECK(p.scaleOffset[0] == doctest::Approx(static_cast<float>(p.width) / static_cast<float>(aw)));
        CHECK(p.scaleOffset[2] == doctest::Approx(static_cast<float>(p.x) / static_cast<float>(aw)));
        CHECK(p.scaleOffset[3] == doctest::Approx(static_cast<float>(p.y) / static_cast<float>(ah)));
        for (size_t j = i + 1; j < sizes.size(); ++j) {
            const stok::LightmapPlacement &q = packing.placements[j];
            if (q.atlas != p.atlas) {
                continue;
            }
            const bool apartX = p.x + p.width + 2 <= q.x || q.x + q.width + 2 <= p.x;
            const bool apartY = p.y + p.height + 2 <= q.y || q.y + q.height + 2 <= p.y;
            const bool apart = apartX || apartY;
            CHECK_MESSAGE(apart, "rectangles " << i << " and " << j << " touch");
        }
    }
}

} // namespace

TEST_CASE("Lightmap packing: rectangles of mixed sizes do not touch and stay inside the atlas") {
    const std::vector<LightmapBakeInstance> sizes = {{48, 48}, {27, 27}, {56, 35}, {42, 26}, {8, 8}, {100, 20}, {16, 64}};
    LightmapPacking packing;
    std::string error;
    REQUIRE(stok::packLightmapRects(sizes, 2048, &packing, &error));
    CHECK(packing.atlasSizes.size() == 1);
    checkPacking(sizes, packing);
}

TEST_CASE("Lightmap packing: the same input gives the same layout") {
    const std::vector<LightmapBakeInstance> sizes = {{31, 17}, {64, 64}, {5, 90}, {40, 40}};
    LightmapPacking a, b;
    std::string error;
    REQUIRE(stok::packLightmapRects(sizes, 1024, &a, &error));
    REQUIRE(stok::packLightmapRects(sizes, 1024, &b, &error));
    for (size_t i = 0; i < sizes.size(); ++i) {
        CHECK(a.placements[i].atlas == b.placements[i].atlas);
        CHECK(a.placements[i].x == b.placements[i].x);
        CHECK(a.placements[i].y == b.placements[i].y);
    }
}

TEST_CASE("Lightmap packing: more atlases are made when one is full") {
    const std::vector<LightmapBakeInstance> sizes(10, LightmapBakeInstance{40, 40});
    LightmapPacking packing;
    std::string error;
    REQUIRE(stok::packLightmapRects(sizes, 64, &packing, &error));
    CHECK(packing.atlasSizes.size() > 1);
    checkPacking(sizes, packing);
}

TEST_CASE("Lightmap packing: a rectangle that cannot fit is refused with a message") {
    LightmapPacking packing;
    std::string error;
    CHECK_FALSE(stok::packLightmapRects({{100, 10}}, 64, &packing, &error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(stok::packLightmapRects({{0, 10}}, 64, &packing, &error));
}
