# 0033. A Windows package next to the macOS one

Date: 2026-12-14 · Status: accepted

## Context

The engine and its tests already built and ran on Windows in CI, but the device did not: the
Max external was a macOS bundle (`sus~.mxo`), found its data with `dladdr` from inside the
bundle, and kept user files under `~/Library/Application Support`. Many Live users, the main
author included, produce on Windows.

## Decision

- The external builds as `sus~.mxe64` (x64) with MSVC, linked against the Max SDK's `MaxAPI.lib`
  and `MaxAudio.lib`, with the static C runtime as the SDK does, so no Visual C++ redistributable
  is needed. The same source file serves both platforms.
- `device/paths` is platform-neutral: the user folder is `<app data>/sus`, where app data is
  `~/Library/Application Support` on macOS and `%APPDATA%` on Windows; `package_folder`
  recognises both the bundle layout and a bare `.mxe64`; exported MIDI goes to `Music/sus` in
  the user's home folder. Environment values and file names are handled as UTF-8 / UTF-16, so
  chord names such as `Cø7` and non-ASCII user names survive.
- One standard-library packager (`ml/device/package.py`) assembles the folder on both
  platforms; the checker recognises either external and, for Windows, parses the DLL to confirm
  it is x64 and exports `ext_main`.
- The release workflow builds the device file once (Linux, where the engine's Python module
  builds easily), packages macOS and Windows in parallel, checks each from a fresh unzip with a
  headless run of the real model, and, before publishing, checks that both zips are identical
  apart from the external.

## Consequences

- Windows is built and checked in CI, but at the time of writing nobody had played it in Live;
  the first real test is a user's Windows machine. Problems that only Max itself shows (the device
  failing to find `sus~`, Windows blocking a downloaded DLL) are covered in the user guide's
  troubleshooting section.
- The `.mxe64` is unsigned; Windows may mark it as downloaded. The guide asks users to unblock
  the zip before extracting it.
- `user_folder` and `adopt_old_user_files` now take the app-data folder rather than the home
  folder: callers outside the external (none today) must pass `app_data_folder()`.
