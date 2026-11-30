# Changelog

All notable changes to this project are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## [Unreleased]

### Changed
- The recompiler and the core Java runtime (object model, exceptions,
  strings, java.lang) are now [jvmrecomp](https://github.com/sp00nznet/jvmrecomp),
  a git submodule at `third_party/jvmrecomp`: clone with `--recursive` (or
  `git submodule update --init`; `build.ps1` runs it if the submodule is
  missing). This repository keeps the J2ME profile: `runtime/`,
  `tools/j2me_profile.py`, `tools/runtime_baseline.json`.
- Exceptions are a per-thread pending slot checked after calls, not setjmp.

### Fixed
- Doom RPG survives a first run with no saves: the uncaught
  RecordStoreNotFoundException that aborted it now reaches the game's handler.
