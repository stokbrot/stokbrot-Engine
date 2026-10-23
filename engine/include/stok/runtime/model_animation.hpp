#pragma once

#include "stok/anim/clip.hpp"
#include "stok/anim/skeleton.hpp"
#include "stok/asset/model_asset.hpp"
#include "stok/core/export.hpp"

#include <memory>
#include <unordered_map>
#include <string>
#include <vector>

// Turns the skeleton and clips of a cooked model into the animation runtime's types (Task 7.8b, decision 054). The asset module cannot see
// stok/anim and the anim module cannot see assets, so this glue lives in `runtime`.

namespace stok {

// The model's skeleton, or nullptr and a message when the model has no skin or its joints are invalid (see Skeleton::create).
STOK_API std::shared_ptr<const Skeleton> makeSkeleton(const ModelData &model, std::string *error = nullptr);

// Every clip of the model against `skeleton` (the one makeSkeleton returned for it). A clip that fails AnimationClip::create is an error.
// `events` (Task 9.4) adds named events to clips by clip name: glTF has none, the animation controller file lists them.
using ClipEvents = std::unordered_map<std::string, std::vector<AnimationEvent>>;
STOK_API bool makeClips(const ModelData &model, const Skeleton &skeleton, std::vector<std::shared_ptr<const AnimationClip>> *out, std::string *error = nullptr,
                        const ClipEvents *events = nullptr);

} // namespace stok
