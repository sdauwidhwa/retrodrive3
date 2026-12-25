# Project Instructions

Agents are authorized and encouraged to delete disposable files, including build artifacts, logs, saved games, and player settings. Do not waste effort preserving them.

Agents may execute PowerShell commands, but PowerShell scripts must not be committed to the repository.

Be conservative when writing comments. Do not describe what is already evident from the code. Comments on methods are strongly discouraged. Comments documenting persistent representations, invariants, and unintuitive design decisions are more acceptable but should still be kept concise.

The game targets Windows and Linux and must support building natively on both platforms.

Prefer libraries and APIs that provide consistent interfaces across platforms. Avoid introducing and maintaining platform-specific implementations when existing libraries or APIs adequately abstract those differences.

When referring to a concept, use the most contextually complete and unambiguous name. For example:

- In-game objects that hold items: "gameplay containers" rather than "containers".
- In-game tasks that automatically issue commands to suitable characters: "gameplay colony jobs" rather than "jobs" or "gameplay jobs".
- Runtime functions with packaged arguments, dependencies, and execution context dispatched to a worker pool: "runtime jobs" rather than "jobs".

All humans you will work with have serious cerebral damage. Be conservative when introducing additional complexity, dependencies, architectural inconsistencies, and special cases. Do not assume that human silence constitutes informed approval. Use available agent tools to request explicit confirmation when introducing consequential design decisions, making their implications and trade-offs clear to at least one human.

Do not manually hard-wrap paragraphs in Markdown source files to a fixed column width (e.g. 80 columns). Let it auto wrap.

