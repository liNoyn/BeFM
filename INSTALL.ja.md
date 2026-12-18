# 導入手順

[English](INSTALL.md) · 日本語 · [README に戻る](README.ja.md)

[BeFM 0.1.0](https://github.com/liNoyn/BeFM/releases/tag/v0.1.0) から用途に合った ZIP をダウンロードします。対応環境は Windows x64、Minecraft Bedrock 1.26.60.05、LeviLamina 26.60.13 です。

## インストールと更新

1. Minecraft とサーバーを停止します。更新する場合は、それぞれの `mods/BeFM` を `mods` の外にバックアップします。
2. サーバーの `mods` に `BeFM-server.zip` を展開します。通話する人は、使用する Minecraft の `mods` に `BeFM-client.zip` を展開します。
3. 両方に `mods/BeFM/manifest.json` と `mods/BeFM/BeFM.dll` があることを確認します。DLL は同名ですが中身が異なります。クライアントでは `BeFM-Capture.exe` と `OpenAL32.dll` も DLL と同じ場所に置きます。
4. サーバーを起動してワールドに参加し、**J** で「接続済み」と表示されたら「マイクテスト」で音量を確認します。テストを停止してから **V** を押して話します。

初期設定では音声もゲームサーバーを通ります。ゲームサーバーの送信量を抑えたい場合は、別回線にリレーを設置してから通信方式を切り替えてください。

## 外部リレー（任意）

別の Windows x64 マシンで `BeFM-relay.zip` を展開し、書き込み可能なフォルダーで `BeFM-Relay.exe` を実行します。初回は `relay_config.json` を作成して停止します。

1. パスワード生成ツールでランダムな英数字を64文字生成します。リレーの `masterSecret` とサーバーの `mods/BeFM/config/server_config.json` の `relayMasterSecret` に同じ値を設定します。クライアントには渡さないでください。
2. サーバーの `transportMode` を `relay`、`udpPublicHost` をリレーの接続先、`udpPort` をリレーの `bindPort` に合わせます。リレー側でその UDP ポートを受信できるようにします。
3. リレー、ゲームサーバーの順に起動します。通常の接続に戻すには `transportMode` を `raknet` に戻してゲームサーバーを再起動します。

## 困ったときは

| 症状 | 確認すること |
| --- | --- |
| J で設定が開かない | `/voice settings` を試します。クライアント用 ZIP を使ったか、`mods/BeFM/BeFM` と二重に展開していないかも確認します。 |
| 入力レベルが動かない | 「マイクテスト」を開始します。「キーとデバイス」でマイクを変更したら、保存して再接続します。 |
| 英語で表示される | **J** → **Keys & Devices** → **Language** で「日本語」か「自動」を選び、「設定に戻る」→「完了」で保存します。 |
| 相手に声が返る | ヘッドホンを使うか、「エコー除去」を試します。マイクテスト中はエコー除去が働きません。 |

[不具合の報告](https://github.com/liNoyn/BeFM/issues/new?template=bug.yml)にはバージョンと再現手順を添えてください。設定ファイル、秘密鍵、IP アドレス、プレイヤーの識別情報は載せないでください。
