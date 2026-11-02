# 機能設計書: アルゴリズム設計

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、
複数レイヤーにまたがるアルゴリズム（inode 番号算出・メタデータのチャンク計画・
読み出し要求の区間分割と合成・疎ファイルの位置検出・Descriptor Tag の検証・
シンボリックリンクの Pathname 復元・`user.DOSATTRIB` の合成）を定める。

親文書との境界は次のとおり:

- **本書に書く**: 複数レイヤーにまたがる、または単一クラスの責務説明だけでは
  表せないアルゴリズムの手順
- **親文書に残す**: 親文書「分割方針」が親文書に残すとしたもの。各レイヤーのクラス
  詳細は各レイヤーのサブドキュメントへ、データモデル定義は
  `functional-design-data-model.md`、エラーハンドリングは
  `functional-design-error-handling.md`にある

---

## アルゴリズム設計

### 1. inode 番号の算出 (F-09)

**目的**: ICB のディスク上の位置から、再マウントをまたいで安定した inode 番号を決定的に得る。

**制約**:
- FUSE はルートの inode 番号を `FUSE_ROOT_ID`(= 1)に固定する
- ハードリンク(同一 ICB を指す複数の FID)は同一の番号でなければならない (F-02)
- P1 の `create(2)` では ICB が未確定のため、暫定番号の余地が必要 (F-20 / F-32)

**計算ロジック**:

```
ino_raw = (partition_reference_number << 32) | logical_block_number
```

Partition Reference Number は 16 bit、Logical Block Number は 32 bit であり、48 bit に収まる。
上位 16 bit のうち最上位 1 bit は P1 の暫定番号域として予約する。

```cpp
Ino InodeAllocator::from_icb(const LogicalBlockAddress& addr) {
    if (addr.logical_block_number == root_addr_.logical_block_number &&
        addr.partition_reference_number == root_addr_.partition_reference_number) {
        return kRootIno;
    }

    const Ino raw = (static_cast<Ino>(addr.partition_reference_number) << 32)
                  |  static_cast<Ino>(addr.logical_block_number);

    // 0 (無効) と 1 (ルート) を避けるため 2 を加算する。
    // partition_reference_number は 16 bit、raw の上位 16 bit は常に 0 のため
    // kProvisionalBit (bit 63) と衝突せず、加算がオーバーフローしない
    return raw + 2;
}
```

**検証**:
- **`reserve_root()` を持たない**。ルート ICB の位置はコンストラクタ引数で受け取り、
  未設定の `InodeAllocator` が存在しない形にする。呼ぶ順序の約束が生まれないため、
  順序違反を実行時に検査する必要がない（[architecture.md](../architecture.md) A-22）
- ルート ICB 以外が `kRootIno` を返すことはない(`raw + 2 >= 2`)

**P1 での拡張**: `allocate_provisional()` は `kProvisionalBit | counter++` を返す。
フラッシュ時に ICB が確定した時点で確定番号へ差し替え、
`fuse_lowlevel_notify_inval_entry()` でカーネルへ通知する。

---

### 2. メタデータのチャンク計画 (F-19)

**目的**: ICB を辿るランダムアクセスを、LBA 昇順の少数のシーケンシャル読み出しへ置き換える。

**入力**: 読み出したいエクステント列(順不同、重複あり)、チャンクサイズ `C`(1 MiB)、
実効転送単位 `T`(デバイス上限、A-11)、記録済み範囲 `RecordedRangeMap`

`C` と `T` は役割が異なる。**`C` は計画の単位**であり、隙間をどこまで吸収するか
(ステップ2)を決める。**`T` は発行の単位**であり、1 コマンドで転送できる量の上限を表す。
`T` はカーネルとドライブが決める値で、`C` より小さいことが普通である
(例: `C` = 1 MiB に対し `T` = 256 KiB)。`T < C` でも吸収の判断を `T` に落とさないのは、
連続した LBA を複数コマンドに分けて読んでもシークは発生せず、
吸収の損得が変わらないためである。

