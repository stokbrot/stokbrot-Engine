// View and projection matrices (Task 2.8): right-handed, Y up, camera looks down -Z, Vulkan clip space with y down and reversed-Z
// depth (near = 1, far = 0). Pure math: no GPU.
#include "stok/render/camera.hpp"

#include <doctest/doctest.h>

#include <cmath>

namespace {

using namespace stok;

glm::vec4 project(const glm::mat4 &matrix, const glm::vec3 &point) { return matrix * glm::vec4(point, 1.0f); }
glm::vec3 ndc(const glm::mat4 &matrix, const glm::vec3 &point) {
    const glm::vec4 clip = project(matrix, point);
    return glm::vec3(clip) / clip.w;
}
constexpr float PI = 3.14159265358979f;

} // namespace

TEST_CASE("Camera: the view matrix puts the eye at the origin looking down minus Z with X right and Y up") {
    const glm::mat4 view = makeLookAt({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f});
    const glm::vec3 origin = project(view, {0, 0, 0});
    CHECK(origin.x == doctest::Approx(0.0f));
    CHECK(origin.y == doctest::Approx(0.0f));
    CHECK(origin.z == doctest::Approx(-5.0f)); // five metres in front of the eye
    const glm::vec3 right = project(view, {1, 0, 0});
    const glm::vec3 up = project(view, {0, 1, 0});
    CHECK(right.x == doctest::Approx(1.0f)); // world +X is view +X
    CHECK(right.y == doctest::Approx(0.0f));
    CHECK(up.y == doctest::Approx(1.0f)); // world +Y is view +Y
    CHECK(up.x == doctest::Approx(0.0f));
    const glm::vec3 eye = project(view, {0, 0, 5});
    CHECK(glm::length(eye) == doctest::Approx(0.0f).epsilon(1e-5)); // the eye itself
}

TEST_CASE("Camera: a view from the side keeps the handedness") {
    // standing at +X looking at the origin: world -Z is to the right of the screen, world +Z to the left (right-handed, Y up)
    const glm::mat4 view = makeLookAt({5.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f});
    CHECK(project(view, {0, 0, -1}).x == doctest::Approx(1.0f));
    CHECK(project(view, {0, 0, 1}).x == doctest::Approx(-1.0f));
    CHECK(project(view, {0, 1, 0}).y == doctest::Approx(1.0f));
    CHECK(project(view, {1, 0, 0}).z == doctest::Approx(-4.0f)); // +X is towards the eye
    // it is a rotation plus a translation: lengths are kept and the basis is right-handed
    CHECK(glm::determinant(glm::mat3(view)) == doctest::Approx(1.0f));
    // looking steeply down still works with the default up vector
    const glm::mat4 down = makeLookAt({0.0f, 10.0f, 0.1f}, {0.0f, 0.0f, 0.0f});
    CHECK(project(down, {0, 0, 0}).z == doctest::Approx(-std::sqrt(100.01f)).epsilon(1e-4));
    CHECK(glm::determinant(glm::mat3(down)) == doctest::Approx(1.0f));
}

TEST_CASE("Camera: reversed-Z perspective maps the near plane to 1 and the far plane to 0") {
    const glm::mat4 projection = makePerspective(PI / 2.0f, 1.0f, 0.5f, 100.0f);
    CHECK(ndc(projection, {0, 0, -0.5f}).z == doctest::Approx(1.0f));
    CHECK(ndc(projection, {0, 0, -100.0f}).z == doctest::Approx(0.0f).epsilon(1e-5));
    // every point between them lands strictly inside 0..1, and nearer is larger
    float previous = 2.0f;
    for (const float distance : {0.51f, 1.0f, 2.0f, 5.0f, 20.0f, 50.0f, 99.0f}) {
        const float depth = ndc(projection, {0, 0, -distance}).z;
        CHECK(depth > 0.0f);
        CHECK(depth < 1.0f);
        CHECK(depth < previous);
        previous = depth;
    }
    // the exact value: depth = near * (far - d) / (d * (far - near))
    CHECK(ndc(projection, {0, 0, -2.0f}).z == doctest::Approx(0.5f * (100.0f - 2.0f) / (2.0f * 99.5f)));
    // points on the wrong side or outside the planes are clipped: depth outside 0..1, or w <= 0
    CHECK(ndc(projection, {0, 0, -0.1f}).z > 1.0f);   // in front of the near plane
    CHECK(ndc(projection, {0, 0, -200.0f}).z < 0.0f); // beyond the far plane
    CHECK(project(projection, {0, 0, 1.0f}).w < 0.0f); // behind the eye
}

TEST_CASE("Camera: the perspective flips y for Vulkan and keeps x to the right") {
    const float aspect = 2.0f;
    const glm::mat4 projection = makePerspective(PI / 2.0f, aspect, 0.1f, 50.0f); // 90 degrees: the edge is at |y| = distance
    const glm::vec3 up = ndc(projection, {0, 3.0f, -3.0f});
    CHECK(up.y == doctest::Approx(-1.0f)); // up in the world is the TOP of the image, which is y = -1 in Vulkan
    CHECK(up.x == doctest::Approx(0.0f));
    CHECK(ndc(projection, {0, -3.0f, -3.0f}).y == doctest::Approx(1.0f));
    CHECK(ndc(projection, {6.0f, 0, -3.0f}).x == doctest::Approx(1.0f)); // aspect 2: the right edge is at x = 2 * distance
    CHECK(ndc(projection, {-6.0f, 0, -3.0f}).x == doctest::Approx(-1.0f));
    CHECK(ndc(projection, {0, 0, -3.0f}).x == doctest::Approx(0.0f));
}

