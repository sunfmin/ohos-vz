# System-level cross-app region capture and Chinese voice handoff

Users need to circle a region and speak or type Chinese from any OpenHarmony app, confirm cropped evidence and recipient project before sending, and return to their original position without leaking full-screen pixels, out-of-region private text, terminal history, or always-on audio.

## Decision

- Ship Stage-mode ArkUI system entry (`Mac/Guest/Capture/`, `com.sunfmin.capture`) triggered by touch, pen, or shortcut (`Mac/Guest/agent/ohcapture`, `Desktop.capture` `⌘4` -> `ohvz-desktop` `C`), talking to `ohagentd` over a `0660` `--capture-socket`.
- Add `Mac/Guest/agent/system_capture.h` and `Mac/Guest/agent/voice_asr.h` (tested offline by `Mac/Tests/Guest/system_capture_test.cpp` and `Mac/Tests/standins/whisper-standin`):
  - Probe WindowManagerService, `/proc/<pid>/cmdline`, and `bm dump` first; refuse privacy-mode, sensitive, unauthorized, or disabled windows with reasons and zero screenshots.
  - Crop only the selected sub-region via ImageKit, unlink the temp full frame immediately, reject default full-screen uploads, filter layout text inside the crop, exclude passwords and Ghostty history, and mount only the confirmed crop via `ohdev-enter --evidence-file`.
  - Route via /app/scene.json, AppScope/app.json5, and .ohdev/app.json; block blind sends on ambiguity until the user picks a project or isolated read-only `ask-only` mode (UID `59990`, `0700`).
  - Keep dual mic authorization (Mac switch + guest `ohos.permission.MICROPHONE`), record strictly while pressed, stop on release/cancel/hide, detect silence, run on-device ARM64 `whisper-cli` + `ggml-base.bin`, unlink temp WAVs, and keep text fallback.
- Provide `ohagent-ctl disable-system-entry` to disable global entry and voice auth while keeping in-app selection and chat active.

## Considered Options

- **Per-app SDK integration**: cannot cover arbitrary or system apps.
- **Always-on mic or cloud ASR**: breaks silence guarantees and adds cost.
- **Full-screen upload**: exposes out-of-region private text and terminal history.

## Limits and Measurements

Measured via `factorium worker exclusive` on Apple Silicon isolated Oniro 7.0 ARM64 VM clones (4 vCPU, 4 GiB RAM; not physical hardware):

- `python3 scripts/verify-system-capture-voice.py --speech-dir Mac/.build/speech --out-dir out/lightbox/system-capture` (`197.91s`): prep `20.40s`, landscape `1280x800` boot `22.45s`, install `25.58s`, on-device ARM64 `whisper-cli` ASR `1.14s` (`focus-timer`, `448x256`) and `1.16s` (`MemoBoard`, `702x114`, private text excluded, real `setWindowPrivacyMode(true)` blocked), portrait `800x1280` `9.29s` (`740x106`), viewport `960x640` `8.85s` (`516x116`), undo & secret scan clean.
- `./Mac/Tests/Guest/run.sh`, `truefit contract --real whisper` (3/3 vs `whisper.cpp 1.9.6`), Lightbox batch `74` (10 screenshots).

## Consequences

`ohcapture`, `system_capture.h`, `voice_asr.h`, and `ohdev-enter --evidence-file` support cross-app workflows; `ohagent-ctl disable-system-entry` restores in-app selection and text chat.