**出力**: 実際に発行する `READ(10)` の列

#### ステップ1: 正規化

- 全エクステントを物理 LBA へ変換し(`PartitionMapper`)、LBA 昇順に整列する
- 重なり・隣接を統合する

#### ステップ2: 隙間の吸収

隣接するエクステント間の隙間が `C` 未満であれば、**不要領域ごと連結する** (F-19)。
ICB ごとの要求の計画（`plan()`）とキャッシュの範囲（`cache()`）の両方に使う。
吸収した隙間が未記録でも、ステップ3 で記録済みの部分ごとに分け、ステップ5 で
Blank Check の ECC ブロックだけをゼロにして後ろを読み続けるため、後ろの記録済みの区間は失われない。

```
if (next.start_lba - current.end_lba) * kLogicalBlockSize < C:
    連結する（シーク 1 回の削減が、余分な読み出しより安い）
else:
    別のチャンク群として切り離す
```

#### ステップ3: 記録済み範囲でのクリップ

記録済み範囲は `RecordedRangeMap::refresh()` が求める。BD-R の SRM-POW（`MediaInfo::sequential_without_pow`）
でだけ READ DISC INFORMATION と全トラックの READ TRACK INFORMATION を発行し、それ以外は全域を記録済みとする。

```
if media が BD-R の SRM-POW:
    for track in 1..最終トラック番号:
        if LRA_V == 1:
            recorded_end = LRA を ECC ブロック境界へ切り上げた位置
        elif NWA_V == 1:
            recorded_end = NWA          # 次に書く位置。この LBA は含まない
        else:
            recorded_end = 無し          # トラック全域を記録済みとする
        記録済みの部分 = [track.start, recorded_end)（無しなら [track.start, track.start + track.size)）
    どのトラックにも入らない領域は未記録
else:
    ボリューム全体を記録済みとする

チャンクを記録済みの部分との重なりごとに分ける（recorded_parts()）
重ならない部分は I/O を発行せず、ゼロ埋めとして扱う (F-19)
```

LRA_V が無効なとき NWA へ落ちるのは、NWA が「次に書く位置」であり、その手前までは
記録済みだからである。どちらの有効ビットも立たないときに終端を 0 とみなさないのは、
読める領域を読まないまま終わるためである。この場合はトラック全域を読み、未記録の検出を
Blank Check を受ける経路（ステップ5）へ委ねる。

#### ステップ4: チャンクへの分割と、転送単位への再分割

連結後の各領域を `C` バイト単位へ分割する。各チャンクの開始 LBA は ECC ブロック境界へ
切り下げ、長さは ECC ブロックの整数倍へ切り上げる(`C` は 64 KiB の整数倍に正規化済み)。

続いて、**各チャンクを `T` バイト以下の転送へ再分割する** (A-11)。
`T = min(C, max_transfer_blocks() × 2048)` を 64 KiB の整数倍へ切り下げた値とする。
切り下げ後に 64 KiB を下回るデバイスはマウント時に非対応として失敗させる
(ECC ブロック未満の転送単位では、ステップ5 の ECC ブロック単位の読み直しが成立しないため)。

再分割は**チャンクの内部だけで完結する**。チャンクを跨いで転送をまとめない。
まとめると、ステップ3 で切り詰めた記録済み範囲の境界を 1 本の転送が跨ぎうる。

#### ステップ5: 発行と Blank Check への対応

