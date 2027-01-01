# プロジェクト用語集 (Glossary)

本書は rurifs のドキュメントとコードで使う**用語の綴りと意味を一意に固定する**。

## 本書の役割

用語集は辞書ではない。規格書を読めば分かることを写すのが目的ではなく、
**同じものが複数の呼び方をされる状態を防ぐ**ことが目的である。

### 収録基準

| 収録する | 理由 |
|---------|------|
| 複数の設計文書に登場し、取り違えると実害がある語 | 文書間で意味がずれると設計が食い違う |
| **本プロジェクトが独自に定義した語** | 定義がここにしかない |
| 規格用語のうち、本プロジェクトの実装が扱う語 | 規格の語から対応する実装を引けるようにする。意味は規格書の要約にとどめ、定義は規格書に求める |
| 略語 | 初見の読者が読み進められなくする |

| 収録しない | 理由 |
|-----------|------|
| プログラミング一般の用語（ポインタ、テンプレート） | 本プロジェクトで特別な意味を持たない |
| 規格用語の定義（規格書の記述を写したもの） | 規格書を典拠にすべき。ここに写すと版ずれで嘘になる。規格用語は要約と対応する実装だけを書く |
| 1 箇所にしか出てこない語 | その場で説明すればよい |

### 他文書との境界

| 文書 | 境界 |
|------|------|
| [functional-design.md](functional-design.md) | **クラスの責務**は同書。本書は「その語が何を指すか」まで |
| [architecture.md](architecture.md) | **決定とその理由**は同書。本書は決定の結果できた語の定義 |
| [development-guidelines.md](development-guidelines.md) | **識別子の命名規則**は同書。本書は用語をどう識別子へ写すか |

規格そのものの定義は規格書に求める。本書の説明が規格と食い違った場合、**規格が正しい**。

---

## 表記ルール

### 規格用語は訳さず英語で書く

規格（ECMA-167・UDF 2.60・MMC など、ディスクとドライブの規格）に記載された用語は、**訳さず英語で書く**。
構造を名指しする固有名詞（`File Set Descriptor`）は規格書と同じ綴りで、
種別を指す一般名詞（descriptor・partition・partition mapping）は小文字で書く。

```
✅ Anchor Volume Descriptor Pointer を読み、Metadata Partition の partition mapping を得る
✅ descriptor の解析に失敗したら ParseFailureLog へ積む
❌ アンカーボリューム記述子ポインタ を読み、メタデータ区画 の写像を得る
❌ Anchor Volume Descriptor Pointer を読み、Metadata Partition の Partition Map を得る
   （partition mapping は写す処理、Partition Map は表であり、別物）
```

**訳語を作らない。** 訳語は書く人ごとに揺れ（「区画」「パーティション」「領域」）、
ドキュメントもコードも検索できなくなる。規格書と同じ語で書けば、
規格書・ドキュメント・コード・ログの 4 つを同じ語で串刺しに検索できる。
訳語を読んだ人が元の語を思い浮かべられず、意味が通らなくなることも避ける。

**例外として、規格の内容を説明しない文脈に限り**、次の表の訳語を使ってよい
（量や単位を述べる、rurifs の処理を説明するなど）。規格の構造や手順を説明する文脈では英語で書く。

| 訳語 | 原語 | 使ってよい文脈の例 |
|------|------|---------|
| 論理ブロック / 物理ブロック | logical / physical block | 「論理ブロック数」「論理ブロック単位で読む」。規格の欄名は英語（`Logical Block Number`） |
| 論理ボリューム | logical volume | 一般名詞として「論理ボリュームを 1 つ持つディスク」 |
| 未記録領域 / 記録済み範囲 | unrecorded / recorded | rurifs の `RecordedRangeMap` が扱う範囲を述べるとき |

判断に迷ったら**英語を選ぶ**。英語で書いて意味が通らないことはないが、
訳語を使うと同じものに 2 つ目の名前を与えてしまう。

規格ではない語（POSIX の「ファイル記述子」など）はこの規則の対象外である。

### 用語から識別子への写し方

| 用語 | 識別子 | 規則 |
|------|--------|------|
| Metadata Partition | `MetadataPartition` | 空白を詰めて `PascalCase` |
| Descriptor Tag | `DescriptorTag` | 同上 |
| Allocation Descriptor | `AllocationDescriptorReader` | 責務を表す接尾辞を足してよい |
| Logical Block Address | `Lba` | **3 文字までの略語は略語のまま**。全て大文字にはしない |

略語を型名に使うのは、規格が略語のほうを主に使っている場合に限る
（LBA、ICB、AVDP）。それ以外は展開して書く。

### 略語の初出

各ドキュメント内の初出で `Metadata Partition` のように英語を書き、
以降は略語を使ってよい。**本書の略語一覧に載っていない略語を作らない。**

---

## 光ディスク・メディアの用語

