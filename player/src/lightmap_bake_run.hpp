#pragma once

#include "command_line.hpp"

namespace stok::player {

// Task 11.9b (decision 104): `--bake-lightmaps`. Loads the project and the scene without a window, bakes the lightmaps of the Static
// MeshRenderers on the GPU (ray query), writes the atlases as project texture assets and saves the scene with the lightmap fields set.
// Exit codes: 0 baked, 1 failure, 2 usage, 3 project or scene missing, 4 the GPU (or --force-no-ray-query) has no ray query.
int runLightmapBake(const CommandLine &options, const char *argv0);

} // namespace stok::player
