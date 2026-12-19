# Beous Convert（開発中）

BREC1（Bedrock 2225）の録画を Java 26.3（777、データ版5023）の Flashback 形式に直接変換する実験用CLIです。Rust標準ライブラリだけでビルドできます。実行時にJava、Python、ViaProxy、ViaBedrock、ネットワーク接続は使いません。

## 使い方

配布版は展開したフォルダーで `.\beous-convert.exe recording.brec replay.zip` を実行します。ソースからビルドする場合はこのフォルダーで次のコマンドを使用します。

```powershell
cargo build --locked --release --offline
.\target\release\beous-convert.exe inspect recording.brec
.\target\release\beous-convert.exe convert recording.brec replay.zip
```

出力先には新しいファイル名を指定してください。既存ファイルは上書きしません。録画の途中切れ、GAP、ENDの欠落は変換エラーになります。録画にはプレイヤー名、UUID、行動履歴が含まれることがあります。出力を共有する際は注意してください。

出力先が `.zip` で終わらない場合はフォルダーとして扱い、録画の題名をファイル名にします（同名があれば ` (2)` を付けます）。プロキシ経由でサーバーを移った録画は、出力先にフォルダーを指定してください。`<録画名>/1-hub.zip`、`<録画名>/2-s1.zip` のように、接続ごとのリプレイを作ります。

## サーバーの変換依頼を処理する

Beous またはプロキシの録画先を第1引数、ZIPの出力フォルダーを第2引数に指定します。下の例では現在のフォルダー内の records と replays を使います。実際の設定に合わせて変更してください。

```powershell
.\beous-convert.exe watch .\records .\replays
```

録画を停止してゲーム内で `/beous convert` （プロキシでは `/replay convert`）を実行してください。頼まれた録画だけを変換し、自動では変換しません。常駐中は2秒ごとに新しい依頼を確認し、上と同じ名前のつけ方で出力します。変わっていない録画をもう一度頼むと、作り直さずに同じリプレイを答えます。作り直すには、出力先のファイルを消してから頼んでください。`/beous list` で処理状況を確認できます。処理が終わってから Ctrl+C で終了してください。起動時点の依頼だけを処理して終了する場合は `watch` を `requests` に変更します。

録画フォルダーの中の .brec が対象です。`chunks/<カメラ名>/` の録画は、出力先でも同じ場所に置きます。信頼できるローカルフォルダーを使用してください。処理結果は `.convert/results/<依頼ID>.json`、稼働状況は `.convert/status.json` に書き込み、処理済みの依頼ファイルを削除します。録画ごとの結果は出力先の `autoconvert-state.json` に残ります。形式は kurumin-server/BrecConverter の autoconvert.py と同じで、BOTや管理画面からそのまま読めます。失敗時は端末のエラーを確認し、原因を解消して再依頼してください。録画自体は削除しません。

## 実装と制限