| 用語 | 意味 | 本プロジェクトでの扱い |
|------|------|---------------------|
| **BD-R** | 一度だけ記録できる Blu-ray Disc | MVP の主対象。未記録領域が存在しうる |
| **BD-RE** | 書き換え可能な Blu-ray Disc | MVP の対象。全面が記録済みとして扱えることが多い |
| **BD-ROM** | 読み出し専用の Blu-ray Disc | MVP の対象。UDF Bridge 形式がありうる |
| **BDXL** | 3 層 (TL) / 4 層 (QL) の大容量 Blu-ray | QL 相当（4 GiB を超えるバイトオフセット）をイメージ生成器で再現する。**LBA は 32 bit に収まる**（128 GB で約 6,250 万） |
| **セクタ** | 光ディスクの物理的な最小読み出し単位。Blu-ray では 2048 バイト | LBA が指す単位 |
| **ECC ブロック** | ドライブが誤り訂正を行う単位。Blu-ray では 32 セクタ = 64 KiB | `kLogicalBlocksPerEccBlock`。記録済み範囲の境界と転送単位はこの倍数に揃える (F-19 / A-11) |
| **クラスタ** | BD-R / BD-RE の記録の単位。32 論理ブロックで、ECC ブロックと同じ大きさ | 論理フォーマットの配置と`RESERVE TRACK`の位置の単位 |
| **未記録領域** | まだ何も書かれていない領域。読み出したときの応答は媒体とドライブで異なる（Blank Check・5/21/00・ゼロ） | ファイルの内容の読み出しではエラー (`EIO`) にし、メタデータの一括読み込みではゼロ埋めして続ける (F-02 / F-13 / F-19) |
| **記録済み範囲** | ドライブが「書かれている」と報告する LBA の範囲 | `RecordedRangeMap` が保持し、未記録領域への読み出しを未然に防ぐ。切り取るのは SRM-POW の BD-R だけで、トラックごとに持つ。それ以外の媒体は全域を記録済みとする (F-19) |
| **セッション / トラック** | 記録の単位。追記により複数持ちうる。最後のセッション以外と、State of Last Session が Complete の最後のセッションを**クローズドセッション**、それ以外（記録の途中）を**オープンセッション**と呼ぶ | `READ DISC INFORMATION` / `READ TRACK INFORMATION` で範囲を得る。SRM-POW の BD-R では `RecordedRangeMap::sessions()` がセッションごとの開始位置・終わり・クローズしたかを持つ (F-02) |
| **LRA** | Last Recorded Address。トラック内で最後に記録された LBA | `RecordedRangeMap` が ECC ブロック境界へ切り上げて、そのトラックの記録済み範囲の終わりとする。有効かどうかは LRA_V ビットが示す |
| **NWA** | Next Writable Address。次に書き込める LBA | LRA が無効なときの代替。有効かどうかは NWA_V ビットが示す。どちらも無効ならトラック全域を記録済みとして扱う (F-19) |
| **Pseudo Overwrite** | BD-R で上書きを模倣する仕組み。UDF 2.60 が規定 | 上書きの結果を読むための特別な処理は持たない。POW 機能が current かどうかは、記録済み範囲を切り取るか（SRM-POW か）の判定と、rurifs が記録できるか（SRM+POW か）の判定と、`rurifs-format` の拒否に使う |
| **SRM-POW / SRM+POW** | BD-R の Sequential Recording Mode で、Pseudo Overwrite 機能が current でないもの / current のもの | SRM-POW だけが未記録領域を読むと Blank Check などを返しうる。`MediaInfo::sequential_without_pow` が SRM-POW を表し (F-19)、`has_pseudo_overwrite` が SRM+POW を表す。POW 機能の問い合わせに失敗した BD-R SRM は SRM+POW とみなさない |
| **RRM** | Random Recording Mode。BD-R の記録モードの 1 つで、決まった順番によらず記録できる | 対応しない。検出したときは、RRM 固有の処理を持たずに読み出し、記録はしない |
| **物理フォーマット** | ドライブへ `FORMAT UNIT` を発行して、媒体を記録できる状態にすること。BD-R は Format Sub-type で記録モードを決める（00b が SRM+POW）。BD-RE は物理フォーマットするまで読み書きできない | `rurifs-format` の最初の段階。`DeviceSession::format_unit()` が発行し、完了までに数分から数十分かかる |
| **論理フォーマット** | 物理フォーマットした媒体へ `WRITE(12)` で UDF のボリューム構造とファイル構造を記録し、空のファイルシステムにすること | `rurifs-format` の 2 番目の段階（`LogicalFormatter`）。BD-R では未記録の位置を NWA の順に書くだけで、記録済みの位置への上書きは起きない |
| **再フォーマット** | BD-RE を `--force` で、物理フォーマットからやり直して論理フォーマットを行うこと。BD-R は対象にしない。物理フォーマットだけがされている BD-R に `--force` で論理フォーマットのみを行う処理は、再フォーマットと呼ばない | PRD F-24 の「再フォーマットは BD-RE のみを対象とする」の項。行う段階は媒体の状態で決まる（`functional-design-format.md`「判定と実行」） |

---

## UDF / ECMA-167 の用語

UDF は ECMA-167 を土台に OSTA が定めた実装規約である。
本プロジェクトが対象とするのは **UDF 2.50 / 2.60**。