```cpp
Result<ChunkStore> MetadataPrefetcher::load(std::span<const Chunk> chunks) {
    // コマンド列は 1 つに保つ。チャンクごとにセッションを取ると、
    // その隙間に他の要求が割り込み、シークが増える (F-20)
    DeviceSession session = lock_.begin_session("metadata-prefetch");

    ChunkStore store;
    for (const Chunk& chunk : chunks) {
        // 未記録部分はここで確保したゼロがそのまま残る。ゼロを書く処理を別に持たない
        std::vector<std::byte> buffer(chunk.byte_length(), std::byte{0});
        const Result<void> read = read_chunk(session, chunk, buffer);
        const Error* failure = read.error_if_failed();
        if (failure != nullptr) {
            return *failure;
        }
        store.insert(chunk, std::move(buffer));
    }
    return store;
}

Result<void> MetadataPrefetcher::read_chunk(DeviceSession& session, const Chunk& chunk,
                                            std::span<std::byte> out) {
    const std::uint64_t unit = transfer_.blocks();
    for (std::uint64_t done = 0; done < chunk.block_count; done += unit) {
        const std::uint64_t count = std::min(unit, chunk.block_count - done);
        // 3 値の判定は RetryingBlockReader が済ませている。ここではセンスを見ない
        auto outcome = reader_.read(session, chunk.start_lba + done, count,
                                    out.subspan(done * kLogicalBlockSize, ...));
        const BlockReadOutcome* value = outcome.value_or_null();
        if (value == nullptr) {
            return *outcome.error_if_failed();
        }
        if (value->is_unrecorded()) {
            // F-19: 転送全体を捨てず、ECC ブロック単位で読み直して
            // Blank Check のブロックだけをゼロにし、次の転送へ進む。
            // Blank Check は F-13 のリトライ回数を消費しない
            const Result<void> reread = reread_by_ecc_block(session, /* この転送の範囲 */, ...);
            if (reread.error_if_failed() != nullptr) {
                return *reread.error_if_failed();
            }
        }
    }
    return {};
}
```

統計は `cache()` と `DeviceSession` が記録する。`commands_issued` は
`DeviceSession::read10()` が発行地点で加算するため、ECC ブロック単位の読み直しとリトライによる発行も
数に入る。`metadata_extent_bytes` は `cache()` がステップ1 の時点の合計を記録する
（隙間吸収後にすると、吸収するほど基準が緩む指標になる）。`plan()` は記録しない。
ICB 1 件分の計画のたびに分母を上書きすると、Metadata File の量を表さなくなるためである。

`reread_by_ecc_block` は、Blank Check を返した転送を ECC ブロック単位へ分割して**前方から全部**
読み直す。Blank Check を返した ECC ブロックだけをゼロ埋めとし、後ろの ECC ブロックも読む。
最初の Blank Check で後ろをすべてゼロとみなさないのは、記録の途中で失敗したディスクなどでは
記録済み範囲の中にも Blank Check を返すブロックがあり、その後ろに記録済みのデータがありうるためである。
読み直すのはその転送だけで、成功した前の転送は読み直さない。

**KPI との対応**: 判定式は次のとおり。

```
commands_issued ≤ ceil(metadata_extent_bytes ÷ transfer_bytes) × 2
```

| 項 | 定義 |
|----|------|
| 分子 `commands_issued` | メタデータ読み込み中に発行した `READ(10)` の**総本数**。F-13 のリトライと ステップ5 の ECC ブロック単位の読み直しによる発行を**含む** |
| 分母 `metadata_extent_bytes` | **ステップ1（正規化後・隙間吸収前）**のエクステント合計バイト数 |
| 分母 `transfer_bytes` | ステップ4 の `T`。`min(C, デバイス上限)` を 64 KiB の整数倍へ切り下げた実効値 |

**分母をチャンクサイズ `C` にしない** (A-11)。分子は実際に発行したコマンド本数であり、
`T < C` のデバイスでは 1 チャンクが複数本になる。`C` を分母に置くと実装の質と無関係に
`C ÷ T` 倍だけ超過し、指標が常に不合格を指して機能しなくなる。
`T` はデバイスから取得する値なので、環境が変われば基準となるコマンド本数も変わる。
**判定は絶対値ではなく、同一環境で測った実測値と理論値の比で行う。**