- BREC1をレコード単位で読み、LevelChunkとSubChunkのブロック層からJava用のセクションを生成します。inspectは実際に参照されたセルを集計し、convertの未知パレット数は未使用の要素も含みます。
- UpdateBlock、UpdateSubChunkBlocks、次元変更、プレイヤー、モブ、乗り物、絵画、額縁の出現・移動・消滅、追従時のPlayerAuthInputの位置を扱います。移動入力はクライアントの予測です。
- 表にないブロック（カスタムブロックなど）は初期地形で空気として扱い、その更新はスキップします。水没の初期状態と第2層の更新は一部対応しています。LevelChunk、SubChunk、BlockEntityDataからベッドの色、チェストの左右、頭蓋骨の回転、シュルカーボックスの向き、植木鉢の中身、旗の色を一部復元します。看板の文字、旗の模様、永続パレット、クライアントキャッシュが必要な地形には未対応です。欠けた地形は空気として表示されることがあり、リクエストしたセクションが未受信の場合は警告を出します。
- バイオームは4×4×4セルの多数決で変換し、不明な場合は次元別の既定値を使います。天光とブロック光をチャンク単位で推定するため、形状やチャンク境界で差が出ます。
- 装備とドロップアイテムは種類と個数を扱います。エンチャントや耐久値、スキン、全持ち物、チャット、リソースパックは未対応です。腕振り、しゃがみ、ダメージ、ブロックのひび割れ、チェストのふた、天気、効果音などを変換します。パーティクルは爆発など一部だけです。playsoundコマンドの音、モブの子供や羊の色などの固有情報は再現しません。
- 再生時刻は50ms単位です。追従録画ではスポーン通知と最初の地形を待ちます。開始後に配置する固定カメラでは fixed_ready までを初期状態に反映し、fixed_paused から fixed_resumed までの時間を除きます。録画内の昼夜の時刻も SyncWorldClocks から変換します。原則1時間または未圧縮の時系列データ256MiBごとに次のパケットで区切り、地形・エンティティなどのシーク用スナップショットを入れます。環境変数 `BEOUS_SEEK_SECONDS` で間隔を秒単位の正整数で指定できます。
- 地形キャッシュは既定で1024チャンクです。`BEOUS_CACHE_CHUNKS` で変更できます。古い地形やスナップショットは一時ファイルを使うので、長時間の変換には十分な空き容量が必要です。
- 固定ハフマン符号のDEFLATEで圧縮します。ZIP64はファイルの位置と件数に対応しますが、各区間はスナップショット込みで未圧縮2GiB未満に制限されます。広い範囲を移動する録画ではスナップショットと再生時のメモリ使用量が増えます。
- 実録画14本・27区間で [Flashback 0.43.6 の ReplayReader](https://github.com/Moulberry/Flashback/tree/bf046b763ddf466bdc1b6d9c6cc7ba06e527f3e2) によるアクションの読み取りと、Java版26.3のパケットデコードを別々に確認しました。原本を残してください。
- 0.2.5 は Java版26.3 と Flashback 0.50.0 のゲーム内でも再生し、ツタ、ドア、雷雨、額縁、ボート、熱帯魚、シュルカーボックスのふた、効果音を確かめました。絵画は実録画ではなく、作成したパケットで確かめています。

## 開発時の検証

```powershell
cargo test --locked --offline
cargo clippy --all-targets -- -D warnings
cargo fmt --check
```

任意でJDK 25とJava版26.3の公式サーバー配布物を使用し、ゲームのデコーダーで出力を読み直せます。以下は作業用の空フォルダーで実行します。サーバーを起動する必要はありません。

```powershell
jar xf server.jar META-INF/libraries META-INF/versions
$cp = (Get-ChildItem META-INF -Recurse -Filter *.jar).FullName -join ';'
java -cp $cp <コンバーターのパス>/tools/CheckPackets.java replay.zip
```

### kurumin-server 版と比較する

開発用の `tools/compare.py` は [kurumin-server/BrecConverter](https://github.com/kurumin-server/BrecConverter/tree/86aa16076f8b83cac15a58fdefae8dff074978dc) のPython読み取りツールを使います。両方で同じ .brec を同じファイル名のZIPに変換してから、次のように実行してください。比較用のリポジトリは別途用意してください。通常の変換には不要です。

```powershell
python -X utf8 tools/compare.py <BrecConverterのパス> <Beous出力フォルダー> <比較元のZIP> [比較元のZIP ...]
```

結果は1ファイルにつき1行のJSONです。各チャンク座標の最後のブロック状態、最後に残るエンティティの種類別の数（active）、各tick末のカメラ座標の距離（小数第4位に丸め）、再生tick数を比較します。後続のシーク用スナップショットは重複を避けるため除外します。照明、音声、カメラの角度、全エンティティの軌跡、ゲーム内描画の一致は判定しません。

### シュルカーボックス、チェスト、レッドストーンの回帰テスト

```powershell
python -X utf8 tools/check_connections.py .\target\release\beous-convert.exe blockStates.json <BrecConverterのパス>
```

テスト用のBREC1を一時フォルダーに生成し、変換後のZIPを比較用リーダーで読みます。シュルカー17種類の6方向、通常・トラップ・銅のチェストの4方向、チャンク境界、単独チェスト、片側の破壊と酸化、水中のシュルカー、全1,296通りのレッドストーン状態、通電・消灯、シーク後の状態を検査します。

シュルカーの向きとチェストの結合は更新時にも維持します。設置に先行して届いた向き・結合情報は2 tickまで保持します。インベントリの中身は含めません。

0.2.3で変わった点:

- 銅のチェスト（8種類）も単独・左右の半分を正しく区別します。片側だけ酸化やワックスが進んでいる間も結合を保ちます。
- 録画中に水中へ設置されたシュルカーの向きを失いません。
- 看板、旗、頭蓋骨、飾り壺、エンダーチェスト、ベルなど、Javaがブロックエンティティとして描くブロックの種別と位置をすべてチャンクに出力します。看板の文字や旗の模様などの中身は含めません。
- どの方向にも接続のないレッドストーンは、周りのブロックからJavaの規則で接続を計算します。BDSは最後に置かれたワイヤーをこの状態で送ることがあるためです。接続のあるワイヤーは録画の状態のまま使用します。

0.2.4で変わった点:

- Bedrock 2225の全23,960ブロック状態に変換先があります。以前は6,365状態（ポプラの木材、羊毛とコンクリートのハーフブロック、吊り看板、育ち途中のビートルート・ウツボカズラ・トーチフラワー、竹やトリップワイヤーの一部など）が空気になっていました。Javaにない教育版のブロックは近い見た目のブロックで代用します。
- 額縁と輝く額縁をエンティティとして出力し、中のアイテムと回転も再現します。地図の絵は出ません。
- 絵画、ボートとイカダ（全種類）、熱帯魚、投げたトライデント、釣りの浮き、経験値の瓶、ウィンドチャージ、エヴォーカーの牙などを出力します。釣りの浮きは、投げたプレイヤーが録画にいる場合だけ表示します。
- 落下中の砂や砂利に正しいブロックを使います。ボート、トロッコ、落下ブロック、TNT、ドロップアイテムの高さのずれと、ボートの向きを補正します。
- アイテム名の違いを補い、ベッドと旗は色を区別します。雪ブロック、丸石の階段、ネザーレンガは別のアイテムになりません。
- 銅のゴーレム像のポーズ、音符ブロックの既定値、まだらの森のバイオームに対応しました。

0.2.5で変わった点:

- 効果音を22種類から約470種類に増やしました。ドア、ボタン、柵のゲートなどは素材ごとの音、音符ブロックは楽器と高さ、モブはそれぞれの声を使います。Javaにない音は出ません。
- 雨と雷雨、掘っている間のひび割れ、チェスト・エンダーチェスト・シュルカーボックスのふたの開閉、ダメージの赤い点滅と音、死亡の動き、爆発の煙を再現します。
- ドアは上下の状態をそろえます。以前は開けても上半分が閉じたままになることや、上下で向きが違うことがありました。
- コンブ、洞窟のツタ、しだれツタ、ねじれツタは、途中の部分と先端を描き分けます。
- 雪の下の草ブロック、ポドゾル、菌糸の側面が白くなります。

0.3.0で変わった点:

- プロキシ経由でサーバーを移った録画を、接続ごとのリプレイに分けます。切り替え中に遅れて届いたパケットも元の接続に入れます。一部の接続だけ失敗した場合は、できたものを残します。ゲームが始まる前に切れた接続は含めません。
- 依頼で `chunks/<カメラ名>/` の録画も変換できます。
- 依頼で作るリプレイの名前を、録画名と依頼IDから録画の題名に変えました。書き終わるまでは隠しファイルの名前を使います。
- 録画が最後まで保存されていない時は、失敗と区別して `incomplete` と答えます。

## 対応表の出典と再生成

- [PrismarineJS/minecraft-data](https://github.com/PrismarineJS/minecraft-data/tree/0472b895985a7be903a86dfd8ce814c1edb8d8d2) のBedrock 1.26.60用 blockStates.json と1.26.30用 blocksB2J.json を使用しました。後者は1.26.60の dataPaths.json が参照する版です。ライセンス表示は [NOTICE](NOTICE) にあります。
- [Beousの既存Java版ブロック状態表](https://github.com/liNoyn/Beous/blob/d4fe9782586bde0b9fabae1bbe4c536a89ce352c/converter/tools/data/java_blockstates_26_3.tsv.gz) と照合し、名前や状態の差を補正して対応表を作ります。入力3ファイルのSHA-256をスクリプトで検査します。
- Python 3.11以降で `python tools/mappings.py blockStates.json blocksB2J.json java_blockstates_26_3.tsv.gz` を実行すると data/blocks.bin、data/fluid.bin、data/variants.txt、data/redstone.bin、data/frames.txt、data/item_names.txt が再生成されます。上の表に足りない状態やアイテム名の規則は tools/repairs.py にあります。
- エンティティとアイテムのIDは26.3のレジストリから取得します。上記のクラスパスで `java -cp $cp tools/DumpEntities.java data/entities.txt data/items.txt` を実行してください。
- 同じクラスパスで `java -cp $cp tools/DumpSounds.java data` を実行するとブロックごとの光源・遮光データ、効果音とサウンドID表、開閉するブロックの表 data/moving.txt を更新できます。Bedrockの効果音との対応 data/sound_events.txt は `python tools/sound_events.py` で作ります。
- 同じクラスパスで `java -cp $cp tools/DumpBlockEntities.java data` を実行すると、ブロックエンティティの種別の表 data/block_entities.bin を更新できます。

- バイオームIDは [BedrockData の biome_id_map.json](https://github.com/pmmp/BedrockData/blob/bdb44a48fb6beffb6e9f6864f06d2232eb62b6a3/biome_id_map.json) と、上記のクラスパスで `java -cp $cp tools/CheckPackets.java --biomes` が出力するJava版レジストリを照合しています。絵画の一覧 data/paintings.txt は同じツールの `--paintings data/paintings.txt` で出力します。