| 用語 | 意味 | 対応する実装 |
|------|------|------------|
| **UDF** | Universal Disk Format。OSTA が定めるファイルシステム規約 | プロジェクト全体 |
| **ECMA-167** | UDF の土台となるボリューム / ファイル構造の規格 | descriptor の構造定義の典拠 |
| **Volume Recognition Sequence** | ボリュームの基準 S から 16 セクタ目に始まる、規格の存在を示す一連の descriptor。S はセッションの区切りを持たない媒体では 0、SRM-POW の BD-R では読むセッションの開始位置 | `VolumeProbe` が最初に読む |
| **AVDP** | Anchor Volume Descriptor Pointer。ボリューム構造の入口。セクタ S+256 / N-256 / N（S はボリュームの基準、N はボリュームの最終セクタ）のいずれかに置かれる。オープンセッションは N-256 / N に置かず、S+256 か S+512 に 1 つだけ置く | `VolumeProbe` が候補を順に試し、全滅ならそのボリュームを読まない (F-02) |
| **VDS** | Volume Descriptor Sequence。ボリュームを記述する descriptor の列 | `VolumeProbe` が走査する |
| **PVD** | Primary Volume Descriptor。ボリューム識別子とボリューム集合識別子を持つ | `rurifs-format` が書く。rurifs が論理フォーマットしたディスクかの判定に Implementation Identifier を使う (F-24) |
| **IUVD** | Implementation Use Volume Descriptor。実装依存の情報を載せる descriptor | Logical Volume Identifier の別経路。M1 では受理して記録するのみ |
| **LVD** | Logical Volume Descriptor。論理ボリュームと partition mapping の定義 | partition mapping の解釈の起点 |
| **LVID** | Logical Volume Integrity Descriptor。ボリュームの整合性状態（open / close）、ファイル数、UDF リビジョンを持つ | `LvidState`。LVD の Integrity Sequence Extent から読む |
| **USD** | Unallocated Space Descriptor。Unallocated Space の記述 | M1 では受理して記録するのみ |
| **Terminating Descriptor** | descriptor の並びの終わりを示す descriptor | VDS 走査の停止条件。**未記録ブロック（全ゼロ）でも停止する** |
| **Partition Descriptor** | 物理的な partition の位置と長さ | `PartitionMapper` |
| **Entity Identifier (regid)** | 実装や規約を識別する 32 バイトのフィールド。フラグ・識別子 23 バイト・接尾辞 8 バイトからなる | `EntityId`。表示は `identifier_string()`、**同定には生のバイト列を使う** |
| **Descriptor Tag** | すべての descriptor の先頭 16 バイト。種別・位置・チェックサム・CRC を持つ | `DescriptorTag`。位置の不一致と CRC 不一致は解析失敗 |
| **FSD** | File Set Descriptor。ルートディレクトリの ICB を指す | ディレクトリツリー構築の起点 |
| **ICB** | Information Control Block。ファイル / ディレクトリの実体情報を持つ構造の総称 | `IcbEntry`。**循環を検出して打ち切る** |
| **FE / EFE** | File Entry / Extended File Entry。ICB の中身。属性と Allocation Descriptor を持つ | UDF 2.50 以降は EFE が主 |
| **FID** | File Identifier Descriptor。ディレクトリ内の 1 エントリ。名前と、指す ICB の位置を持つ | `DirectoryTreeBuilder` が読み、名前は親の FID 側にある（`Node` は自分の名前を持たない） |
| **UniqueID** | File Entry / Extended File Entry が持つ 64 ビットの番号。ファイル・ディレクトリを作るたびに LVID の Next UniqueID から振られ、再利用されない（異常終了の後を除く。functional-design-algorithms.md）。ルートは 0。FID は下位 32 ビットを ICB の `long_ad` に持つ（UDF Unique ID） | inode 番号の元（`InodeAllocator`）。規則に合わない値は解析の失敗として記録する |
| **ハードリンク** | 同一の ICB を複数の FID が指す状態 | ファイルでは構築済みのノードを再利用し、同じ inode 番号を与える (F-02 / F-09)。UDF が禁じるディレクトリのハードリンクは、2 つ目以降の名前を解析失敗として除く |
| **Path Component** | シンボリックリンクのリンク先を表す構造。種別・圧縮 ID・名前からなる要素の列でパスを表す | `decode_pathname()` が `/` 区切りの文字列へ戻す。**Component Type 1（規格外のルート指定）は復元しない**。復元できなかったリンクは木に残すが `readlink()` は `kBrokenSymlink` を返す |
| **immediate allocation / embedded data** | immediate allocation はファイル本体を ICB の中に直接置く割付けの形式（ICB Flags の下位 3 bit が 3）。embedded data はそうして置かれたデータ（どちらも UDF の語） | Allocation Descriptor が無いため `AllocationDescriptorReader::resolve()` を呼ばない。全体が記録済みの 1 エクステントとして扱う |
| **Named Stream / Stream Directory** | ファイルに付随する副次的なデータ列と、それを束ねるディレクトリ | **解釈しない**。Stream Directory ICB を持つノードは `has_named_streams` を `true` にし、表示していない情報があることだけを伝える (F-02) |
| **Extended Attribute (EA)** | ファイル / ディレクトリに付随する追加情報。ECMA-167 が種別ごとの形式を定める | `RawExtendedAttribute`。**値は解釈せず**、マッピング規則に合うものだけを xattr として公開する (F-15) |
| **Extended Attributes Space** | Extended Attribute が置かれる 2 つの領域。File Entry に embedded された Extended Attributes 欄と、Extended Attribute ICB が指す領域 | `ExtendedAttributeSpaces` が生バイト列のまま両方を保持する。**片方を他方の続きとして扱わない**（それぞれが独自の EAHD を持つため） |
| **EAHD** | Extended Attribute Header Descriptor。Extended Attributes Space の先頭に置かれ、Implementation Use / Application Use 属性の開始位置を示す | Tag Identifier 262 の有無で存在を判定し、あれば読み飛ばす。位置の目次としては信用せず、属性を先頭から順に辿る |
| **Implementation Use EA / Application Use EA** | 識別子 (Entity Identifier) を持つ Extended Attribute。Attribute Type 2048 / 65536 | 識別子でマッピング先の xattr 名を決める。未知の識別子は公開しない |
| **Device Specification EA** | ブロック / キャラクタデバイスの Major / Minor 番号を持つ Extended Attribute (Attribute Type 12) | `InodeAttr::rdev` の出どころ。xattr としては公開しない (F-02) |
| **xattr** | Linux の extended attribute（`getxattr(2)` などで扱う）。`user.` / `security.` / `trusted.` などの名前空間を持つ | `XattrEntry`。UDF の Extended Attribute から**写した結果**であり、1 対 1 に対応するとは限らない (F-15) |
| **AD** | Allocation Descriptor。ファイル本体の位置と長さの記述。short_ad / long_ad / ext_ad の 3 形式 | `AllocationDescriptorReader` |
| **AED** | Allocation Extent Descriptor。AD が 1 ブロックに収まらないとき次を指す | **連鎖の長さに上限を設ける**（無限連鎖の防止） |
| **Metadata Partition** | メタデータを専用の partition にまとめる UDF 2.50 の仕組み | `MetadataPartition`。MVP の主要な対象 |
| **Metadata File** | Metadata Partition の実体を保持するファイル | 論理ブロックから物理ブロックへのマッピングに使う |
| **Metadata Mirror File** | Metadata File の複製 | 本体が壊れていた場合のフォールバック |
| **Sparing Table** | Sparable Partition で欠陥パケットを Spare Area へマッピングする表。Sparable Partition Map から参照される | **非サポート** (A-24)。BD は規格上記録しない。Sparable Partition Map を検出したらマウントを失敗させる |
| **VAT** | Virtual Allocation Table。sequential recording のメディアで追記のたびに更新される間接表 | **非サポート** (A-7)。Virtual Partition Map を検出したらマウントを失敗させる |
| **UDF Bridge** | ISO 9660 と UDF を同一ディスクに併記する形式 | UDF 側だけを解釈する |
| **dstring** | UDF の固定長文字列。末尾のバイトが有効長を表す | 長さフィールドを信用せず、領域長と照合する |
| **OSTA Compressed Unicode** | UDF の文字列符号化。先頭の圧縮 ID が符号化の種類を示す | `OstaCompressedUnicode`。削除済みファイル識別子を示す圧縮 ID は空文字列、復号方式を持たない圧縮 ID は `kUnsupportedFormat` |
| **CRC-CCITT** | Descriptor Tag が使う 16 bit CRC | `crc_ccitt` |

---

## SCSI / ドライブ制御の用語

