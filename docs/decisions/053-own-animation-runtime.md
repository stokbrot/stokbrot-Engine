# 053 Own animation runtime in `stok/anim/` instead of ozz

- The pinned vcpkg baseline has no ozz-animation port, so Task 7.8 uses a small own runtime: `Skeleton` (parent < child, <= 256 joints, bind pose, inverse bind), `AnimationClip` (per-joint TRS key tracks, linear/slerp, events), `blendPoses` / `applyLayer` (Override/Additive with a joint mask) and `Animator` (layers of state machines, parameters, crossfades, events). anim depends on core only.
- Skin matrices are `model * inverseBind`; the clip format is plain keys, so glTF cooking (7.8b) maps one-to-one and GPU skinning (7.8c) just uploads the palette.
- Rejected: vendoring ozz (new third-party build, offline cooker step, runtime-format coupling) and ACL-style compression (not needed at this size; keys can be reduced later behind `AnimationClip`).