リトライと読み直しを分子に含めるのは、**劣化を指標に現れさせる**ためである。
除外すると、リトライ多発や記録済み範囲のクリップ漏れによる Blank Check 多発が
KPI に出なくなる。内訳は `retries` カウンタで別途確認できる。

分母を隙間吸収**後**の量にしないのは、吸収した不要領域まで分母に入り、
吸収するほど基準が緩む自己充足的な指標になるためである。Metadata File の全長を
用いないのは、未使用領域を含み実装の質と無関係に緩くなるためである。

この水準は、ステップ2 の隙間吸収により発行回数が理想値へ近づくこと、および
ステップ5 の読み直しが例外的にしか起きないことで満たす。
統計は `blurayfs-dump` の JSON 出力と `blurayfs` のデバッグログの両方へ出し、実測で確認する。

---

### 3. 読み出し要求の区間分割と合成 (F-20 / F-26)

**目的**: 1 回の `read(2)` を、取得元の異なる複数の区間の合成として組み立てる。
P0 では取得元が物理層とゼロ埋めのみだが、P1 で dirty 層が先頭に加わっても
`split()` の戻り値の構造だけが変わり、呼び出し側は変わらない。

```cpp
Result<std::vector<FileSystem::Segment>>
FileSystem::split(const Node& node, std::uint64_t offset, std::uint64_t size) const {
    std::vector<Segment> segments;

    const auto* embedded = std::get_if<EmbeddedData>(&node.content());
    const std::uint64_t limit = readable_length(node, embedded);

    // ファイル末尾でクリップする (F-26: 末尾を越える読み出しは 0 バイト)。
    // `offset + size` を先に計算すると、大きな size で桁があふれる
    if (offset >= limit) return segments;
    const std::uint64_t end = offset + std::min<std::uint64_t>(size, limit - offset);

    // Allocation Descriptor を解決できなかった範囲への要求は失敗とする (F-02)。
    // 前半が読める限り前半は返す (`read_file` の仕様)
    if (offset >= node.covered_length()) return Error{ErrorCode::kCorruptExtentList};

    // --- P1 ではここに dirty 層の区間抽出が入る (F-26) ---
    // dirty_layer_.collect(node.attr().ino, offset, end, segments);
    // 残った穴だけを以下の物理解決へ回す

    // embedded data (immediate allocation) は 1 区間で終わる。実体のバイト列をそのまま持たせる
    if (embedded != nullptr) {
        const std::span<const std::byte> whole{*embedded};
        segments.push_back({offset, end - offset, SegmentSource::kEmbedded, {}, 0,
                            whole.subspan(offset, end - offset)});
        return segments;
    }

    const auto* extents = std::get_if<std::vector<FileExtent>>(&node.content());
    // シンボリックリンクは read(2) の対象ではない
    if (extents == nullptr) return segments;

    std::uint64_t expected = offset;
    for (const FileExtent& ext : *extents) {
        const std::uint64_t begin = std::max(offset, ext.file_offset);
        const std::uint64_t stop  = std::min(end, ext.file_offset + ext.length);
        if (begin >= stop) continue;
        if (begin != expected) return Error{ErrorCode::kCorruptExtentList};
        expected = stop;

        // ゼロ埋めの判定は ExtentKind だけで決まる。
        // RecordedRangeMap を参照しない (F-02 の層の分離)
        const bool recorded = (ext.kind == ExtentKind::kRecorded);
        const std::uint64_t delta = begin - ext.file_offset;
        LogicalBlockAddress location = ext.location;
        location.logical_block_number +=
            static_cast<std::uint32_t>(delta / kLogicalBlockSize);
        segments.push_back({begin, stop - begin,
                            recorded ? SegmentSource::kPhysical : SegmentSource::kZeroFill,
                            location,
                            static_cast<std::uint32_t>(delta % kLogicalBlockSize), {}});
    }
    return segments;
}
```

