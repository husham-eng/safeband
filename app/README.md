# SafeBand parent app (Android)

The parent's app for the SafeBand wristband. It talks to the band over
Bluetooth Low Energy using [`docs/BLE_PROTOCOL.md`](../docs/BLE_PROTOCOL.md).
Arabic interface, Android 8.0 or newer.

## What it does

- **Find and pair** the band (`SafeBand-XXXX`) with its 6-digit PIN, then
  reconnect to it automatically.
- **Voice messages:** ten buttons (e.g. «أنا أراك، لا تذهب بعيدًا»,
  «لا تتشاجر مع الأطفال»). Tap to play on the band. Long-press to:
  record it in your own voice, make it with the phone's Arabic text-to-speech,
  pick a WAV file, rename the button, or delete it from the band.
  Everything is converted to 16 kHz mono 16-bit WAV before sending.
- **Out-of-range alarm:** the phone vibrates and rings when the link drops, and
  (optional) when the signal stays weaker than the chosen threshold for 6 s.
  It runs in a foreground service, so it works with the screen off.
- The clip the band plays by itself when it loses the phone (clip 31) can be
  recorded from the "تنبيه الابتعاد" card.
- Battery level, signal strength, volume, find-me, speaker test, red/green LED.
- Buzzer bands (firmware 0.2.0+, Info `audio=buzzer`): the buttons play beep
  patterns, recording/upload is hidden, volume is on/off, and the battery shows
  "USB" when the band reports none.

## Getting the APK (no Android Studio needed)

GitHub Actions (`.github/workflows/android.yml`) builds the APK on every push
that touches `app/`:

- On every push, it is published as the **app-latest** release:
  `https://github.com/husham-eng/safeband/releases/tag/app-latest`
  (open it on the phone and tap `SafeBand.apk`).
- On any branch or pull request, it is attached to the workflow run as the
  `SafeBand-apk` artifact (a zip containing the APK).

All builds are signed with the same debug key (`safeband-debug.p12`), so a new
APK installs over the old one and keeps your settings.

## Building yourself

Open the `app/` folder in Android Studio, or run `./gradlew assembleDebug`
(JDK 17 and the Android SDK needed). Output: `build/outputs/apk/debug/`.

## Tips

- If the band was reset (button held at power-up), delete it in the phone's
  Bluetooth settings, then pair it again from the app.
- Some phones stop background apps to save battery. If the alarm does not ring
  with the screen off, set the app's battery usage to "Unrestricted".
