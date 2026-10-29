# 127 - Localization

Decision: one flat JSON string table per language in `project://loc/<lang>.json` (`stok::Localization`, core), the cvar `game.language` picks it (empty = the project setting `fallbackLanguage`, default `en`), and a key missing from the active table comes from the fallback table, else it is logged once and shown as the key.
Why: flat key -> text files are easy to hand over to a translator and to diff; `{{tr:key}}` in RmlUi files is substituted when the file is read, so the documents need no code and a language change is just a reload of the open documents.
Consequence: plural forms are the two keys `key.one` / `key.other` (no per-language rules beyond that, no gender or case); text set from code goes through `game::tr`; fonts are the project's job beyond Latin-1; there is no editor UI for translating (the Project Settings language list is not built).