**設計上の要点**:
- 区間は**ファイル内オフセット昇順・隙間なし**であることを実行時に検証する。
  隙間が生じるのはエクステント列が壊れている場合であり、その場合は `EIO` とする。
  検証対象がディスク由来のデータであるため、これは事前条件ではない
  （[architecture.md](../architecture.md) A-22）
- ECC ブロック境界をまたぐ区間は `read_block` の呼び出しが複数回に分かれるが、
  区間としては 1 つのままとする(取得元が同じであるため)
- **`split()` は `RecordedRangeMap` を参照しない**。ゼロ埋めするかどうかは
  `ExtentKind` だけで決まる。「Allocation Descriptor が種別 0 と宣言している以上、
  読めなければそれは構造的な破損である」という判断をこの層で完結させ、
  物理的な記録状態をここへ持ち込まない (F-02)
- **`Segment` は物理 LBA を持たない**。partition 内の論理ブロック位置
  (`LogicalBlockAddress`) とブロック内オフセットを持ち、物理 LBA への変換は
  読み出しの直前に `resolve_lba()` が `PartitionMapper` へ委ねる。
  Metadata Partition の partition mapping を区間の生成時に固定しないためである
- **embedded data の区間はバイト列そのものを持つ** (`Segment::embedded`)。
  取得元がノードの中にあり、装置を読む経路を通らない
- 読み出せる長さは Information Length と embedded data の実体長の小さい方とする。
  実体が申告より短い媒体があるためである

---

### 4. 疎ファイルの位置検出 (`lseek`) (F-02)

`SEEK_HOLE` / `SEEK_DATA` を `FileExtent` 列の走査だけで解決する。
**ディスク I/O を発行しない**ため、`BlockCache` にも `RecordedRangeMap` にも触れない。

```cpp
Result<std::uint64_t>
FileSystem::lseek(const Snapshot& snap, Ino ino,
                  std::uint64_t offset, SeekTarget target) const {
    const Node* node = snap.node(ino);
    if (node == nullptr) return Error{ErrorCode::kNotFound};

    const std::uint64_t size = node->attr().size;
    // 末尾以降は常に「その位置に何も無い」
    if (offset >= size) return Error{ErrorCode::kNoDataAtOffset};

    const bool want_hole = (target == SeekTarget::kHole);

    const auto* extents = std::get_if<std::vector<FileExtent>>(&node->content());
    // embedded data は全体がデータであり、穴はファイル末尾だけである。
    // シンボリックリンクは lseek(2) の対象ではない
    if (extents == nullptr) return seek_without_extents(*node, offset, size, want_hole);

    for (const FileExtent& ext : *extents) {
        if (ext.file_offset + ext.length <= offset) continue;
        if (is_hole(ext.kind) == want_hole) {
            // 既に目的の領域にいるなら offset 自身を返す
            return std::max(offset, ext.file_offset);
        }
    }

    // 解決できなかった範囲 [covered_length, size) は「データ」として報告する。
    // 穴と報告すると cp --sparse がデータの欠落を検知できなくなる。
    // (read(2) は失敗を返すため、いずれにせよ複製は失敗する)
    if (node->covered_length() < size) {
        if (want_hole) return Error{ErrorCode::kNoDataAtOffset};
        return std::max(offset, node->covered_length());
    }

    // ファイル末尾は常に穴である
    if (want_hole) return size;
    return Error{ErrorCode::kNoDataAtOffset};
}
```

**設計上の要点**:
- **種別 1 (`kNotRecorded`) と種別 2 (`kNotAllocated`) の双方を穴として報告する**。
  どちらもディスクを読まずにゼロを返す範囲であり、利用者から見て区別する意味がない
- 穴の定義は POSIX 上「実装依存」であり、**全体をデータとして報告することも常に正当**である。
  したがって Allocation Descriptor を解決できなかった範囲 `[covered_length, size)` は
  **安全側に倒して「データ」として報告する**。穴と報告すると、
  `cp --sparse` が読めない範囲を「空だから飛ばしてよい」と誤認しうる
