# Installation

[English](INSTALL.md) · [日本語](INSTALL.ja.md) · [Back to README](README.md)

Download the ZIP for your side from [BeFM 0.1.0](https://github.com/liNoyn/BeFM/releases/tag/v0.1.0). These instructions cover Windows x64, Minecraft Bedrock 1.26.60.05 and LeviLamina 26.60.13.

## Installing or updating

1. Stop Minecraft and the dedicated server. For an update, back up each existing `mods/BeFM` folder outside `mods`.
2. Extract `BeFM-server.zip` into the server’s `mods` directory. Extract `BeFM-client.zip` into the `mods` directory of each Minecraft instance that will use voice chat.
3. Check that each side has `mods/BeFM/manifest.json` and `mods/BeFM/BeFM.dll`. The DLLs have the same name but are different builds. Keep `BeFM-Capture.exe` and `OpenAL32.dll` next to the client DLL.
4. Start the server, join the world and press **J**. Once the panel says **Connected**, run **Mic Test**. Stop the test before holding **V** to talk.

Voice traffic goes through the game server by default. An external relay can move that traffic to another network. Configure the relay separately before switching modes.

## Optional relay

Extract `BeFM-relay.zip` on a separate Windows x64 host. Run `BeFM-Relay.exe` in a writable directory. On first launch it creates `relay_config.json` and exits.

1. Generate 64 random alphanumeric characters with a password manager. Set the relay’s `masterSecret` and the server’s `relayMasterSecret` in `mods/BeFM/config/server_config.json` to the same value. Keep it off clients.
2. On the server set `transportMode` to `relay`, `udpPublicHost` to the relay address and `udpPort` to the relay’s `bindPort`. Allow incoming UDP on that port on the relay.
3. Start the relay, then the game server. To switch back, set `transportMode` to `raknet` and restart the game server.

## Troubleshooting

| Symptom | What to check |
| --- | --- |
| J does nothing | Try `/voice settings`. Check the client archive and look for a nested `mods/BeFM/BeFM` folder. |
| The microphone meter stays empty | Start **Mic Test**. Check **Keys & Devices**, save your input selection and reconnect. |
| The panel is in Japanese | Press **J**, open **キーとデバイス** at the bottom left, then press **言語** until you see **Language: English**. Save with **Back to Settings** → **Done**. |
| Other players hear themselves | Use headphones or try **Echo Cancel**. Mic Test bypasses echo cancellation. |

[Report a problem](https://github.com/liNoyn/BeFM/issues/new?template=bug.yml) with your versions and steps to reproduce it. Omit configuration files, keys, IP addresses and player identifiers.
