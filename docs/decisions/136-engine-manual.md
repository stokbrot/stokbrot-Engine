# 136 - Engine manual

Decision: the manual is one HTML source (`docs/manual/manual.html`); `tools/make_manual.py` fills the cvar and component reference from `stok_player --dump-reference`, builds the table of contents with page numbers (two prints, page numbers read from the PDF named destinations) and prints it with headless Edge to `docs/manual/Stokbrot_Engine_Manual.pdf`. No new dependency.
Why: the cvar and component chapters cannot drift from the code, and `tests/manual_coverage.py` fails if a public module, a `gameplay.hpp` function, a cvar or a reflected component is not named in the manual.
Consequence: the code examples (`docs/manual/code/src`) are built at /W4 /WX against the SDK and run headless by `manual_examples` (Release only, label slow). New cvars or components need no manual edit for the reference chapters, but a new facade function or header module needs a mention in the prose.
