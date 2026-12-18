<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/wordmark-dark.png">
    <img src="assets/wordmark-light.png" width="260" alt="BeFM">
  </picture>
</p>

English · [日本語](README.ja.md)

BeFM is a LeviLamina mod for Minecraft Bedrock Edition. Talk to nearby players and hear their voices fade as they move away.

[Download](https://github.com/liNoyn/BeFM/releases/tag/v0.1.0) · [Installation](INSTALL.md) · [Troubleshooting](INSTALL.md#troubleshooting) · [Changelog](CHANGELOG.md)

## Microphone

Hold <kbd>V</kbd> to talk. For voice activation, open settings with <kbd>J</kbd>, click **Push to Talk** to switch to **Voice Activation** and select **Done** to save.

<img src="assets/screenshots/en/settings.png" width="640" alt="Microphone and playback settings">

Use **Mic Test** to check your level. Other players cannot hear you during the test.

### Keys and devices

Open **Keys & Devices** to change the talk and whisper keys. Click a device name to cycle through the available devices. Return to settings, save with **Done** and reconnect to switch devices. **Auto Gain** and **Echo Cancel** are off by default. If other players hear their own voices through your speakers, try enabling **Echo Cancel**. The local mic test bypasses this setting.

<img src="assets/screenshots/en/devices.png" width="640" alt="Talk and whisper keys, input and output devices and automatic microphone gain">

In relay mode the settings screen shows the approximate round-trip time and the percentage of unanswered probes. This does not measure voice packet loss.

## Groups

Press <kbd>G</kbd> to stay in touch when you split up. One player creates a group with **New Group**. Everyone else selects its name from the list.

<img src="assets/screenshots/en/groups.png" width="640" alt="The group Test is highlighted as joined">

## Player volume

If one player sounds too loud, open <kbd>J</kbd> → **Player Volumes** and select their name. Volume and mute settings apply only on your device.

<img src="assets/screenshots/en/volume.png" width="640" alt="One player's volume set to 75 percent">

## Installation

Both the server and each voice chat client need LeviLamina on Windows x64. See the [installation guide](INSTALL.md).

## Build

On Windows x64, install Visual Studio 2022 with Desktop development with C++, LLVM, Git, CMake, Xmake, Python 3.11 or later and PowerShell 7. Run the following from the repository root to test and build the client, server and relay in `dist/`.

```powershell
pwsh -File scripts/build-all.ps1
```

## License

You can use BeFM’s original code under either the [GNU LGPL v3](LICENSE.md) or the [GNU GPL v3](COPYING.md). The logo and wordmarks are excluded. [Third-party components](THIRD_PARTY_NOTICES.md) retain their own licenses.

The v0.1.0 binaries retain their [original terms](https://github.com/liNoyn/BeFM/blob/v0.1.0/LICENSE).
