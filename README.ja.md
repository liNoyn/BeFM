<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/wordmark-dark.png">
    <img src="assets/wordmark-light.png" width="260" alt="BeFM">
  </picture>
</p>

[English](README.md) · 日本語

BeFM は Minecraft Bedrock Edition 用の LeviLamina Mod です。近くのプレイヤーとボイスチャットができ、相手から離れるほど声が小さくなります。

[ダウンロード](https://github.com/liNoyn/BeFM/releases/tag/v0.1.0) · [導入手順](INSTALL.ja.md) · [困ったときは](INSTALL.ja.md#困ったときは) · [更新履歴](CHANGELOG.md#日本語)

## マイクの設定

初期設定では <kbd>V</kbd> を押している間だけ声が届きます。話し始めたら自動で送信するようにしたいときは、<kbd>J</kbd> で設定を開き、「プッシュトゥトーク」を押して「音声検出」に切り替え、「完了」で保存します。

<img src="assets/screenshots/settings.png" width="640" alt="ボイスチャット設定。左列に入力方式とマイクテスト、右列に入力レベルとプレイヤー別の音量がある">

「マイクテスト」を押すと、自分の声がどんな音量で聞こえるかを確認できます。テスト中の声はほかのプレイヤーには届きません。

### キーとデバイス

「通話」か「ささやき」を選び、割り当てたい英字か数字を押します。マイクと出力は、ボタンを押すたびに候補が切り替わります。「設定に戻る」から「完了」で保存してください。デバイスの変更は再接続後に反映されます。

相手から「自分の声が返ってくる」と言われたら、「エコー除去」をオンにしてみてください。初期設定ではオフです。マイクテスト中はエコー除去が働きません。

<img src="assets/screenshots/devices.png" width="640" alt="通話とささやきのキー、マイク、出力、自動音量調整の設定">

外部リレーの利用時は、設定画面に応答時間と確認通信の「応答なし」の割合が表示されます。音声パケット自体の欠落率は測定していません。

## 離れた場所で話す

拠点と探索先で通話を続けるには、<kbd>G</kbd> で同じグループに参加します。最初の一人が「新規作成」でグループを作り、ほかの人は一覧からその名前を選びます。

<img src="assets/screenshots/groups.png" width="640" alt="ボイスグループの一覧。「Test」に参加中で、左下に新規作成ボタンがある">

グループの会話を周りの人にも聞かせたいときは、作成時に通話モードを「公開」にします。周りの声を聞かずにメンバーだけで話すときは「専用」を選びます。

## 一人だけ声が大きいとき

<kbd>J</kbd> →「プレイヤー別の音量」から相手を選びます。音量やミュートの設定は自分の端末にだけ保存されます。

<img src="assets/screenshots/volume.png" width="640" alt="個別音量の設定例。TestPlayer36 の音量を75%に下げた状態">

## 対応環境

Windows x64 版の LeviLamina で動作します。サーバーと、通話に参加する各プレイヤーのクライアントに BeFM を導入する必要があります。

[導入手順](INSTALL.ja.md)

## ビルド

Windows x64 で Visual Studio 2022 の C++ 開発環境、LLVM、Git、CMake、Xmake、Python 3.11 以降、PowerShell 7 を用意します。リポジトリ直下で次のコマンドを実行すると、単体テスト後にクライアント、サーバー、リレーが `dist/` に生成されます。

```powershell
pwsh -File scripts/build-all.ps1
```

## ライセンス

BeFM 独自のコードには [GNU LGPL v3](LICENSE.md) または [GNU GPL v3](COPYING.md) のどちらかを選べます。ロゴとワードマークは対象外です。[第三者のソフトウェア](THIRD_PARTY_NOTICES.md) にはそれぞれのライセンスが適用されます。

[v0.1.0 の配布物には当時の利用条件が適用されます。](https://github.com/liNoyn/BeFM/blob/v0.1.0/LICENSE)