| 用語 | 意味 | 本プロジェクトでの扱い |
|------|------|---------------------|
| **MMC-6** | 光ディスクドライブのコマンド規格（ドラフト） | コマンド仕様の典拠。**ドライブごとの差異を前提にする** |
| **`ioctl(SG_IO)`** | Linux から SCSI コマンドを直接発行するインターフェース | `ScsiOpticalDevice` の唯一の発行手段 |
| **CDB** | Command Descriptor Block。SCSI コマンドのバイト列 | `DeviceSession` が組み立てる |
| **READ(10)** | データ読み出しコマンド (`28h`)。LBA 32 bit、転送長 16 bit、論理ブロック単位 | 唯一のデータ読み出し経路。発行のたびに `commands_issued` を加算する。`READ(12)` (`A8h`) を使わない理由は architecture の A-10 |
| **WRITE(12)** | データ書き込みコマンド (`AAh`)。LBA 32 bit、転送長 32 bit、論理ブロック単位 | `DeviceSession::write12()`。1 コマンドの転送量は `max_transfer_blocks()` までとする (A-11)。ファイルデータは、ドライブが対応していて `-o verify_data` でなければ、BD-RE は Streaming を 1 にして（`write12_streaming()`）、BD-R は VNR を 1 にして（`write12_vnr()`）書き、ドライブの書き込み後ベリファイを省く（F-36） |
| **VNR / SVNR** | VNR は Verify Not Required。BD-R の書き込み後ベリファイを省くよう `WRITE(12)` で指定するビット。SVNR は Supports Verify Not Required。ドライブが VNR に対応することを示す BD Write Feature のビット | `write12_vnr()` が VNR を立てる。`identify_write_features()` が SVNR を `WriteFeatures::can_vnr` に読む (F-36) |
| **SYNCHRONIZE CACHE** | ドライブの内蔵バッファに溜まったデータをメディアへ記録させるコマンド (`35h`) | `DeviceSession::synchronize_cache()`。`WRITE(12)` の完了をメディアへの記録の完了とみなさず、`synchronize_cache()` の成功で確定とする。コマンドが完了しても、前に書いたものが失われたと分かっていれば失敗を返す (F-25) |
| **RESERVE TRACK** | トラックを指定の LBA で 2 つに分けるコマンド (`53h`) | `DeviceSession::reserve_track()`。BD-R の論理フォーマットと、`TrackSpace` がトラックを分割するときに発行する |
| **実効転送単位** | 1 コマンドで転送できる量の上限。CDB の転送長ではなく**カーネルのブロック層が決める** | `Statistics::transfer_bytes`。上限超過の要求は分割されず失敗する（errno は環境により異なり、値で分岐しない）ため、発行前に分割する (A-11)。実測例は 128 論理ブロック = 256 KiB |
| **GET CONFIGURATION** | ドライブとメディアの機能を問い合わせるコマンド (`46h`) | `identify_media` が Current Profile を得るために発行する (F-05)。`-o ro` でないマウントでは、`identify_write_features()` が BD Write Feature の Current と SVNR、Real Time Streaming Feature の Current も問い合わせる (F-36) |
| **Current Profile** | GET CONFIGURATION が返す、現在装填されているメディアの種別コード（BD-ROM `0040h` / BD-R `0041h` / BD-RE `0043h` 等） | `MediaType` へマッピングする。CD・DVD・HD DVD・Removable disk・MO を示す Profile は対応外の媒体として、ボリュームを読まずにマウントを失敗させる。それ以外の Blu-ray でない値は `kUnknown` とし、マウントは止めない |
| **READ DISC INFORMATION** | ディスク全体の状態を問い合わせるコマンド (`51h`) | `DiscStatus`（空 / 追記可能 / Finalized）と、最後のセッションがクローズしたか（State of Last Session）の取得元。Finalized の BD-R には記録しない (F-22)。フォーマットした BD-RE は、記録できるディスクでも Finalized になる |
| **READ TRACK INFORMATION** | トラックの位置と記録状況を問い合わせるコマンド (`52h`) | NWA / LRA とセッション番号の取得元。`RecordedRangeMap::refresh()` が発行する。Free Space Table の値が FFFFFFFFh の partition の空き（Free Blocks）の取得元でもあり、`count_free_blocks()` が発行する。BD-R の書き込みでは、`TrackSpace` が全トラックの NWA と Free Blocks を得るために発行する。`rurifs-dump` の `summary` は、セッションの一覧を持たない媒体で読んだセッションを示すためにトラック 1 を問い合わせる |
| **層数 (Layer Count)** | 記録層の数。BD は 1 層 / 2 層、BDXL は 3 層 (TL) / 4 層 (QL) | **rurifs は取得しない**。容量は READ CAPACITY から取り、読み出しの位置も LBA だけで決めるため、層数に依存しない (F-05) |
| **Sense Data** | コマンド失敗時にドライブが返す詳細。SK / ASC / ASCQ の 3 段 | `SenseData`。`Error` に添えて上位へ運ぶ |
| **Deferred Error** | 前のコマンドのエラーを、後のコマンドへの応答で報告するもの（応答コード 71h）。`WRITE(12)`に`GOOD`を返した後の記録の失敗などで返る。返したコマンドは処理されていない | `SenseData::is_deferred`。`DeviceSession`が返したコマンドを出し直し、書いたものが失われたことを次の`synchronize_cache()`の失敗として返す（`CachedWrites`） |
| **Blank Check** | 未記録領域を読んだときのセンス (`SK/ASC/ASCQ = 08/00/00`) | **エラーではなく状態**として扱う。マッピングの判断を 1 箇所に閉じ込める |
| **Unit Attention** | メディア交換などドライブ側の状態変化を通知するセンス (`SK=06h`) | 再試行するが、`UnitAttentionBudget` で回数を制限する。イジェクト抑止の後の 28h（メディアが変わった可能性）は再試行せず、マウントを無効にする（マウントの途中ならマウントを失敗させる）(F-10) |
| **GESN** | `GET EVENT STATUS NOTIFICATION` (`4Ah`)。メディアの状態変化を問い合わせる | **rurifs は発行しない。** メディアの交換は、発行したコマンドのセンス（UNIT ATTENTION など）で検出する。カーネルが発行する問い合わせは、rurifs が書き込みかつ `O_EXCL` で開いている間は止まる (F-10) |
| **PREVENT ALLOW MEDIUM REMOVAL** | メディアの取り出しを禁じる・許すコマンド (`1Eh`) | イジェクト抑止に使う。レディ待ちの成功の後に Prevent、アンマウントで Allow を送る。SG_IO で送るため、デバイスノードを書き込みで開く (F-10) |
| **TEST UNIT READY** | ドライブが Ready かを問い合わせるコマンド (`00h`) | レディ待ちだけが発行する。定常状態では発行しない (F-10) |
| **START STOP UNIT** | ドライブのスピンアップ / イジェクト制御 (`1Bh`) | 起動時のスピンアップ（Start=1、LoEj=0）、`-o load_medium` のときのトレイクローズ（Start=1、LoEj=1）、アンマウント時の自動イジェクト（LoEj=1、Start=0。F-18）に使う |
| **レディ待ち** | マウントの冒頭で `TEST UNIT READY` を繰り返し、必要なら `START STOP UNIT` でスピンアップさせるかトレイを閉じて、ドライブが Ready になるまで待つこと (F-17) | `ReadyWaiter`。全体のタイムアウトは `-o ready_timeout`（既定 90 秒） |
| **`O_EXCL`** | デバイスノードの排他オープン | 他プロセスの `mount(2)` と排他オープンを防ぐ。**効果があるのはブロックデバイスノードだけ**で、sg 文字デバイスでは `mount(2)` を防げない (A-12)。**権限を持つプロセスの `SG_IO` は防げない**（特権は不要。README に明記する） |
| **ブロックデバイスノード / sg 文字デバイス** | 同一の光学ドライブを指す 2 つのデバイスノード（例: `/dev/sr0` と `/dev/sg6`） | **ブロックデバイスノードのみを使う** (A-12)。sg 文字デバイスは受け付けず、`S_ISBLK` で検査して拒否する |

