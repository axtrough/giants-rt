# AGENTS.md: for Codex and other coding agents

Read [CLAUDE.md](CLAUDE.md) first: its rules are for every agent, not only Claude. What works and what does not is in
[docs/STATUS.md](docs/STATUS.md), how to build in [docs/development.md](docs/development.md).

## More than one agent works here

- **Say what you work on** before you change a file: one line in `out/agents.txt` (not in git), with your name, the time, the files.
  Take the line out when the work is committed. Leave files alone that another agent's line names.
- **One game, one build at a time.** Both use the same exe and graphics card, and measurements are worthless while something
  else runs. Look for `giantsrecompiled.exe` first; if it runs, wait. Never close one that you did not start: it may be the owner's.
- **Small commits, only your own files:** `git add <file>`, never `git add -A`. No `git stash`, `reset --hard` or `checkout` over
  changes you did not make. `git pull --rebase` only with a clean tree; never force a push.

## The renderer

- The code is `src/hooks/native_*.cpp` and `src/hooks/shaders/native_light.hlsl`. After a change of a shader run
  `python src/hooks/shaders/build_native_light.py src/hooks/shaders` and commit the header it writes too.
- Light comes from real sources (sun, sky, lamps, glowing things) and is ray traced. The original picture is the guide for colour,
  material and mood; its baked light is not to be added back.
- Faster must not mean worse: compare a saved scene (F7, `tools/frame_replay`) before and after.
- Nothing counts as done until it was seen in the running game, and nothing goes into git that belongs to the game: no
  textures, models, sounds, saves or figure files. Every push is public.
- Tests play on copies: `tools/play/play.py` makes them. Never point a test at the owner's saves.
