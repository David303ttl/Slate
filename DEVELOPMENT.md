# Development

## Local toolchain locations

- `C:\Temp` is disposable. Never install or stage pinned toolchains, interpreters, installers, package caches or other durable state there, and never point `SLATE_TOOLCHAIN_DIR` into it. The tooling rejects a toolchain directory under `C:\Temp`.
- `.\tools\slate.ps1 setup` (Windows) or `./tools/slate.sh setup` (Linux) installs the pinned packages into the git-ignored `.toolchain/`; `SLATE_TOOLCHAIN_DIR` relocates it.
- Keep scratch files in the system temporary directory; `build/` and `artifacts/` stay generated results only.
- To change a pinned tool, update its `packages` entry (URL, SHA-256, archive layout) and its `tools` version pattern in `tools/environment/toolchain.lock.json`, then run `setup` and `doctor`. `setup` replaces a package whose SHA-256 changed.
- When the locked Python changes, also update the tooling contract and `tools/environment/manager-packaging.txt`, and delete `build/manager-packaging/environment` so `package-manager` rebuilds it from the current interpreter.

## Source names and comments

Applies to Slate-owned firmware, tools, tests, build definitions, templates and generated source.

- Use generic technical names for files, modules and symbols. Comments, docstrings and diagnostics describe current behavior, constraints and ownership.
- Keep comments and docstrings concise and technical. Explain why the current code behaves as it does when that is not apparent from the code. Omit implementation history, revision narratives and nontechnical prose.
- Keep playbook and planning document names, planning phase/stage/step labels, milestone names, task names and IDs, and other implementation-order terminology out of source.
- Technical terms such as oscillator phase and encoder phase remain valid.
- Keep status in [docs/STATUS.md](docs/STATUS.md). Code must make sense independently of it.
- Fix generated-source violations in their schema, generator or template; regenerate the output.

## Clean cutovers

Follow the [repository clean-cutover policy](AGENTS.md#mandatory-clean-cutover-policy). Maintain one current schema, format, wire contract and implementation. Change producers, consumers, generated bindings, fixtures and current documentation together. Keep existing version fields unchanged. Delete superseded paths and recreate development data; do not add migrations, legacy handling, compatibility fixtures or backward-compatibility branches.

## Commit messages

Every new Slate commit must use [Conventional Commits 1.0.0](https://www.conventionalcommits.org/en/v1.0.0/), including merge, squash and revert commits. Edit generated messages as needed before creating the commit.

Commits and pull-request descriptions carry no AI attribution: no `Co-Authored-By` trailer naming an assistant, no "Generated with" line and no tool credit. The author is the configured Git user. Before pushing, check with `git log --format=%B origin/master..HEAD | grep -iE "co-authored-by|generated with"`; the command must print nothing.

Write the subject as `<type>[(<scope>)][!]: <description>`. Use `feat` for new features and `fix` for bug fixes. Use a type such as `docs`, `build`, `refactor`, `perf` or `test` when it describes the change. Mark breaking changes with `!` immediately before the colon or with a `BREAKING CHANGE:` footer. Add a blank line before an optional body or footer section.

Examples

- `feat(midi): add velocity response to SUB`
- `fix(seq): preserve clock phase on restart`
- `docs: document the commit message policy`

## Authorities

- [Repository rules](AGENTS.md): licensing, languages and source policy.
- [Tooling contract](docs/architecture/specifications/tooling/development-tooling-boundary.md): commands and verification.
- [Status](docs/STATUS.md): current status and open items.
