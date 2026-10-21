# 024 - Material payload and derived sub-asset GUIDs

Decision: a cooked material is a fixed 192-byte record (type 3) and the materials and images of a glTF are cooked as sub-assets whose GUIDs are `Guid::derive(modelGuid, role, index)`, without `.meta` files.
Why: derived GUIDs stay stable across re-imports and need no files next to the source; a fixed record is trivial to validate and to read without allocation. Rejected: random GUIDs stored in the model's `.meta` (extra state to keep in sync).
Consequence: the derivation (XXH3-128 of parent, role, index) and the payload layout are frozen by tests (pinned GUID, size); changing either needs a type/importer version bump. Blend materials draw opaque until Phase 5; the 3.5 renderer needs `shaderDemoteToHelperInvocation`.
