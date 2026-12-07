# SafeBand Bluetooth LE protocol (v1)

The wristband is a BLE **peripheral / GATT server**. The parent's phone is the
central. One phone is connected at a time.

## Advertising

| Field | Value |
|---|---|
| Name (scan response) | `SafeBand-XXXX` (last 4 hex digits of the MAC) |
| Service UUID (advertised) | `5afeba4d-0001-4c2a-9a8e-0a1b2c3d4e5f` |

Scan with a filter on the service UUID.

## Security

- Pairing uses **passkey entry with bonding** (LE Secure Connections, MITM).
  The band shows nothing; the 6-digit PIN is printed on the band
  (`PAIRING_PASSKEY` in `firmware/include/secrets.h`, default in `config.h`). Android shows its own
  PIN dialog the first time; after that the bond is reused.
- Every characteristic of the SafeBand service needs an **authenticated**
  link. On Android, call `createBond()` (or just write: Android starts pairing
  when the band answers "insufficient authentication").
- Holding the band's button for 5 s while powering it on forgets all phones.

## Characteristics

Base UUID `5afeba4d-XXXX-4c2a-9a8e-0a1b2c3d4e5f`. All integers are little-endian.

| Name | XXXX | Properties |
|---|---|---|
| Command | `0002` | Write |
| Status | `0003` | Read, Notify |
| Upload | `0004` | Write, Write Without Response |
| Info | `0005` | Read (UTF-8 text) |
| Battery Level (standard `0x180F` / `0x2A19`) | — | Read, Notify (no pairing needed) |

Request MTU 247 after connecting (the band asks for it too).

### Command (`0002`)

First byte is the opcode.

| Opcode | Name | Payload | Effect |
|---|---|---|---|
| `0x01` | PLAY | `id:u8` (0–31) | Play clip `id`. Missing clip → short "missing" beep and result `NotFound`. |
| `0x02` | STOP | — | Stop playback. |
| `0x03` | SET_VOLUME | `percent:u8` (0–100) | Saved across restarts. |
| `0x04` | SET_LED | `pattern:u8`, optional `seconds:u8` | Force an LED pattern (0 = until changed). `0xFF` returns to automatic. |
| `0x05` | FIND_ME | — | Band chirps and flashes both LEDs for 10 s. |
| `0x06` | DELETE_CLIP | `id:u8` | Remove a stored clip. |
| `0x07` | GET_STATUS | — | Just sends a Status notification. |
| `0x08` | TEST_BEEP | — | Short beep to test the speaker. |

LED patterns: `0` off, `1` green on, `2` red on, `3` green slow blink,
`4` red slow blink, `5` red fast blink, `6` red/green alternate, `7` both on.

Every command is answered with a Status notification whose `lastOpcode` is the
opcode and `lastResult` the result code.

### Status (`0003`), 16 bytes

| Offset | Size | Field |
|---|---|---|
| 0 | u8 | protocol version (1) |
| 1 | u8 | flags: bit0 playing, bit1 uploading, bit2 low battery, bit3 find-me active, bit4 LEDs forced by app |
| 2 | u8 | clip being played (`0xFF` none / beep) |
| 3 | u8 | volume 0–100 |
| 4 | u8 | battery % (`0xFF` unknown) |
| 5 | u8 | `lastResult` (see below) |
| 6 | u8 | `lastOpcode` (upload opcodes are reported as `0x80 | op`) |
| 7 | u8 | reserved |
| 8 | u32 | clip mask: bit *n* set when clip *n* is stored |
| 12 | u32 | upload: bytes received so far |

Result codes: `0` Ok, `1` BadRequest, `2` TooLarge, `3` NoSpace, `4` BadOffset,
`5` BadChecksum, `6` BadFormat, `7` IoError, `8` NotFound, `9` Busy.

### Upload (`0004`): sending a recording in the parent's voice

The file must be a WAV, **PCM 16-bit (or 8-bit), mono, 8–48 kHz**. 16 kHz mono
16-bit is recommended (32 KB per second, about 40 s of audio fit on a 4 MB
board). Max 512 KB per clip.

1. `0x01 BEGIN` `id:u8` `size:u32` → Status with result.
2. `0x02 DATA` `offset:u32` `bytes…` — sequential chunks, up to MTU−3−5 bytes
   each (239 with MTU 247). Use Write With Response for simple flow control, or
   Write Without Response and watch the progress notifications (sent every
   4 KB and on any error). On `BadOffset`, resume from `uploadOffset` in Status.
3. `0x03 END` `crc32:u32` (standard CRC-32, `java.util.zip.CRC32`) → the clip is
   checked and saved as clip `id`, replacing any old one.
4. `0x04 ABORT` cancels. A disconnect also cancels.

### Info (`0005`)

Text like `fw=0.2.0;proto=1;clips=32;maxClip=524288;free=1234567;audio=buzzer`.

`audio` is the band's sound output:

- `i2s`: amplifier + speaker. `PLAY` plays the stored WAV clip; a missing clip
  gives a short beep and result `NotFound`.
- `dac`: ESP32 built-in DAC driving a small amplifier and speaker (PAM8403,
  LM386, or an ISD1820 board in feed-through mode). Same behaviour as `i2s`
  (voice clips). This is the firmware default from 0.2.0.
- `buzzer`: buzzer module, **no voice**. `PLAY` with any id 0–31 plays that
  id's beep pattern and returns `Ok`; uploads still work but are not heard.
  The app should say "beep mode" next to the message buttons and may hide
  recording/upload. `SET_VOLUME` 0 mutes, any other value is full volume.
  If an ISD1820 module is fitted (`PIN_ISD_PLAYL`), message `ISD_CLIP_ID`
  (31 by default) plays the one voice message recorded on that module.

Firmware 0.1.0 has no `audio` key: treat it as `i2s`. Battery level reads
`0xFF` (unknown) when no battery is wired (USB power).

## Suggested clip ids

| id | Message (Arabic) | Meaning |
|---|---|---|
| 0 | أنا أراك، لا تذهب بعيدًا | I see you, don't go far |
| 1 | لا تتشاجر مع الأطفال | Don't fight with the kids |
| 2 | تعالَ إليّ الآن | Come to me now |
| 3 | اشرب ماءً | Drink some water |
| 4 | حان وقت العودة إلى البيت | Time to go home |
| 5 | أحسنت، أنا فخور بك | Well done, I'm proud of you |
| 31 | ارجع إلى أبيك/أمك، أنت بعيد | Played **by the band itself** when the phone is lost |

## Out-of-range behaviour

- **Phone side (app):** vibrate/alarm when the link drops, or when RSSI stays
  below a threshold (e.g. −85 dBm) for a few seconds. The band's connection
  supervision timeout is 4 s.
- **Band side:** red LED blinks slowly when the signal is weak, fast when the
  link is lost; after 10 s lost it plays clip 31 (or an alert beep), repeating
  every 30 s until the phone reconnects. The band keeps advertising so the app
  can reconnect automatically.
