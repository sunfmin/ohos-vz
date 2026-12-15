# OpenHarmony is built by agent-xcode's rules

OpenHarmony was made by `agent-xcode new` (skeleton 38), choosing macOS and the native (AppKit) UI, and is built by the rules of `agent-xcode --help`: its logic in `Mac/Packages/OpenHarmonyKit`, which imports no UI framework and is tested on the host; its project generated from `Mac/project.yml` by XcodeGen; its screens held by render tests across the matrix of `agent-xcode help render`; and `./Mac/gate.sh` as the definition of "may land".

## Considered Options

- **Start from Xcode's own template**: it commits the project file, has no package for the logic and no render tests, and its gate would be written by hand.

## Consequences

What the skeleton chose is recorded in `Mac/agent-xcode.toml`. A decision that departs from agent-xcode's rules is recorded here, as a decision of its own.
