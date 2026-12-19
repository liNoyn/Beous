<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/wordmark-dark.png">
    <img src="assets/wordmark-light.png" width="280" alt="Beous for LeviLamina">
  </picture>
</p>

<p align="left">
  <a href="README.md">English</a> &nbsp;·&nbsp; <a href="README.ja.md">日本語</a>
</p>

**版本 0.2.0** · **作者: Noyn** · **Windows x64** · **Bedrock Dedicated Server 1.26.60**

在 Bedrock Dedicated Server（BDS）内部录制回放的 [LeviLamina](https://github.com/LiteLDev/LeviLamina) 服务端模组。

Beous 在服务器中放置看不见的**虚拟摄像机**。摄像机通过一条不经过网络的连接，像真实客户端一样登录，BDS 会把它能看到的一切发送给它，Beous 原样录制这些流量。不需要代理，也不需要客户端模组，真实玩家看不到摄像机。可以连续多天录制一大片区域（建筑延时摄影、活动），也可以跟随录制某一名玩家。

名称来自 Bedrock + Eous。Eous 是《绝区零》中代替绳匠进入空洞的邦布。

> [!IMPORTANT]
> Beous 使用 [BREC1 格式](#录像文件)录制。独立工具 [Beous Convert 预览版](beous-convert/README.md) 可将已完成的基岩版 2225 录像转换为 Java 版 26.3 的 Flashback 回放。运行 `beous-convert input.brec replay.zip` 转换单个文件，或运行 `beous-convert watch records replays` 处理 `/beous convert` 请求。请保留原始录像。

## 目录

1. [系统要求](#系统要求)
2. [安装](#安装)
3. [入门](#入门)
4. [命令](#命令)
5. [配置](#配置)
6. [录像文件](#录像文件)
7. [工作原理](#工作原理)
8. [性能](#性能)
9. [故障排除](#故障排除)
10. [构建](#构建)
11. [致谢](#致谢)
12. [许可证](#许可证)

## 系统要求

| 项目 | 支持版本 |
|---|---|
| 服务器 | Bedrock Dedicated Server 1.26.60.x（协议 2225），Windows |
| LeviLamina | 26.60（服务端版） |
| 客户端 | 无需模组 |

摄像机的登录流程依照基岩版协议，因此 Minecraft 更新后可能需要更新 Beous。当 BDS 拒绝摄像机时，日志会给出提示。

## 安装

使用 [lip](https://lip.levimc.org)，在服务器目录中执行：

```powershell
lip install github.com/liNoyn/Beous
```

或手动安装：

1. 从 [Releases](../../releases) 下载 `Beous-x.y.z.zip`。
2. 解压得到 `Beous` 文件夹。
3. 将该文件夹原样放入服务器的 `mods` 文件夹。

```
mods/
└─ Beous/
   ├─ Beous.dll
   └─ manifest.json
```

## 入门

1. 启动一次服务器。会生成 `mods/Beous/config.json`，在 `server` 中填写本服务器的名称。
2. 在控制台或以 OP 身份开始录制区域：

```
/beous grid town -150 -250 350 250
/beous title town "车站重建"
```

3. 完成后停止：

```
/beous stop town
```

录像保存在 `mods/Beous/records/`。无需修改 `server.properties` 中的 `view-distance`：摄像机会自行取得所需的视距。

## 命令

供 OP 和控制台使用；开启 `everyoneCanUse` 后所有玩家均可使用。命令回复为英文，将 `language` 设为 `"ja"` 时为日文；日志为英文。

| 命令 | 作用 |
|---|---|
| `/beous grid <名称> <x1> <z1> <x2> <z2> [单元]` | 录制由两个方块坐标角点确定的区域，每个单元一台摄像机。区域被均分为边长不超过 `[单元]` 区块（2～48）的单元；省略时自动决定划分方式 |
| `/beous cam <名称> <x> <y> <z> [半径]` | 用一台摄像机录制边长 (2 × 半径 + 1) 区块的正方形（半径默认 8，最大 64，即 129×129 区块） |
| `/beous player <玩家>` | 从该玩家下次加入起跟随录制，退出时保存 |
| `/beous stop <名称\|玩家\|all>` | 停止并保存 |
| `/beous list` | 显示录像、摄像机和转换器状态 |
| `/beous title <名称> <标题>` | 设置标题，含空格时请加引号 |
| `/beous mark <名称> <文字>` | 标记当前时刻，写入录像以及录像旁的 `markers.jsonl`（时间、位置、文件、分段序号） |
| `/beous status` | 显示刻时间及其中 Beous 所占部分、等待写入的内存、可用空间、最近的问题与下次重试时间、计划录制 |
| `/beous storage` | 显示录像占用的空间，以及超出 `keepDays` 或 `maxRecordingsGiB` 的录像 |
| `/beous convert [名称]` | 请求转换器转换最新的分段 |

名称由字母、数字和 `_` 组成，最多 8 个字符。`grid` 和 `cam` 录制执行者所在的维度（控制台执行时为主世界）。

## 配置

`mods/Beous/config.json`：

```json
{"server": "s1", "dir": "records", "rotateMinutes": 0, "maxFileMiB": 0, "maxQueueMiB": 0, "maxTotalQueueMiB": 1024, "minFreeMiB": 2048, "maxCameras": 16}
```

| 键 | 含义 |
|---|---|
| `server` | 服务器名称，用于文件名 |
| `dir` | 录像保存位置，相对于模组文件夹 |
| `rotateMinutes` | 分段间隔（分钟，0 = 不分段） |
| `maxFileMiB` | 单个文件上限（0 = 无限制），达到上限的 90% 时分段。由于每段开头都包含全部地形，大区域会自动提高上限 |
| `maxQueueMiB` | 每个文件中等待写入的数据包可用内存（0 = 无限制）。写满后结束当前文件并开始下一段 |
| `maxTotalQueueMiB` | 所有录制合计可用于等待写入的数据包的内存（默认 1024，0 = 无限制）。按数据包本身计算，包括正在写入的，实际内存会略多。单个录制最多占用其中的 7/8，因此磁盘过慢的文件会在影响其他录制之前结束 |
| `minFreeMiB` | 可用磁盘空间低于该值时停止所有录制 |
| `maxCameras` | 所有录制合计的摄像机数量上限 |
| `everyoneCanUse` | 允许所有玩家使用 `/beous`（默认 false） |
| `language` | `/beous` 的回复语言：`"en"` 或 `"ja"`（默认 `"en"`）。日志始终为英文 |
| `recover` | 启动时为因崩溃而中断的录像生成可用的副本（默认 true） |
| `recordChat` | 录制摄像机或玩家看到的聊天、`/say`、`/tell` 与加入消息（默认 false） |
| `compress` | 用 Zstandard 将已结束的录像压缩为 `<录像>.brec.zst`（默认 false），见[录像文件](#录像文件) |
| `keepDays`、`maxRecordingsGiB` | 报告早于该天数的录像，以及超出该总量的最旧录像（0 = 关闭） |
| `autoDelete` | 删除所报告的录像（默认 false）。24 小时内的、正被打开的、没有结尾的，以及旁边有 `<录像>.brec.keep` 文件的录像不会删除 |
| `schedules` | 按时间自动开始和停止的录制，见下文 |
| `squareMargin` | 为使边缘区块生成完整而在摄像机范围外额外加载的区块数（默认 6；调小会导致边缘不被发送） |
| `radiusExtra` | 摄像机在范围边长一半之外额外请求的视距（默认 1） |
| `innerMargin` | `grid` 摄像机与相邻摄像机相接一侧的余量（默认同 `squareMargin`） |

### 计划录制

```json
"schedules": [
  {"name": "night", "kind": "cam", "position": [120, 80, -340], "radius": 12, "days": ["fri", "sat"], "start": "22:00", "stop": "02:00"},
  {"name": "town", "kind": "grid", "area": [-150, -250, 350, 250], "start": "18:00", "stop": "23:00", "stopWhenEmptyMinutes": 10}
]
```

时间为服务器的本地时间。`stop` 早于 `start` 表示次日结束。`days` 为开始录制的星期，省略则为每天。`dimension` 为 0、1（下界）或 2（末地）。设置 `stopWhenEmptyMinutes` 后，无玩家达到该时长即停止录制，有人加入时重新开始。手动停止的计划录制在当天不会再开始，直到服务器重启。

## 录像文件

- 文件名：`mods/Beous/records/<名称>-<服务器>-<时间>-p<序号>.brec`；跟随录制为 `<玩家>-<服务器>-<时间>.brec`。
- **BREC1** 按时间戳保存 BDS 发送的数据包（包头与包体原样）以及被录制玩家自身的输入。
- 默认情况下，`grid`、`cam` 录制从开始到停止为一个文件。可用 `rotateMinutes`、`maxFileMiB`、`maxQueueMiB` 分段或限制大小。每一段都是从游戏开始起的完整录像。
- 进行中的 `grid`、`cam` 录制在服务器重启或崩溃后会作为下一段继续。
- 磁盘跟得上时，记录至少每秒交给 Windows 一次。崩溃会丢失仍在等待写入的部分：通常不到一秒，磁盘落后时更多（数量见 `/beous status`），断电可能丢失更多。下次启动时，会把没有有效结尾的文件复制到最后一条完整记录为止，生成 `<文件名>-recovered.brec`；原文件不会改动。损坏记录之后的内容不会恢复。副本需要相应的可用磁盘空间，每个文件只处理一次。
- 记录时间最长 49.7 天。`grid`、`cam` 满 45 天会自动开始下一段，跟随录制满 46 天结束。
- 文件至少每秒写出一次，转换器可以边录边读。
- 启用 `compress` 后，已结束的录像会压缩为 `<录像>.brec.zst`，通常为原大小的十分之一到五分之一。压缩文件会先解压并与原文件比较，一致后才删除原文件。没有有效结尾的、正在使用的、等待 `/beous convert` 的，以及带有 `.brec.keep` 的录像不会处理。用 `zstd -d` 可还原 `.brec`。**Beous Convert 目前还不能读取 `.brec.zst`**，请先解压。
- `/beous convert` 会为监视 records 文件夹的转换器写入请求文件 `<records>/.convert/requests/<ms>-<hex>.json`。

### 录像包含的信息

录像包含服务器发送给摄像机或被跟随玩家的内容：视野内玩家的名称、UUID、皮肤、位置与装备、玩家列表；`recordChat` 为 true 时还包含聊天。跟随录制还包含该玩家的物品栏与操作输入。`markers.jsonl` 与日志中会留有使用命令者的名称。Beous 不会告知玩家正在录制；如有需要，请事先说明录制范围与保存期限。

## 工作原理

- **虚拟摄像机**按真实客户端的流程登录（签名登录、资源包、生成、区块请求、每 tick 输入）。它们处于旁观模式，对真实玩家不可见（没有模型、不在玩家列表中、没有加入消息），也不计入 `max-players`。只有 BDS 的 `list` 命令能看到它们。
- **方形窗口**：摄像机加载并接收恰好是矩形范围的区块，而不是 BDS 默认的圆形。真实玩家的视野不受影响。
- **grid**：区域被均分为若干单元，每个单元一台摄像机，去除重复后合并为一个文件。除第一台以外的摄像机被踢出时，会重新加入同一个文件。
- 距离所有摄像机都很远的**实体**，取自 BDS 的广播以及发送给附近真实玩家的数据。

## 性能

摄像机周围的区域会像有真实玩家一样运行：区块保持加载，`tick-distance` 内的生物和作物会更新。摄像机越多、范围越大，服务器负载越高。

在本地 BDS 上的实测：

| 场景 | 结果 |
|---|---|
| `cam`，51×51 区块 | 10 秒收齐全部区块，BDS 内存 +540 MB |
| `cam`，129×129 区块 | 约 80 秒收齐 16,641 个区块，BDS 内存 0.5 → 2.2 GB，最低 TPS 19.4 |
| `grid`，64×64 区块，4 台摄像机 | 20～26 秒收齐全部区块，最低 TPS 19.1 |

## 故障排除

| 现象 | 检查项 |
|---|---|
| 摄像机无法加入 | 日志会说明 BDS 拒绝的原因。更新 Minecraft 后请同时更新 Beous |
| 录像缺少区块 | 每段开始两分钟后日志会发出警告。请不要调小 `squareMargin` |
| `/beous list` 中出现 `too small` | BDS 给出的视距小于请求值。请使用更小的单元 |
| 显示 “NOT saved completely” | 写入磁盘失败，文件末尾可能已损坏。请检查磁盘及其可用空间。`grid`、`cam` 会在 10 秒后重新录制，若持续失败则逐渐延长间隔（最长 5 分钟）；跟随录制会停止，直到该玩家重新加入 |
| 显示 “cut short” | 达到上限（`maxQueueMiB`、`maxTotalQueueMiB`、`maxFileMiB`、46 天）或磁盘空间不足。文件到该处为止是完整的 |
| 显示 “still being written” | 录制已停止，但磁盘写入尚未完成。保存完成后日志会有提示 |
| 设置不生效 | 日志会列出 `config.json` 中无法使用的值以及实际使用的值 |
| 录制自行停止 | 可用磁盘空间低于 `minFreeMiB` |
| 其他问题 | `logs/latest.log` 中有 `Beous` 的记录，反馈问题时请附上 |

下界和末地的 `grid` 录制，以及持续数周的录制尚未测试。

## 构建

需要：[xmake](https://xmake.io/)、LLVM（`clang-cl`）、Visual Studio 2022 Build Tools（MSVC）

```powershell
xmake repo -u
xmake f -p windows -a x64 -m release --target_type=server -y
xmake -y
```

`Beous.dll` 和 `manifest.json` 输出到 `bin/Beous/`。另见 [CONTRIBUTING.md](CONTRIBUTING.md)。

无需服务器即可验证的部分用以下命令测试：

```powershell
xmake build beous-tests
xmake run beous-tests
```

## 致谢

- [LeviLamina](https://github.com/LiteLDev/LeviLamina)（LiteLDev）：模组加载器、钩子与 BDS 头文件。
- [nlohmann/json](https://github.com/nlohmann/json)（Niels Lohmann，MIT）：配置、会话与登录数据。
- [bedboo](https://github.com/LiteLDev/bedboo)（LiteLDev）：命名与仓库结构。

## 许可证

源代码采用 **LGPL-3.0-only** 许可（[LICENSE](LICENSE)、[COPYING](COPYING)）。

Minecraft 是 Mojang Synergies AB 的商标；Beous 与 Mojang 和 Microsoft 无关。

Beous.dll 包含 [Zstandard](https://github.com/facebook/zstd)（BSD 许可证，Copyright (c) Meta Platforms, Inc. and affiliates）。
