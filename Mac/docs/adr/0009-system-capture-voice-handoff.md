# System-level cross-app region capture and Chinese voice handoff on OpenHarmony

Users need to circle a sub-region and speak or type Chinese from any OpenHarmony app, review cropped evidence and recipient project before sending, and return to their original position without leaking full-screen content, out-of-region private text, terminal history, or always-on audio.

## Decision

- Ship a system-level Stage-mode ArkUI entry (`Mac/Guest/Capture/`, `com.sunfmin.capture`) triggered via touch, pen (`SourceTool.Pen`), or device shortcut (`/data/tools/ohcapture trigger`, `Desktop.capture` `⌘4` -> `ohvz-desktop` `C`), talking to `ohagentd` over a `0660` `--capture-socket`.
- Add `Mac/Guest/agent/system_capture.h` and `Mac/Guest/agent/voice_asr.h` (tested offline by `Mac/Tests/Guest/system_capture_test.cpp` and `truefit`-verified `Mac/Tests/standins/whisper-standin`):
  - Probe `WindowManagerService` (`hidumper -s WindowManagerService -a '-a'` / `-w <id>`), `/proc/<pid>/cmdline`, and `bm dump` before capture; refuse `isPrivacyMode`, sensitive windows, missing permission, or disabled global entry without taking screenshots or bypassing restrictions.
  - Crop only the explicitly selected sub-region via `@kit.ImageKit` into a private PNG, immediately delete the temporary full-screen snapshot, disallow default full-screen uploads, filter layout text strictly inside the crop rect, exclude password fields and Ghostty terminal history, and pass only the confirmed crop into `ohdev-enter --evidence-file` (`/run/evidence/crop.png`).
  - Route apps via `scene.json`, `AppScope/app.json5`, and `.ohdev/app.json`; block blind sends on cross-project ambiguity until the user picks a project or isolated read-only `ask-only` mode (UID `59990`, `0700`, writes denied).
  - Preserve dual microphone authorization (Mac per-session switch + guest `ohos.permission.MICROPHONE`), record via `AudioCapturer` strictly while pressed, stop/release immediately on release/cancel/hide, detect digital silence, transcribe Chinese offline on-device with static ARM64 `whisper-cli` + `ggml-base.bin`, delete temporary WAVs immediately, and always keep editable plain-text fallback.
- Provide `ohagent-ctl disable-system-entry` to turn off global capture and voice authorization while preserving in-app preview selection and standalone `com.sunfmin.agent` chat.

## Considered Options

- **Per-app SDK integration**: cannot cover arbitrary or system apps without modifying each app.
- **Always-on mic or cloud ASR**: breaks dual-authorization silence guarantees, risks leaking unconfirmed speech, and adds external cost.
- **Full-screen screenshot upload**: exposes out-of-region private text and terminal history.

## Limits and Measurements

Measured via `factorium worker exclusive` on Apple Silicon with isolated APFS clones of Oniro 7.0 ARM64 (`Linux 6.6.101 aarch64`, 4 vCPU, 4 GiB RAM; VM, not physical hardware):

- `python3 scripts/verify-system-capture-voice.py --speech-dir Mac/.build/speech --out-dir out/lightbox/system-capture` (`197.91s`): artifact prep `20.40s`, landscape `1280x800` boot `22.45s`, guest install `25.58s`, on-device ARM64 `whisper-cli` (`ggml-base.bin`) Chinese ASR `1.14s` (`focus-timer`, crop `448x256`) and `1.16s` (`MemoBoard`, crop `702x114`, out-of-region private text excluded, real `setWindowPrivacyMode(true)` blocked), portrait `800x1280` reboot `9.29s` (crop `740x106`), third viewport `960x640` reboot `8.85s` (crop `516x116`), undo & secret scan `NO_SECRETS_FOUND`.
- `./Mac/Tests/Guest/run.sh` and `truefit contract --real whisper` (3/3 cases agree against `whisper.cpp 1.9.6`); Lightbox batch `74` (10 screenshots).

## Consequences

Future system launcher or multi-agent workflows reuse `ohcapture`, `system_capture.h`, `voice_asr.h`, and `ohdev-enter --evidence-file`. `ohagent-ctl disable-system-entry` cleanly reverts global entry and voice auth while keeping in-app selection and text chat active.