---

## FUSE の用語

| 用語 | 意味 | 本プロジェクトでの扱い |
|------|------|---------------------|
| **FUSE** | Filesystem in Userspace。ユーザ空間でファイルシステムを実装する仕組み | 実装の土台 |
| **Low Level API** | libfuse の低水準 API。inode 番号で操作し、応答を明示的に返す | こちらを使う（High Level API は使わない） |
| **inode 番号 (`ino`)** | カーネルがファイルを識別する番号 | `InodeAllocator` が File Entry の UniqueID から決める。再マウントしても、File Entry を別の位置へ書き直しても変わらない (F-09) |
| **lookup count** | カーネルが保持する参照数。`forget` で減る | rurifs は数えない |
| **`forget`** | カーネルが参照を手放したことの通知 | `fuse_reply_none()` を呼ぶだけで、ノードは解放しない。**カーネルは応答を待たない** |
| **`readdirplus`** | ディレクトリの読み出しと同時に各エントリの属性も返すハンドラ | 属性は `getattr` / `lookup` と同じく `AttrPolicy::apply()` を通す (F-21) |
| **`SEEK_HOLE` / `SEEK_DATA`** | `lseek(2)` が疎ファイルの穴とデータの境界を探す指定 | `FileSystem::lseek()`。dirty のデータはデータとして、未記録 (type 1) と未割り付け (type 2) は双方を穴として報告する (F-02) |
| **`default_permissions`** | 属性に基づく権限判定をカーネルに任せるマウントオプション | 常に有効。`access` ハンドラは実装しない |
| **`fusermount3`** | マウント / アンマウントを行う補助コマンド | `rurifs-umount` が起こす。`fusermount3 -u` はディスクへの記録を待たない。E2E テストのアンマウントにも使う（SIGTERM で止める経路を確かめるテストを除く） |
| **foreground (`-f`)** | デーモン化せず前面で動作させる起動オプション | sanitizer の出力を取り逃さないため、テストでは必須 |

---

## 本プロジェクトが定義した用語

規格にも一般的な文献にもない、**本書が唯一の定義元**となる語。

### 要求処理経路

**定義**: マウント後、カーネルから来た 1 回のシステムコールを処理して返すまでの経路。

```
FuseAdapter → FileSystem → Snapshot / BlockCache → DeviceSession → OpticalDevice
```

**性質**: マウント中に繰り返し実行され、複数スレッドが同時に走る (F-20)。

**なぜ定義するか**: 要求処理経路の規則（FUSE レイヤーが UDF レイヤー以下を直接扱わない、など）を
無条件に適用すると起動処理が書けなくなるため、規則が適用される範囲をこの語で限定している。

