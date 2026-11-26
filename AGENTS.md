# inquisitor-port

This is a clean-room, native pure-C11 and SDL2 port of *Inquisitor* (2009/2012, Cinemax s.r.o. / Wooden Dragon), based on the owner's GOG v1.10.18 copy. Target Linux `x86_64` and `aarch64`. The Khadas VIM1S is the minimum hardware target.

1. **Clean-room discipline.** Never copy, paste, commit, or link original code, disassembly, decompiler output, pseudocode, dialogue or script text, or game assets. Disassembly and reverse engineering may inform only prose format notes in `docs/formats/*.md`. The parity sources of truth are the owner's GOG v1.10.18 copy and `docs/plan/MASTER-PLAN.md` §1.
2. **Classic parity and owner-approved additions.** Preserve full 1:1 Classic Mode parity. On 2026-11-26 the owner approved the following under D-003. Record prior owner approval in `DECISIONS.md` for any other addition.
   - Full touch support across both menus and isometric gameplay (tap-to-move/interact/attack, drag-and-drop inventory, touch hotbar/quick-cast, long-press or two-finger secondary action, with strict `SDL_TOUCH_MOUSEID` deduplication).
   - Controllers support all screens and gameplay actions. Mouse and keyboard remain the 1:1 reference input.
   - Load all four original GOG v1.10.18 languages from the owner's GOG installers. Use English, original Czech, French, and Spanish with zero invented translations.
   - Milestone L6 adds Eternal Inquisition Mode, an opt-in Diablo II-style endless endgame strictly isolated from Classic 1:1 Mode. It uses only the owner's `.dat` assets, with zero new external art.
3. **Single-player only.** Match the original's single-player scope. Online play and a networking stack are prohibited.
4. **Language and dependencies.** Use pure C11, SDL2, CMake with Ninja, and clang or gcc. The core must contain no C++. **No Python anywhere.** New dependencies require written size and licence justification in `DECISIONS.md` under D-009.
5. **VIM1S budgets.** Treat `docs/plan/MASTER-PLAN.md` §6 budgets as hard acceptance criteria. Start with an ARM64 cgroup proxy and confirm on real VIM1S hardware at L4, L5, and L6.
6. **Deterministic simulation.** Use a fixed tick and seeded SplitMix64 RNG. Canonical FNV-1a/64 digests must match across `x86_64`, `qemu-aarch64`, and VIM1S.
7. **Pre-commit gate.** Link `.git/hooks/pre-commit` to `/srv/storage/projects/organizer/git-hooks/pre-commit`. The hook uses `/usr/local/bin/aio-review-gate` with pool order `gemini-flex -> codex-oauth -> openai-flex -> agy`. See `organizer/GIT-HOOKS.md`.
8. **Hygiene.** One repo, one writer. Use at most 35 tool calls per slice and keep `tools/check-clean.sh` green (from `L0-01` onward). Build in `build/` or `/srv/storage/tmp`, with `TMPDIR=/srv/storage/tmp`. Never build in `/tmp`.
