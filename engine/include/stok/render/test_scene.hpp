#pragma once

#include "stok/core/export.hpp"
#include "stok/render/camera.hpp"
#include "stok/render/renderer.hpp"

#include <optional>
#include <string>
#include <vector>

// Hand-made geometry and a fixed camera for the golden images of Tasks 2.7 and 2.8, until real
// scenes exist. Nothing here is part of the renderer's job; it only gives tests and the player
// something to draw.

namespace stok {

// A cube centred on the origin with 6 flat-coloured faces (24 vertices, 36 indices),
// counter-clockwise seen from outside. Face colours (linear): +X red, -X cyan, +Y green, -Y
// magenta, +Z blue, -Z yellow.
STOK_API MeshData makeColorCube(float halfSize = 0.5f);

// A UV sphere centred on the origin (Task 5.2): `segments` around the Y axis, `rings` from pole to
// pole, outward normals, uv u around and v down, tangent along +u, counter-clockwise seen from
// outside.
STOK_API MeshData makeUvSphere(float radius, uint32_t segments = 48, uint32_t rings = 24);

// A fixed orthographic "isometric" view for the test cube: looks at the origin from above, in front
// and to the right, so the +Y, +Z and +X faces are visible. Column-major, maps to Vulkan clip space
// (y down, depth 0..1); `aspect` = width / height.
STOK_API void makeTestCubeViewProjection(float aspect, float out[16]);

// Named scenes for the golden images of Task 2.8 (player: --set render.test_scene=NAME). The meshes
// are created in the renderer (they live until it is destroyed); the camera is a fixed perspective
// camera, turned into a matrix per frame so a resize keeps the picture right.
//   overlap_a    two cubes, the far one (bigger, behind) partly hidden by the near one, drawn near
//   first: only the depth test
//                keeps the far cube from painting over the near one. Seen from +x, +y, +z.
//   overlap_b    the same cubes from the -x side, drawn far first.
//   convention   the axes of the coordinate system as bars from the origin: +X red, +Y green, +Z
//   blue, in a right-handed Y-up world. textured_mips  (Task 2.9) a big ground plane with a
//   repeating checker texture seen at a grazing angle, sampled with
//                LinearMipNearest so every mip level is a visible band of its own grey.
//   bindless_8     (Task 2.10) 8 quads in a 4 x 2 grid, each with its own texture (a different
//   colour and a different number of
//                checker cells), drawn in scrambled order: the fragment shader picks the texture by
//                the index in the push constants.
//   spheres      (Task 5.2) 7 x 7 spheres: metallic 0..1 left to right, roughness 0.05..1 bottom to
//   top, lit by a sun and a point light. shadows      (Task 5.5) a long ground with boxes, a pole
//   and spheres at growing distances under a sun that casts cascaded shadows. local_shadows
//   (Task 5.6) a ground, boxes and a sphere lit by a spot and a point light that both cast shadows
//   through the atlas. viewmodel    (Task 5.9) a wall right in front of the camera and an
//   owner-only bar (first-person arm) that reaches through it: the view-model
//                pass draws the whole bar with its own field of view and a depth range in front of
//                the world.
//   hidden_owner (Task 5.9) the owner's own body (hidden from the owner) in front of the camera:
//   not drawn, but its shadow is on the ground. skinned      (Task 7.8c) one 3-joint column drawn
//   twice from the same mesh, straight (identity palette) and bent (two 30 degree turns),
//                lit and shadowed: the GPU skinning pass deforms both and the shadow pass casts the
//                bent one.
//   motion       (Task 11.1) a ground, a still box and a box that moved 0.1 m to the right since
//   the last frame (previousModel), seen by a camera
//                that turned a little to the left: the motion vectors are the camera motion
//                everywhere except on the moving box.
//   taa          (Task 11.2) thin leaning poles, a fence of thin slats and fine stripes on a wall:
//   what aliases without anti-aliasing. particles    (Task 11.6) the decals scene's ground, wall
//   and pillar with three emitters: rising smoke, a burst of sparks off the wall, a flame. probes
//   (Task 11.8a) an open-fronted room with a bright orange back wall and a blue left wall, a glossy
//   floor, two metal spheres and a glossy
//                dielectric one, and one reflection probe over the room: the walls show in the
//                spheres only with the probe.
//   ssr          (Task 11.8b) a dark mirror floor under the sky with a red box, a green box, a blue
//   sphere and a chrome sphere: the floor and the chrome
//                sphere show the objects only with render.ssr (the sky is what the rays fall back
//                to).
//   dof          (Task 13.2b) a ground and a row of coloured boxes from 2 m to 30 m away, a wide-open
//                85 mm lens focused on the third one: render.dof blurs the others.
//   motion_blur  (Task 13.2b) the `motion` idea bigger: the camera moved 0.3 m sideways since the last
//                frame and one box moved on its own; render.motion_blur streaks both.
//   many_particles (Task 11.6) the benchmark: ten big soft smoke emitters that fill the pool
//   (render.particles.max). transparent  (Task 5.2) an opaque wall behind three overlapping blend
//   panes (emissive red, green, blue, alpha 0.5, no lights), submitted
//                nearest first: only the renderer's back-to-front sort composites them in the right
//                order.
// A fixed ImGui window for the overlay's golden image (Task 2.12b; RenderView::ui): a title, text,
// a button, a checkbox, a slider, a progress bar and a plot, at fixed places with fixed values. No
// input reaches it, so every frame looks the same.
STOK_API void drawUiTestWindow();
// A black-and-white checker: `cells` x `cells` squares of `cellPixels` texels, white first. Tests
// and scenes use it.
STOK_API TextureData makeCheckerTexture(uint32_t cells, uint32_t cellPixels,
                                        GpuFormat format = GpuFormat::Rgba8Unorm);
struct TestScene {
    std::vector<MeshDraw> draws;
    std::vector<QuadDraw> quads; // Task 2.9
    Camera camera;
    // Task 5.2: the lights of the scene and its ambient radiance; a scene without lights leaves the
    // choice to the caller (the player adds a default sun). `ownLighting` is true for the scenes
    // that set both on purpose (spheres, transparent), even when `lights` is empty.
    std::vector<RenderLight> lights;
    // Task 11.5: the decals of the scene (oldest first); the player passes them on when
    // render.decals is on
    std::vector<RenderDecal> decals;
    // Task 11.6: the particle emitters of the scene and the effects they use (buildTestScene
    // already handed the effects to the renderer)
    std::vector<ParticleEffect> particleEffects;
    std::vector<RenderParticleEmitter> particles;
    // Task 11.8a: the reflection probes of the scene; the player passes them on when
    // render.reflection_probes is on
    std::vector<RenderReflectionProbe> reflectionProbes;
    // Task 11.10: the fog volumes of the scene
    std::vector<RenderFogVolume> fogVolumes;
    float ambient[3] = {0.0f, 0.0f, 0.0f};
    bool ownLighting = false;
    // Task 5.9: the owner of the view (RenderList::owner; draws with MeshDraw::owner = this are the
    // owner's) and the field of view of the view-model pass (0 = the camera's own)
    uint32_t owner = 0;
    float viewModelFovY = 0.0f;
    // Task 11.1: where the camera was in the previous frame (RenderCamera::previousViewProjection),
    // for scenes that show motion; empty = it did not move
    std::optional<Camera> previousCamera;
    // Task 13.2b: the lens for the depth of field (metres; f-number), like CameraComponent's
    float focusDistance = 10.0f;
    float focalLength = 0.05f;
    float aperture = 2.8f;
};
STOK_API const std::vector<std::string> &testSceneNames();
// false and a message in `error` for an unknown name or a mesh that cannot be created
STOK_API bool buildTestScene(Renderer &renderer, const std::string &name, TestScene *out,
                             std::string *error);

} // namespace stok