- ファイル末尾は常に穴である。末尾がデータであっても `SEEK_HOLE` は `size` を返す
- Allocation Descriptor を持たないノード（immediate allocation のファイルとシンボリックリンク）は
  `seek_without_extents()` が受け持つ。embedded data は全体がデータであり穴は末尾だけ、
  シンボリックリンクは `lseek(2)` の対象ではないため `kNoDataAtOffset` を返す
- この関数は `Snapshot` のみを参照し、ロックを取らない (F-20)

---

### 5. Descriptor Tag の検証 (F-07)

**目的**: 破損した descriptor を、内容を信用する前に棄却する。

```cpp
Result<DescriptorTag> DescriptorFactory::verify_tag(std::span<const std::byte> raw,
                                                    Lba expected_lba) const {
    if (raw.size() < 16) return Error{ErrorCode::kTruncatedDescriptor};

    ByteReader r{raw};
    DescriptorTag tag;
    tag.identifier          = *r.le16();
    tag.descriptor_version  = *r.le16();
    const auto checksum     = *r.u8();
    static_cast<void>(r.skip(1));             // Reserved（超過は後続の読み出しが検出する）
    tag.serial_number       = *r.le16();
    tag.descriptor_crc      = *r.le16();
    tag.descriptor_crc_length = *r.le16();
    tag.tag_location        = *r.le32();

    // バイト 0-3 と 5-15 の総和の下位 8 bit
    std::uint8_t sum = 0;
    for (std::size_t i = 0; i < 16; ++i) {
        if (i == 4) continue;
        sum = static_cast<std::uint8_t>(sum + std::to_integer<std::uint8_t>(raw[i]));
    }
    if (sum != checksum) return Error{ErrorCode::kBadTagChecksum};

    // CRC-CCITT (x^16 + x^12 + x^5 + 1) をバイト 16 以降へ適用
    if (tag.descriptor_crc_length > 0) {
        if (raw.size() < 16u + tag.descriptor_crc_length) {
            return Error{ErrorCode::kTruncatedDescriptor};
        }
        const std::uint16_t crc = crc_ccitt(raw.subspan(16, tag.descriptor_crc_length));
        if (crc != tag.descriptor_crc) return Error{ErrorCode::kBadTagCrc};
    }

    // Tag Location の照合: descriptor が本来あるべき位置にあるか
    if (tag.tag_location != expected_lba) return Error{ErrorCode::kTagLocationMismatch};

    return tag;
}
```

> Tag Location の照合は、Metadata Mirror File へのフォールバック (F-02) を
> 正しく機能させるためにも必要である。Metadata File と Metadata Mirror File の
> File Entry 自身は、Metadata Partition Map が指す Physical Partition の中の
> 別位置にある別々の descriptor であり、それぞれ自分の
> partition 相対の Logical Block Number を Tag Location に持つ。`PartitionMapper::resolve_metadata()` が使う
> `read_metadata_file_icb()`(`partition_mapper.cpp` 内部の関数)は読む対象(Metadata File か
> Mirror File か)に応じて `expected_lba` を変える。
> 一方、**Metadata Partition 内の descriptor**(File Entry・FID・AED 等)は、Metadata File 側と
> Mirror File 側とで同じ partition 相対の Logical Block Number を持つ。フォールバックで
> 変わるのは `PartitionMapper::to_physical()` が返す物理 LBA だけであり、
> これらの descriptor を読むときの `expected_lba` は変えない。

---

### 6. シンボリックリンクの Pathname 復元 (F-02)

**目的**: Path Component 列を POSIX パス文字列へ復元する。

