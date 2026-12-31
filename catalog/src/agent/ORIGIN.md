# Origin of the assistant

Copied from UzEngine, `editor/src/agent` with the pieces of `editor/src/platform` and `editor/src/ui` that it needs (here in `host/`),
commit d8194eff8, licence Apache 2.0, the same owner. Changed for the catalogue: the role text and the arguments of the start (`claude_link`), the settings,
the shell round it (`host/app`), the line about what is open, and what belongs to an editor (code, documents, messages between windows) is left out.
Never write back to that folder from here; a fault cured here is told to the window of UzEngine.
