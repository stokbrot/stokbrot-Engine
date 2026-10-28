# 126 - Editor multi-selection and copy/paste

Decision: `SceneEditing` holds a selection list (primary = last added); a multi-entity edit is a group of field commands (`Command.group`) that undo and redo together, and Ctrl+C / Ctrl+V move the selected subtrees as `stokbrot-clipboard` JSON (one prefab text per selected root) through the ImGui clipboard.
Why: field edits already merge per field and structural edits store scene text; grouping reuses both and needs no new command type; prefab text already round-trips ids and hierarchy.
Consequence: a gizmo drag over many entities applies the primary's change in local space to the others (exact for siblings, approximate across different parents); box select in the viewport is not built (Ctrl/Shift click only); paste always makes new roots with new ids.