```cpp
Result<std::string> decode_pathname(std::span<const std::byte> raw) {
    std::string path;
    ByteReader r{raw};

    while (true) {
        // 種別・長さ・版番号の 4 バイトをまとめて読む補助関数。
        // 3 回の読み出しごとに取り出しを検査すると、ループ本体が判定で埋まる。
        // 失敗するのは残りが 4 バイトに満たないときだけであり、それは列の終わりである
        const Result<PathComponentHeader> header = read_component_header(r);
        const PathComponentHeader* head = header.value_or_null();
        if (head == nullptr) {
            return path;                 // 4 バイト未満の端数はここで捨てる
        }
        const Result<std::span<const std::byte>> id = r.bytes(head->id_length);
        const std::span<const std::byte>* component_id = id.value_or_null();
        if (component_id == nullptr) {
            return *id.error_if_failed();
        }

        switch (head->component_type) {
            case 1:   // 未指定の解釈 → リンク全体を壊れたリンクとして扱う (F-02)
                return Error{ErrorCode::kUnsupportedPathComponent};
            case 2:   path = "/";                      break;   // 階層のルート
            case 3:   append_component(path, "..");    break;
            case 4:   append_component(path, ".");     break;
            case 5:   append_component(path, decode_cs0(*component_id)); break;
            default:  return Error{ErrorCode::kUnsupportedPathComponent};
        }
    }
}
```

- Component Type 2 は先頭でのみ現れることを前提とせず、出現時点でパスを `/` へ初期化する
- 復元結果の解決は行わない。**マウントポイント外を指す絶対パスもそのまま返す** (F-02)
- **残りバイト数の検査を独立した条件として持たない。** `r.remaining() >= 4` を
  ループ条件に置くと、その内側の `read_component_header()` の失敗判定は決して真に
  ならず、到達不能な分岐が残る（構造カバレッジ 100% を満たせなくなる）。読み出しの
  失敗そのものを列の終わりとして扱い、検査を 1 か所にまとめる
- `ByteReader` の戻り値は毎回検査する。`Result` の取り出しは全域関数であり、
  検査せずに値へ到達する書き方が無い（[architecture.md](../architecture.md) A-22）
- Component Identifier は `decode_dstring()` ではなく **`decode_cs0()`** で復元する。
  長さは固定部の Component Identifier Length が持つため、末尾の長さバイトを読む
  dstring の解釈は当てはまらない

---

### 7. `user.DOSATTRIB` の合成 (F-16)

**目的**: UDF ネイティブ欄から DOS 属性を合成し、Samba 経由の Windows クライアントへ
自然に見せる。

**合成規則**:

| DOS 属性ビット | 値 | 合成元 |
|----------------|----|--------|
| `FILE_ATTRIBUTE_READONLY` (0x01) | 常に 1 | MVP は読み取り専用マウント (F-01) |
| `FILE_ATTRIBUTE_HIDDEN` (0x02) | File Characteristics の**存在ビット** | File Identifier Descriptor の File Characteristics |
| `FILE_ATTRIBUTE_SYSTEM` (0x04) | 常に 0 | UDF に対応する概念がない |
| `FILE_ATTRIBUTE_DIRECTORY` (0x10) | `FileKind::kDirectory` | ICB Tag File Type = 4 |
| `FILE_ATTRIBUTE_ARCHIVE` (0x20) | 常に 0 | 同上 |
| 作成日時 | Extended File Entry の生成日時、なければ File Times EA、それも無ければ Attribute Time | Extended File Entry / File Times EA |

**優先順位**: ディスク上に実体としての `user.DOSATTRIB` が記録されている場合はそれを返し、
合成値で上書きしない (F-16)。`XattrView::get()` は次の順で解決する。

```
1. 実体の Implementation Use EA (blurayfs 固有識別子) に "user.DOSATTRIB" があればそれ
2. なければ synthesize_dosattrib() の結果
3. それも作れなければ ENODATA
```

`listxattr` は 1 と 2 の和集合を返す(重複を除去する)。

---

