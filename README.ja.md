<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/wordmark-dark.png">
    <img src="assets/wordmark-light.png" width="280" alt="Beous for LeviLamina">
  </picture>
</p>

<p align="left">
  <a href="README.md">English</a> &nbsp;·&nbsp; <a href="README.zh-CN.md">简体中文</a>
</p>

**バージョン 0.2.0** · **作者: Noyn** · **Windows x64** · **Bedrock Dedicated Server 1.26.60**

Bedrock Dedicated Server（BDS）の中でリプレイを録画する、[LeviLamina](https://github.com/LiteLDev/LeviLamina) のサーバー MOD です。

Beous はサーバーに、見えない**仮想カメラ**を置きます。カメラはネットワークを通らない接続で、本物のクライアントと同じようにログインします。BDS はカメラに見えるものをすべて送るので、Beous はその通信をそのまま録画します。プロキシもクライアント MOD も要らず、本物のプレイヤーからカメラは見えません。広い範囲を何日も録る（建築のタイムラプス、イベント）ことも、1 人を追いかけて録ることもできます。

名前は Bedrock + Eous から。Eous は「ゼンレスゾーンゼロ」で、プロキシの代わりにホロウへ入るボンプです。

> [!IMPORTANT]
> Beous は**録画する** MOD です。録画は独自の [BREC1 形式](#録画ファイル)で書き出します。見られるリプレイにするには変換器が必要で、変換器はこのリポジトリに含まれていません。

## 目次

1. [動作環境](#動作環境)
2. [インストール](#インストール)
3. [はじめに](#はじめに)
4. [コマンド](#コマンド)
5. [設定](#設定)
6. [録画ファイル](#録画ファイル)
7. [仕組み](#仕組み)
8. [負荷](#負荷)
9. [困ったときは](#困ったときは)
10. [ビルド](#ビルド)
11. [謝辞](#謝辞)
12. [ライセンス](#ライセンス)

## 動作環境

| 項目 | 対応バージョン |
|---|---|
| サーバー | Bedrock Dedicated Server 1.26.60.x（プロトコル 2225）、Windows |
| LeviLamina | 26.60（サーバー版） |
| クライアント | MOD 不要 |

カメラのログインは Bedrock のプロトコルに合わせているため、Minecraft の更新で Beous の更新が必要になることがあります。BDS がカメラを拒否したときは、ログに出ます。

## インストール

[lip](https://lip.levimc.org) を使う場合は、サーバーのフォルダーで実行します。

```powershell
lip install github.com/liNoyn/Beous
```

手で入れる場合:

1. [Releases](../../releases) から `Beous-x.y.z.zip` をダウンロードします。
2. zip を展開すると `Beous` フォルダーができます。
3. そのフォルダーを、そのままサーバーの `mods` フォルダーに入れます。

```
mods/
└─ Beous/
   ├─ Beous.dll
   └─ manifest.json
```

## はじめに

1. サーバーを一度起動します。`mods/Beous/config.json` ができるので、`server` にこのサーバーの名前を入れます。
2. コンソールか OP で、範囲を指定して録画を始めます。

```
/beous grid town -150 -250 350 250
/beous title town "駅前の再開発"
```

3. 終わったら止めます。

```
/beous stop town
```

録画は `mods/Beous/records/` にできます。`server.properties` の `view-distance` は変えなくてかまいません。カメラは必要な描画距離を自分で確保します。

## コマンド

OP とコンソール用です。`everyoneCanUse` を有効にすると全員が使えます。コマンドの返事とログは英語です。

| コマンド | 内容 |
|---|---|
| `/beous grid <名前> <x1> <z1> <x2> <z2> [区画]` | ブロック座標の角 2 つで決めた範囲を、区画ごとに 1 台のカメラで録画します。範囲は `[区画]` チャンク（2〜48）以下の均等な区画に分けます。省略すると分け方を自動で決めます |
| `/beous cam <名前> <x> <y> <z> [半径]` | カメラ 1 台で (2 × 半径 + 1) チャンク四方を録画します（半径は既定 8、最大 64 = 129×129 チャンク） |
| `/beous player <プレイヤー>` | そのプレイヤーを次の参加から追いかけて録画し、退出時に保存します |
| `/beous stop <名前\|プレイヤー\|all>` | 停止して保存します |
| `/beous list` | 録画、カメラ、変換の状況を表示します |
| `/beous title <名前> <題名>` | 題名を付けます。空白を含むときは引用符で囲みます |
| `/beous convert [名前]` | 最新の区切りの変換を、変換器に依頼します |

名前は英数字と `_` で 8 文字までです。`grid` と `cam` は、実行した人のいるディメンションを録画します（コンソールからはオーバーワールド）。

## 設定

`mods/Beous/config.json`:

```json
{"server": "s1", "dir": "records", "rotateMinutes": 0, "maxFileMiB": 0, "maxQueueMiB": 0, "maxTotalQueueMiB": 1024, "minFreeMiB": 2048, "maxCameras": 16}
```

| キー | 意味 |
|---|---|
| `server` | サーバー名（ファイル名に使います） |
| `dir` | 録画の保存先（MOD のフォルダーからの相対） |
| `rotateMinutes` | ファイルを区切る間隔（分、0 = 区切らない） |
| `maxFileMiB` | 1 ファイルの上限（0 = なし）。上限の 9 割で区切ります。どの区切りも最初に地形を全部持つため、範囲が広いときは自動で上限が上がります |
| `maxQueueMiB` | 書き込み待ちのパケットに使うメモリの上限（1 ファイルごと、0 = なし）。あふれるとファイルを終えて、次の区切りに移ります |
| `maxTotalQueueMiB` | 同じ上限を、全録画の合計で決めます（既定 1024、0 = なし）。あふれると、書き込み待ちの多いファイルを終えます。`grid`・`cam` は次の区切りに移り、追従録画は止まります |
| `minFreeMiB` | 空き容量がこれを下回ると、すべての録画を止めます |
| `maxCameras` | 全録画で使えるカメラの台数の上限 |
| `everyoneCanUse` | 全員に `/beous` を許可します（既定 false） |
| `recover` | クラッシュで途切れた録画から、使える写しを起動時に作ります（既定 true） |
| `squareMargin` | 端のチャンクを完成させるために、カメラの四角の周りを余分に読むチャンク数（既定 6。減らすと端が送られません） |
| `radiusExtra` | カメラが、四角の一辺の半分より余分に要求する描画距離（既定 1） |
| `innerMargin` | `grid` のカメラで、隣のカメラに接する側の余白（既定は `squareMargin`） |

## 録画ファイル

- ファイル名: `mods/Beous/records/<名前>-<サーバー>-<時刻>-p<番号>.brec`。追いかけ録画は `<プレイヤー>-<サーバー>-<時刻>.brec`。
- **BREC1** には、BDS が送ったパケット（ヘッダーと本体をそのまま）と、録画対象プレイヤーの入力が、時刻付きで入ります。
- 既定では、`grid`・`cam` の録画は開始から停止まで 1 ファイルです。`rotateMinutes`、`maxFileMiB`、`maxQueueMiB` で区切りや上限を設定できます。どの区切りも、ゲーム開始から始まる完全な録画です。
- 実行中の `grid`・`cam` の録画は、サーバーの再起動やクラッシュの後、次の区切りとして再開します。
- クラッシュで失うのは、最後の約 1 秒です。次の起動時に、終わりのないファイルを使える所まで写し、`<ファイル名>-recovered.brec` を作ります。元のファイルは変えません。写しの分の空き容量が必要で、1 ファイルにつき 1 回だけ行います。
- 記録できる時刻は 49.7 日までです。`grid`・`cam` は 45 日で自動的に次の区切りへ移り、追従録画は 46 日で終わります。
- ファイルは 1 秒に 1 回以上書き出すので、録画中のファイルを変換器が追いかけて読めます。
- `/beous convert` は、records フォルダーを監視する変換器向けに、依頼ファイル `<records>/.convert/requests/<ms>-<hex>.json` を書きます。

## 仕組み

- **仮想カメラ**は、本物のクライアントと同じ手順（署名付きログイン、リソースパック、スポーン、チャンク要求、毎 tick の入力）でログインします。スペクテイターで、本物のプレイヤーには見えません（姿も、プレイヤー一覧も、参加メッセージも出ません）。`max-players` にも数えません。BDS の `list` コマンドにだけ出ます。
- **四角い窓**: カメラは BDS の円ではなく、ちょうど長方形の範囲のチャンクを読み込んで受け取ります。本物のプレイヤーの描画は変わりません。
- **grid**: 範囲を均等な区画に分け、区画ごとに 1 台置き、重複を除いて 1 ファイルにまとめます。1 台目以外のカメラが蹴られた場合は、同じファイルに戻ります。
- どのカメラからも遠い**エンティティ**は、BDS の配信や、近くの本物のプレイヤーへの送信から取り込みます。

## 負荷

カメラの周りは、本物のプレイヤーがいるときと同じように動きます。チャンクは読み込まれたままになり、`tick-distance` 内の Mob や作物は進みます。カメラの台数と四角が大きいほど、サーバーの負荷は増えます。

手元の BDS での測定:

| 条件 | 結果 |
|---|---|
| `cam` 51×51 チャンク | 10 秒で全チャンク、BDS のメモリ +540 MB |
| `cam` 129×129 チャンク | 約 80 秒で 16,641 チャンクすべて、BDS のメモリ 0.5 → 2.2 GB、TPS 最低 19.4 |
| `grid` 64×64 チャンク、4 台 | 20〜26 秒で全チャンク、TPS 最低 19.1 |

## 困ったときは

| 症状 | 確認すること |
|---|---|
| カメラが参加しない | BDS が拒否した理由がログに出ます。Minecraft を更新した後は Beous も更新してください |
| 録画にチャンクが足りない | 区切りの開始 2 分後にログで警告します。`squareMargin` を減らさないでください |
| `/beous list` に `too small` と出る | BDS が要求より小さい描画距離しか許していません。区画を小さくしてください |
| 「NOT saved completely」と出る | ディスクへの書き込みに失敗しました。ファイルの終わりが壊れている可能性があります。ドライブと空き容量を確認してください。`grid`・`cam` は 10 秒後に録り直し、失敗が続くと間隔を空けます（最大 5 分）。追従録画は、その人が入り直すまで止まります |
| 「cut short」と出る | 上限（`maxQueueMiB`、`maxTotalQueueMiB`、`maxFileMiB`、46 日）に達したか、空き容量が足りなくなりました。ファイルはそこまでの内容で完結しています |
| 「still being written」と出る | 録画は止まりましたが、ディスクへの書き込みが追いついていません。保存が終わるとログに出ます |
| 設定が効かない | 使えなかった `config.json` の値と、代わりに使った値がログに出ます |
| 録画が勝手に止まった | 空き容量が `minFreeMiB` を下回りました |
| そのほか | `logs/latest.log` に `Beous` の記録があります。不具合の報告に添付してください |

ネザーとエンドの `grid` は、まだ試していません。

## ビルド

必要なもの: [xmake](https://xmake.io/)、LLVM（`clang-cl`）、Visual Studio 2022 Build Tools（MSVC）

```powershell
xmake repo -u
xmake f -p windows -a x64 -m release --target_type=server -y
xmake -y
```

`Beous.dll` と `manifest.json` が `bin/Beous/` に出力されます。[CONTRIBUTING.md](CONTRIBUTING.md) も参照してください。

## 謝辞

- [LeviLamina](https://github.com/LiteLDev/LeviLamina)（LiteLDev）: MOD ローダー、フック、BDS のヘッダー。
- [nlohmann/json](https://github.com/nlohmann/json)（Niels Lohmann、MIT）: 設定、セッション、ログインのデータ。
- [bedboo](https://github.com/LiteLDev/bedboo)（LiteLDev）: 命名とリポジトリの構成。

## ライセンス

ソースコードは **LGPL-3.0-only** です（[LICENSE](LICENSE)、[COPYING](COPYING)）。

Minecraft は Mojang Synergies AB の商標です。Beous は Mojang・Microsoft とは関係ありません。