TEST_CASE("Camera: orthographic maps its box to clip space with the same conventions") {
    const glm::mat4 projection = makeOrthographic(4.0f, 2.0f, 1.0f, 11.0f);
    CHECK(ndc(projection, {0, 0, -1.0f}).z == doctest::Approx(1.0f));
    CHECK(ndc(projection, {0, 0, -11.0f}).z == doctest::Approx(0.0f).epsilon(1e-5));
    CHECK(ndc(projection, {0, 0, -6.0f}).z == doctest::Approx(0.5f));
    CHECK(ndc(projection, {4.0f, 0, -5.0f}).x == doctest::Approx(1.0f));
    CHECK(ndc(projection, {0, 2.0f, -5.0f}).y == doctest::Approx(-1.0f)); // up is y = -1
    CHECK(project(projection, {1, 2, -5}).w == doctest::Approx(1.0f));
}

TEST_CASE("Camera: view-projection of a camera puts its target in the middle of the image in front of everything else") {
    Camera camera;
    camera.position = {3.0f, 2.0f, 4.0f};
    camera.target = {0.5f, 0.5f, 0.5f};
    const glm::mat4 viewProjection = cameraViewProjection(camera, 16.0f / 9.0f);
    const glm::vec3 centre = ndc(viewProjection, camera.target);
    CHECK(centre.x == doctest::Approx(0.0f).epsilon(1e-4));
    CHECK(centre.y == doctest::Approx(0.0f).epsilon(1e-4));
    CHECK(centre.z > 0.0f);
    CHECK(centre.z < 1.0f);
    // a point on the way to the eye is nearer, so it has the larger depth
    const glm::vec3 nearer = ndc(viewProjection, camera.target + 0.5f * (camera.position - camera.target));
    CHECK(nearer.z > centre.z);
    CHECK(cameraViewProjection(camera, 1.0f) == cameraProjection(camera, 1.0f) * cameraView(camera));
}

TEST_CASE("Camera: reversed-Z tells points 1 cm apart at 500 m apart") {
    // near 0.1, far 1000. The depth of 500 m is about 1e-4 and float32 is dense there (steps of 1e-11), so the two values differ by far
    // more than rounding; a standard 0..1 mapping would put both at 0.9999 where a float step is 6e-8 (the difference is 4e-9).
    const glm::mat4 projection = makePerspective(PI / 3.0f, 1.0f, 0.1f, 1000.0f);
    const float a = ndc(projection, {0, 0, -500.00f}).z;
    const float b = ndc(projection, {0, 0, -500.01f}).z;
    CHECK(a > b);
    CHECK((a - b) / a > 1e-5f);
}

TEST_CASE("Camera: a view-projection in a rectangle lands every point on the pixel a viewport of that rectangle would") {
    Camera camera;
    camera.position = {3.0f, 2.0f, 4.0f};
    camera.target = {0.5f, 0.5f, 0.5f};
    const float targetWidth = 1600.0f, targetHeight = 900.0f;
    const float x = 300.0f, y = 40.0f, width = 800.0f, height = 500.0f;
    const glm::mat4 inRect = cameraViewProjectionInRect(camera, targetWidth, targetHeight, x, y, width, height);
    const glm::mat4 alone = cameraViewProjection(camera, width / height);
    const glm::vec3 points[] = {{0.5f, 0.5f, 0.5f}, {1.0f, 0.2f, -1.0f}, {-2.0f, 3.0f, 0.0f}, {0.0f, 0.0f, 0.0f}};
    for (const glm::vec3 &point : points) {
        const glm::vec3 a = ndc(alone, point);
        const glm::vec3 b = ndc(inRect, point);
        const float pixelX = x + (a.x * 0.5f + 0.5f) * width;    // where the rectangle-sized picture puts it
        const float pixelY = y + (a.y * 0.5f + 0.5f) * height;
        CHECK((b.x * 0.5f + 0.5f) * targetWidth == doctest::Approx(pixelX).epsilon(1e-4));
        CHECK((b.y * 0.5f + 0.5f) * targetHeight == doctest::Approx(pixelY).epsilon(1e-4));
        CHECK(b.z == doctest::Approx(a.z)); // depth is untouched
    }
    // the whole target as the rectangle changes nothing
    const glm::mat4 whole = cameraViewProjectionInRect(camera, 640.0f, 360.0f, 0.0f, 0.0f, 640.0f, 360.0f);
    const glm::mat4 plain = cameraViewProjection(camera, 640.0f / 360.0f);
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            CHECK(whole[column][row] == doctest::Approx(plain[column][row]).epsilon(1e-5).scale(1.0));
        }
    }
}
