# M5Tab5 Gemini 4 Client

ESP-IDF firmware for the **M5Stack Tab5** (`ESP32-P4` + `ESP32-C6` Wi-Fi 6 coprocessor + physical I2C keyboard) turning it into a standalone **Gemini 4** voice & text assistant.

## Features

- **Gemini 4 Live (Voice Chat):** Full-duplex 48 kHz audio (ES8388 speaker DAC + ES7210 quad-mic ADC) over WebSocket `BidiGenerateContent`, live user & model transcripts, animated voice orb, barge-in / interrupt, Auto Gate / Push-to-Talk / Open Mic echo modes, Google Search grounding, and quick-type voice prompts.
- **Gemini 4 Hydrogen & Neon (Text Chat):** Streaming HTTPS SSE chat with configurable thinking level (`low` / `medium` / `high`), multi-turn history, and 1-tap toggles for **Google Search grounding**, **URL Context**, and **Code Execution** (inline `[Code]` / `[Output]` blocks and source footers).
- **Optional System Instructions:** Custom system prompt configurable in Settings (applies to both Text and Live modes; leave blank to omit).
- **On-Device Settings UI (`Ctrl+S`):** Configure Wi-Fi (with nearby network scanner), Gemini API key (masked, persisted in NVS), optional system instructions, Live voice (`Puck`, `Charon`, `Kore`, `Fenrir`, `Aoede`), thinking level, speaker volume, and display brightness.
- **Physical M5Tab5 Keyboard Support:** I2C String-mode driver with hotplug detection, Shift/Alt/Ctrl shortcuts, and full text editing.
- **Full CJK (Chinese/Japanese/Korean) Rendering:** LVGL 9 `TinyTTF` composite fallback font (`HarmonyOS Sans SC` or any TrueType CJK font flashed to the `cjk_font` partition) plus built-in `SourceHanSansSC 16 CJK` fallback.
- **Battery Power Management:** Automatic shutdown after 5 minutes idle on battery (with 30-second screen dim + countdown; stays awake on USB or during active Live/Text sessions), plus a manual Power Off button in the header.

## Keyboard Shortcuts

| Shortcut | Action |
|---|---|
| `Ctrl+1` / `Ctrl+2` / `Ctrl+3` | Switch to Live Voice / Hydrogen / Neon |
| `Ctrl+S` | Open / Close Settings |
| `Ctrl+N` or `Ctrl+L` | New Chat / Clear Transcript |
| `Ctrl+M` | Mute / Unmute Mic (Live) |
| `Ctrl+T` | Cycle Thinking Level |
| `Ctrl+` `+` / `-` | Volume Up / Down |
| `Enter` / `Alt+Enter` | Send prompt / Newline (in Text Chat) |
| `Space` | Interrupt / Push-to-Talk (in Live Voice when input is empty) |
| `Up` / `Down` | Scroll chat / transcript |
| `Esc` | Cancel generation / clear input / close modal |

## Build & Flash

Requires **ESP-IDF v5.4.x** (`esp32p4` target).

```bash
idf.py set-target esp32p4
idf.py build
idf.py -p COM3 flash
```

### Optional: Full CJK TrueType Font Partition

To render full Simplified/Traditional Chinese, Japanese, and Korean glyphs via LVGL `TinyTTF`, pack any `.ttf` font (e.g., Noto Sans CJK / HarmonyOS Sans SC, up to 8.5 MB) with [tools/mkfont.py](tools/mkfont.py) and flash it once to the `cjk_font` partition at `0x620000`:

```bash
python tools/mkfont.py YourCJKFont.ttf -o cjk_font.bin
python -m esptool --chip esp32p4 -p COM3 -b 921600 write_flash 0x620000 cjk_font.bin
```

If `cjk_font` is not flashed, the firmware falls back automatically to the built-in `lv_font_source_han_sans_sc_16_cjk`.

## Security Note

Wi-Fi credentials and your Gemini API key are entered on-device via Settings (`Ctrl+S`) and stored locally in the ESP32-P4 NVS partition (`0x9000`). No secrets are stored in this repository.