**関連**: [ライフサイクル経路](#ライフサイクル経路) / [構成の起点](#構成の起点-composition-root)

### ライフサイクル経路

**定義**: マウントの起動・停止という状態遷移の経路。
`MountLifecycle::startup()` / `watch_medium()` / `shutdown()` が該当する。

**性質**: マウントごとに一度だけ実行される。**順序そのものが要件**である
（排他確保 → レディ待ち → イジェクト抑止 → プローブ。F-10 / F-17 / F-18）。

**要求処理経路との違い**: ライフサイクル経路には要求処理経路の規則を適用しない。
部品を組み立てる者は、組み立てる部品すべてを知っていなければならない。
順序を各レイヤーへ分散させると、順序そのものを検証できなくなる。

### 構成の起点 (composition root)

**定義**: ライフサイクル経路を担い、複数レイヤーの部品を組み立てる場所。

**本プロジェクトには 3 つしかない**。

| クラス | 属するレイヤー | 組み立てる対象 |
|--------|--------------|--------------|
| `MountLifecycle` | FUSE | マウント全体 |
| `DumpCli` | dump | `rurifs-dump` の解析経路 |
| `FormatCli` | format | `rurifs-format` のフォーマットの経路 |

**これ以外のクラスが、ライフサイクル経路を理由に要求処理経路の規則を外れることは認めない。**

### メタデータ全展開

**定義**: マウント時に UDF のメタデータを読み切り、RAM 上に木を構築すること (F-08)。

**なぜそうするか**: 光ディスクはシークが遅い。要求処理経路でメタデータを読むと
`readdir` / `getattr` のレイテンシ要件（1ms）を満たせない。

**関連**: [チャンク](#チャンク) / [隙間吸収](#隙間吸収) / `MetadataPrefetcher`

### チャンク

**定義**: メタデータ全展開で連続した 1 領域として計画する読み出し単位。1 MiB。

**1 回の `READ(10)` にまとめる単位ではない**。1 コマンドの転送量はカーネルが制限するため、
チャンクは発行時に実効転送単位（SCSI の用語表を参照）へ再分割される (A-11)。
チャンクは**計画の単位**、実効転送単位は**発行の単位**である。

**関連**: [隙間吸収](#隙間吸収)。隙間を吸収するかどうかの閾値はチャンクサイズ。
KPI の分母は実効転送単位 `transfer_bytes` であり、`chunk_bytes` ではない

### 隙間吸収

**定義**: 隣接するエクステント間の隙間がチャンクサイズ未満のとき、
**不要な領域ごと連結して 1 回で読む**こと (F-19)。

**なぜそうするか**: 光ディスクではシーク 1 回のコストが、
数 MiB を余分に読むコストを上回る。

**効果の測り方**: `bytes_used` / `bytes_read` の比。
1 に近いほど無駄が少なく、小さいほど隙間を多く吸収している。

### 隙間

**定義**: Metadata Partition の、使っている（1 ブロックでも使用中の）ECC ブロックの中の、空いているブロック。
隙間の割合は、隙間の合計 ÷（使っている ECC ブロックの数 × 32）である。

**別のもの**: [隙間吸収](#隙間吸収)のエクステントの間や、File Identifier Descriptor の後ろなど、ほかの文脈で「隙間」と書く箇所がある。それらはここでの隙間ではない。

**関連**: `FreeSpaceMap::has_many_gaps()` / [functional-design-udf-tree.md](functional-design/functional-design-udf-tree.md)「MetadataCommitter」の「使っている ECC ブロックの空いたブロックに入れる」

### 読み出し結果の 3 値

**定義**: ブロックレイヤーの読み出しが返す 3 つの状態（読めた / 未記録だった / 失敗した）。
`RetryingBlockReader::read()` は `Result<BlockReadOutcome>` を返し、読めたことと未記録だったことを
`BlockReadOutcome`（`is_unrecorded()` で区別する）で、失敗を `Result` のエラーで表す。

**なぜ 2 値にしないか**: 未記録は失敗ではない。Blank Check を失敗として扱うと、
メタデータの先読みでのゼロ埋めと、リトライすべき読み込み失敗とを
呼び出し側が区別できなくなる (F-13 / F-19)。リトライを消費するのは失敗だけである。

**関連**: [チャンク](#チャンク) / `RetryingBlockReader` / `RecordedRangeMap`

### スナップショット

**定義**: ある時点のメタデータツリーを指す不変のハンドル。

**性質**: 要求処理経路のハンドラは、リクエストの間だけスナップショットを保持する
（`opendir` / `releasedir` は例外で、意図的にスコープを跨がせる）。
ツリーが不変であるため、複数スレッドがロックなしで同時に読める。

### エラー注入

**定義**: 仮想ディスクイメージに対し、指定した LBA で I/O エラー・Blank Check・
Unit Attention・タイムアウトを人工的に発生させる機構 (F-06)。

**なぜ必要か**: 構造カバレッジ 100% が必達要件であり、
**エラー分岐は実機では再現できない**。この機構がなければ RC / BC を達成できない。

### 仮想ディスクイメージ / イメージ生成器

**定義**: 実ドライブなしでテストするための、UDF を含むファイル。
およびそれを生成するテスト資産。

**生成できる必要がある組み合わせ**: UDF 2.50 / 2.60、Metadata Partition あり / なし、
BD-R（未記録領域あり）/ BD-RE / BD-ROM、ブランク、BDXL QL 相当。

**制約**: 生成器は `src/` に依存してはならない。
製品コードの descriptor 構築を流用すると、同じ誤りを持つ生成器と解析器が互いに通してしまう。

**開くもの**: 仮想ディスクイメージを開くのはテスト用のプログラムだけで、ほかのプログラムは仮想ディスクバックエンドを含まない（PRD F-06。architecture.md A-25）。

### 利用者向けのプログラム / テスト用のプログラム

**定義**: 利用者向けのプログラムは、利用者が普段使い、システムにインストールするもの（`rurifs`・`rurifs-format`・`rurifs-umount`）。
`rurifs-dump` は開発者向けで、インストールしない。
テスト用のプログラムは、光ディスクを扱う `rurifs`・`rurifs-dump`・`rurifs-format` のそれぞれと同じ `main` に仮想ディスクの開き方（`make_device_opener()` のテスト用の定義）を
組み合わせた実行バイナリ（`rurifs_test_mount`・`rurifs_test_dump`・`rurifs_test_format`）。

**なぜ区別するか**: 仮想ディスクイメージを開けるのは、テスト用のプログラムだけにするためである（PRD F-06）。
テスト用のプログラムとほかのプログラムの違いは、光ディスク I/O のバックエンドを作る部分だけである。

### 接続口

**定義**: `rurifs` がマウントごとに開く UNIX ソケット（`UnmountEndpoint`）。`rurifs-umount` がつなぎ、アンマウントの後の記録の結果を受け取る (F-37)。
名前は、マウントごとに違う取り付け元の名前（`new_mount_source()`）から作り、ファイルは残さない。

### 状態のファイル

**定義**: 仮想ディスクイメージの隣に置く、媒体の状態（BD-R か BD-RE か、トラックごとの NWA・LRA など）を書いたテキストのファイル（`<イメージ>.media`）。

**なぜ必要か**: イメージファイルのバイト列だけでは、BD-R の追記の位置や未記録の範囲を次に開いたときに戻せない。
イメージファイルをディスクのバイト列のまま保つため、状態は別のファイルに置く。

### ParseFailure / ParseFailureLog

**定義**: 解析中に見つけた不整合の記録と、その集積。

**なぜ必要か**: 壊れたディスクでも読める範囲は読む方針のため、
「読めなかった箇所」を捨てずに残し、`rurifs-dump` で提示する必要がある。

### 表示用ツリー

**定義**: `rurifs-dump` が出力するために作る、`TreeNode` を根とする値の木。
`build_tree_view()` が `MetadataTree` から写して作る。

**なぜ用語として置くか**: ファイルシステムレイヤーの `MetadataTree` / `Node` と
別物であることを、文書中で区別する必要があるため。`Reporter` は表示用ツリーだけを見る。
`MetadataTree` を直接見せると、出力のテストがツリーの構築経路
（デバイスレイヤー・UDF レイヤー）を通らないと書けなくなる。

**識別子への写し方**: 木そのものは `TreeNode`、根と併せて数え上げた結果を持つ値は
`TreeView`（[functional-design-dump.md](functional-design/functional-design-dump.md)）。

### プレディケート関数

**定義**: 対象を検査して `bool` だけを返す関数。副作用を持たず、
`is_` で始まる名前を付ける。

**なぜ用語として置くか**: 「述語」と訳すと、文脈によっては文法用語の述語
（主語に対する述語）と読めてしまい、本書・設計文書の記述が曖昧になる。
本プロジェクトでは訳語を使わず、**プレディケート関数**と書く。

**代表例**: `SenseData` を検査する関数（`is_blank_check()` など）。
これらは `SenseData` のメンバではなく `device/sense_data.hpp` の非メンバ関数である。
`SenseData` 自身は `Error` に載って全レイヤーを流れる値であり、
SCSI Sense Key の解釈は `device/` の知識だからである
（メンバにすると `common/` が SCSI を知ることになり、一方向依存が崩れる）。

**識別子への写し方**: `bool is_<検査対象の性質>()`。
`has_` を使うのは所有・保持を問う場合に限る。

### dirty 層 / dirty

**定義**: `write(2)` などで書いた内容を、ディスクへ書き出すまで RAM に持つ層（`DirtyLayer`）。
そこにあって、まだ書き出していないデータを dirty と呼ぶ。

**性質**: 読み出しは dirty 層とディスクの内容を合成して返す (F-26)。

### 遅延フラッシュ / 書き出し

**定義**: dirty 層の内容を、契機が来たときに書き出しのスレッド（`Flusher`）がディスクへ書くこと (F-25)。
`close(2)`・`fsync(2)` は書き出しを待たない。

**識別**: descriptor や JSON をバイト列にすることも「書き出し」と書くが、これとは別のものである。

**関連**: [契機](#契機) / [ラウンド](#ラウンド)

### 使える空き

**定義**: 新しいデータを受け付けられる量。実際の空きから、受け付けてまだ記録していない分と、記録に残しておく分を引いたもの（`SpaceAccount`）。消した場所は、記録し終えるまで含めない。
`statvfs(2)` の空きもこの値である。

### 契機

**定義**: 書き出しを始める理由（`FlushTrigger`）。時間（`flush_interval`）、溜まった量（`dirty_limit`）、空き（消した場所を早く空ける）、アンマウントがある。
どのファイルのどの範囲を書くかは、契機ごとに決まる。

### ラウンド

**定義**: 1 つの契機で行う 1 回の書き出し。データを書くコマンド列と、メタデータを記録するコマンド列からなる。
統計 `flush_rounds` は成功したラウンドの数。`flush_rounds_started` は始めたラウンドの数で、書くものが無かったラウンドと失敗したラウンドも数える。

### 端数

**定義**: 書き出しで、ファイルの末尾の、64 KiB（ECC ブロック）の倍数に満たない部分。

**別のもの**: 書き出しのほかの文脈で、ある単位に満たない余りを「端数」と書く箇所がある。それらはここでの端数ではない。

### ホスト側ジャーナル / ジャーナル

**定義**: RAM にあってディスクにまだ記録していない変更を、操作の単位でホストのファイルに書き写したもの (F-30)。変更のログとディスクのログの 2 本からなる。
異常終了の後の再マウントで RAM に戻す。

**関連**: [識別鍵](#識別鍵) / [レコード（ジャーナルの）](#レコードジャーナルの) / [functional-design-journal.md](functional-design/functional-design-journal.md)

### 識別鍵

**定義**: ジャーナルがどのディスクのものかを見分けるために、ディスクの Metadata File と Mirror の File Entry に記録する乱数 16 バイト。ジャーナルのディレクトリの名前になる。

### レコード（ジャーナルの）

**定義**: ジャーナルの `.seg` に追記する 1 件の単位（書き込まれたデータ・名前空間の変更・ディスクの状態など）。見出しに種類・長さ・通し番号・CRC を持つ。
ディスクへの「記録」（ラウンドが光ディスクに書くこと）とは別のものである。

### メタデータの上書きのレコード

**定義**: ディスクのログのレコードの 1 つ。使っているメタデータ（File Entry・Space Bitmap・LVID など）を同じ位置に上書きする前に、書いた後の ECC ブロックの中身を入れる。
`write(2)` で書かれたファイルのデータは入らない。それは変更のログの「書き込まれたデータ」のレコードに入る。

**関連**: [復旧した中身の表](#復旧した中身の表--復旧した中身) / [functional-design-journal.md](functional-design/functional-design-journal.md)「メタデータの上書きのレコード」

### 空きに戻す候補 / 候補

**定義**: BD-RE で、ディスクの Space Bitmap で使用中のブロックのうち、そのマウントで使用中にしたものと、指されなくなる予定のもの。指されているブロックが混じってもよい。「指す」は、File Entry や Allocation Descriptor などの構造がブロックの位置を持つことをいう。
記録の途中で異常終了した後のマウントで、指されていないものを空きに戻す。

**関連**: [functional-design-journal.md](functional-design/functional-design-journal.md)「空きに戻す候補」

### 復旧した中身の表 / 復旧した中身

**定義**: 異常終了のときにメタデータの上書きの途中だった ECC ブロックの、書こうとしていた中身を、ディスクに書くまでメモリに持つ表（`RecoveredBlocks`）。中身はジャーナルのメタデータの上書きのレコードから取る。

**性質**: 表にある位置は、ディスクの代わりに表から読む。

**関連**: [functional-design-journal.md](functional-design/functional-design-journal.md)「メタデータの上書きのレコード」

### ライトバックスロットリング

**定義**: dirty の総量が `dirty_limit` を超える間、`write(2)` の応答を保留し、総量が戻ったら受けた順に応答すること (F-25)。書き出しに失敗して総量を減らせないときは、`EIO` で応答する。
統計 `flush_throttles` はその回数。

**性質**: 読み出しは待たせない (F-26)。

---

## 品質・テストの用語

| 用語 | 意味 | 本プロジェクトでの水準 |
|------|------|---------------------|
| **構造カバレッジ** | RC / BC / MC/DC の 3 クライテリアと、functions ゲート・計装漏れ検知ゲートを合わせた **5 ゲート**の総称 | 5 つすべて **100%（計装漏れは 0 件）必達**。例外登録を認めない |
| **RC** | Region Coverage。llvm-cov が数えるリージョンの網羅率 | 100% |
| **BC** | Branch Coverage。各判定文が真偽の両方を取ったか | 100% |
| **MC/DC** | Modified Condition/Decision Coverage。複合判定文の各条件が単独で結果を変えられることの網羅 | 100%。**達成できない判定文は、他方から導出できる条件を落として書き換える**（不変条件は構築時に保証し、実行時には検査しない）。複合判定文そのものを禁じるわけではない |
| **functions ゲート** | 計装対象の関数がすべて 1 回以上実行されたか | 100%。未使用の関数を残さないことと同義 |
| **計装漏れ検知** | Clang が MC/DC 計装を諦めた論理式を検知するゲート。再コンパイルして `unsupported MC/DC` 警告を集め（5a）、`clang-query` で数えた `&&` / `\|\|` を計装数と照合する（5b） | 警告 **0 件**かつ個数が一致すること。計装が漏れるほどカバレッジの数字は良くなるため、100% の裏取りとして要る |
| **テスト追跡性ゲート** | テスト仕様書の行と `tests/` のテストの対応を検査するゲート。テストの直前行の ID コメント・仕様書に無い ID・テストが無い ID・ID の重複定義の 4 項目を見る | 違反 **0 件**。`./scripts/traceability.sh` で実行する（[repository-structure.md](repository-structure.md)「scripts/」） |
| **認知的複雑度** | 人が読む難しさの指標。入れ子に重く加算する | 関数あたり **15 以下**。`NOLINT` による抑制を認めない |
| **全域関数** | 定義域のすべての入力に対して戻り値が決まる関数。戻り値が決まらない入力がある関数（部分関数）は、その入力を避ける義務を呼び出し側に負わせる | 取り出し系の API は全域関数にする。`Result<T>` の `value_or_null()` / `error_if_failed()` は、値とエラーのどちらを保持していても戻り値が決まる（[architecture.md](architecture.md) A-22） |
| **事前条件** | 呼び出し側が守るべき約束。破れば実装の誤りである | **作らない**。約束を要する API は、全域関数・型・スコープのいずれかに置き換えて誤った呼び方を書けなくする（[architecture.md](architecture.md) A-22）。**ディスク由来のデータは事前条件の対象ではない**（壊れたディスクは想定内の入力であり `Result<T>` で返す） |
| ~~**死亡テスト**~~ | ~~`assert` 等による異常終了を検証するテスト~~ | **廃止**。事前条件の違反で異常終了する経路が `src/` と `include/` に無くなり、検証する対象が無い。誤った呼び方が書けないことは concept と `static_assert` で確かめる（[architecture.md](architecture.md) A-22） |
| **sanitizer** | 実行時に不正を検出する計装。ASan/UBSan（メモリ・未定義動作）と TSan（データ競合）の 2 構成を使う | 全テスト階層を両方の下で実行し、警告 0 件。構成を作る経路は `./scripts/sanitize.sh` だけで、プリセットは無い（[architecture.md](architecture.md) A-21） |
| **ASLR** | Address Space Layout Randomization。アドレス空間の配置を実行ごとに乱数で変える攻撃緩和機構 | ThreadSanitizer はシャドウメモリを固定アドレスに置くため、ASLR のエントロピーが大きいと起動に失敗する。実行前に無効化できるかを判定する（[architecture.md](architecture.md) A-20） |
| **seccomp** | secure computing mode。プロセスが発行できるシステムコールを絞る Linux の機構。Docker はコンテナに既定のプロファイルを適用する | 既定プロファイルへ `personality(ADDR_NO_RANDOMIZE)` の許可を 1 件だけ加えたものを devcontainer に適用する。`seccomp=unconfined` は使わない |
| **終了コード 2（sanitizer）** | 「データ競合が無かった」ではなく「データ競合を調べられなかった」 | `run_sanitizers.sh` が ASLR を無効化できない環境で返す。0 と同じに扱わない |
| **実機テスト** | 実ドライブと検証用ディスクを使うテスト階層 | ここにだけ実機依存を集約する |

---

## プロセスの用語

| 用語 | 意味 | 場所 |
|------|------|------|
| **要求定義書** | ユーザーの要求を定める文書。ユーザーが文面を承認したときだけ変える | `docs/prd/product-requirements.md` |
| **設計文書** | `docs/design/` に置く文書。要求をどう作るかと、その確かめ方（テスト仕様書）を定める。実装と食い違ったときは文書を正とする | `docs/design/` |
| **サブドキュメント** | 設計文書が `## サブドキュメント` 表で宣言した従属文書。親文書の一部として扱う | `docs/design/` |
| **課題管理表** | 決まっていないことを集める表。行を `I-n` で採番する。何も定義せず実装と照合する対象でもない。決定したら反映先へ書いて行を消す | `docs/plan/open-issues.md` |
| **ステアリングファイル** | 「今回何をするか」を定義する作業単位の文書（`requirements.md` / `design.md` / `tasklist.md`） | `.steering/[YYYYMMDD]-[タスク名]/` |
| **壁打ちメモ** | プロセスへの入力となる自由形式のメモ | `ideas/` |
| **`unversioned/`** | コミットしたくない任意のファイルを置く場所。外部資料（プロジェクト外で作られた規格書・参考実装）はその用途の一例。git 管理外 | `unversioned/`。**`docs/design/` からパスで参照してはならない** |

---

## 略語一覧

| 略語 | 正式名称 | 参照 |
|------|---------|------|
| ACL | Access Control List | PRD |
| AD | Allocation Descriptor | [UDF](#udf--ecma-167-の用語) |
| AED | Allocation Extent Descriptor | [UDF](#udf--ecma-167-の用語) |
| ASLR | Address Space Layout Randomization | [品質](#品質テストの用語) |
| ASC / ASCQ | Additional Sense Code / Qualifier | [SCSI](#scsi--ドライブ制御の用語) |
| AVDP | Anchor Volume Descriptor Pointer | [UDF](#udf--ecma-167-の用語) |
| BC | Branch Coverage | [品質](#品質テストの用語) |
| BDXL | Blu-ray Disc XL | [メディア](#光ディスクメディアの用語) |
| CDB | Command Descriptor Block | [SCSI](#scsi--ドライブ制御の用語) |
| EFE | Extended File Entry | [UDF](#udf--ecma-167-の用語) |
| FE | File Entry | [UDF](#udf--ecma-167-の用語) |
| FID | File Identifier Descriptor | [UDF](#udf--ecma-167-の用語) |
| FSD | File Set Descriptor | [UDF](#udf--ecma-167-の用語) |
| FUSE | Filesystem in Userspace | [FUSE](#fuse-の用語) |
| GESN | GET EVENT STATUS NOTIFICATION | [SCSI](#scsi--ドライブ制御の用語) |
| ICB | Information Control Block | [UDF](#udf--ecma-167-の用語) |
| IUVD | Implementation Use Volume Descriptor | [UDF](#udf--ecma-167-の用語) |
| KPI | Key Performance Indicator | PRD |
| LBA | Logical Block Address | [メディア](#光ディスクメディアの用語) |
| LVD | Logical Volume Descriptor | [UDF](#udf--ecma-167-の用語) |
| LVID | Logical Volume Integrity Descriptor | [UDF](#udf--ecma-167-の用語) |
| MC/DC | Modified Condition/Decision Coverage | [品質](#品質テストの用語) |
| MMC-6 | Multi-Media Commands - 6 | [SCSI](#scsi--ドライブ制御の用語) |
| OSTA | Optical Storage Technology Association | [UDF](#udf--ecma-167-の用語) |
| PD | Partition Descriptor | [UDF](#udf--ecma-167-の用語) |
| POW | Pseudo Overwrite | [メディア](#光ディスクメディアの用語) |
| PVD | Primary Volume Descriptor | [UDF](#udf--ecma-167-の用語) |
| RC | Region Coverage | [品質](#品質テストの用語) |
| RRM | Random Recording Mode | [メディア](#光ディスクメディアの用語) |
| SK | Sense Key | [SCSI](#scsi--ドライブ制御の用語) |
| SVNR | Supports Verify Not Required | [SCSI](#scsi--ドライブ制御の用語) |
| TD | Terminating Descriptor | [UDF](#udf--ecma-167-の用語) |
| UDF | Universal Disk Format | [UDF](#udf--ecma-167-の用語) |
| USD | Unallocated Space Descriptor | [UDF](#udf--ecma-167-の用語) |
| VAT | Virtual Allocation Table | [UDF](#udf--ecma-167-の用語) |
| VDS | Volume Descriptor Sequence | [UDF](#udf--ecma-167-の用語) |
| VNR | Verify Not Required | [SCSI](#scsi--ドライブ制御の用語) |
| VRS | Volume Recognition Sequence | [UDF](#udf--ecma-167-の用語) |

> **五十音順の索引は設けない。** 上表と各節の表が索引を兼ねる。
> 同じ内容を 2 箇所に持つと、片方だけ更新されて嘘になる。
