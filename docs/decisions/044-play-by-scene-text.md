# 044 Play-in-editor stores the scene as text

- Play runs in the editor's own world; the scene text from before Play is the only snapshot, and Stop restores it as undo does (new handles, same GUIDs).
- Edits during Play are not recorded for undo (`SceneEditing::setRecording(false)`), so the history from before Play stays valid after Stop.
- Rejected: a second world for Play (would need a second runtime, asset manager and render list); can be done later if runtime state outside the scene text must survive.
