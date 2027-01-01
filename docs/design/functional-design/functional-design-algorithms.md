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

**目的**: File Entry の UniqueID から、再マウントしても、File Entry を別の位置へ書き直しても変わらない inode 番号を得る。

**制約**:
- FUSE はルートの inode 番号を `FUSE_ROOT_ID`(= 1)に固定する
- ハードリンク(同一 ICB を指す複数の FID)は同一の番号でなければならない (F-02)
- BD-RE への記録は、書き換えた File Entry を新しい ECC ブロックへ書く。ICB の位置は書き換えのたびに変わるため、番号の元にできない

**UniqueID の性質**: UDF は、ファイル・ディレクトリを作るたびに LVID の Next UniqueID の値を File Entry の UniqueID に入れ、
Next UniqueID を増やすと定めている。Next UniqueID は 16 から始まり、64 ビットの値として同じ値を 2 度振らない。
0 はルートと System Stream Directory が使い、1〜15 は予約されている。消したファイルの値は再利用しない（異常終了の後を除く。下の「新しいファイルの番号」）。

**計算ロジック**:

| File Entry | inode 番号 |
|---|---|
| ルートディレクトリ（FSD の Root Directory ICB が指す） | `kRootIno`（1）。UniqueID を見ない |
| UniqueID が 0 でなく、2^63 − 2 より小さく、まだ使われていない | `UniqueID + 2`。0（無効）と 1（ルート）を避ける |
| それ以外（0・2^63 − 2 以上・重複） | `kSubstituteBit`（`Ino{1} << 63`）に、走査で現れた順の通し番号を足した値 |

UniqueID から決めた番号は 2^63 より小さく、代わりの番号は最上位ビットが立つので、両者は重ならない。
代わりの番号は走査の順で決まる。走査はディレクトリの FID をディスク上の並びの順に辿るため、同じディスクなら再マウントしても同じ番号になる。

規則に合わない UniqueID（表の「それ以外」）は、`kInvalidUniqueId`・`kContinued` の解析の失敗として記録する。
記録があるディスクは記録できない（functional-design-fuse.md「MountLifecycle」の「読み書きできるマウント」）ので、
代わりの番号を持つファイルの File Entry を書き直すことは無い。

**ハードリンクと循環**: 番号は File Entry を読むまで決まらないため、構築済みかどうかは ICB の位置で見分ける
（functional-design-udf-tree.md「DirectoryTreeBuilder」）。

**Next UniqueID の確認**: 走査で見た UniqueID の最大値が LVID の Next UniqueID 以上なら、次に作るファイルの番号が既存のファイルと
重なりうる。`kInvalidUniqueId`・`kContinued` で記録する。
ただし LVID が Open で Implementation Identifier が `*rurifs` なら確かめない。rurifs は LVID をマウントの最初の記録とアンマウントでしか書かず、異常終了すると Next UniqueID が古いまま残るためである。

**NFS のファイルハンドル**: UniqueID は再利用されないので、generation は固定の値のままにする（異常終了の後に再び振る場合は下の「新しいファイルの番号」）。

**新しいファイルの番号**: `create(2)` などでファイルを作るときは、Next UniqueID の値を UniqueID に使い、Next UniqueID を増やす。
番号は作った時点で決まり、記録の前後で変わらない。記録に失敗して使わなかった値は捨てる。
増やすときは、下位 32 ビットが FFFFFFFFh なら上位 32 ビットを 1 増やして下位 32 ビットを 16 にし、そうでなければ 1 を足す（UDF の Next UniqueID の規則）。
マウントで最初に振る値は、LVID の Next UniqueID、木にある UniqueID の最大値 + 1、16 の最大である。下位 32 ビットが 16 より小さければ 16 にする。
異常終了の後は、最初の記録より後に作って消したファイルの値と、`link(2)` で足した名前の値（木の最大値に入らない）を、再び振ることがある。このとき NFS のファイルハンドルは別のファイルを指しうる。
`link(2)` で名前を足すときも値を 1 つ振り、下位 32 ビットを新しい File Identifier Descriptor の UDF Unique ID にする。改名・移動では File Identifier Descriptor の値を変えない。
振ると inode 番号が `kSubstituteBit` 以上になる値は振らず、作る操作を `ENOSPC` で失敗させる（代わりの番号と重ねないため）。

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
    ChunkStore store;
    std::vector<Pending> pending;   // チャンク、読んだ内容、キャッシュに無かった範囲
    for (const Chunk& chunk : chunks) {
        // 未記録部分はここで確保したゼロがそのまま残る。ゼロを書く処理を別に持たない
        std::vector<std::byte> bytes(chunk.byte_length(), std::byte{0});
        std::vector<Chunk> missing = copy_held(chunk, bytes);   // キャッシュにある分をコピーする
        if (missing.empty()) {
            store.insert(chunk, std::move(bytes));
            continue;
        }
        pending.push_back({chunk, std::move(bytes), std::move(missing)});
    }
    if (pending.empty()) return store;   // すべてキャッシュにあれば、装置を読まない

    // コマンド列は 1 つに保つ。チャンクごとにセッションを取ると、
    // その隙間に他の要求が割り込み、シークが増える (F-20)
    DeviceSession session = lock_.begin_session("metadata-prefetch");
    for (Pending& request : pending) {
        fill_missing(session, request.missing);   // キャッシュの対象なら、まとめて読んでキャッシュに入れる
        for (const Chunk& run : request.missing) {
            // それでもキャッシュに無い分だけを、装置から直接読む
            for (const Chunk& unread : copy_held(run, /* run の範囲 */)) {
                const Result<void> read = read_chunk(session, unread, /* unread の範囲 */);
                const Error* failure = read.error_if_failed();
                if (failure != nullptr) {
                    return *failure;
                }
            }
        }
        store.insert(request.chunk, std::move(request.bytes));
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
統計は `rurifs-dump` の JSON 出力に出し、実測で確認する。

---

### 3. 読み出し要求の区間分割と合成 (F-20 / F-26)

**目的**: 1 回の `read(2)` を、取得元の異なる複数の区間の合成として組み立てる。
取得元は dirty 層・embedded data・物理層・ゼロ埋めの 4 つで、dirty 層を先に引き、dirty 層に無い範囲だけをディスクの区間にする。

```cpp
Result<std::vector<FileSystem::Segment>>
FileSystem::split(const Node& node, std::uint64_t offset, std::uint64_t size,
                  const DirtyLayer::View& view) const {
    std::vector<Segment> segments;

    // 論理的なサイズでクリップする (F-26: 末尾を越える読み出しは 0 バイト)。
    // `offset + size` を先に計算すると、大きな size で桁があふれる
    const std::uint64_t limit = std::max(readable_length(node, std::get_if<EmbeddedData>(&node.content())), view.end);
    if (offset >= limit) return segments;
    const std::uint64_t end = offset + std::min<std::uint64_t>(size, limit - offset);

    // dirty 層の区間（昇順・重ならない）を kDirty にし、間をディスクの区間にする。
    // Allocation Descriptor を解決できた範囲が途中で終われば、そこで積むのをやめる (F-02)
    std::uint64_t cursor = offset;
    bool is_complete = true;
    for (const DirtyLayer::Piece& piece : view.pieces) {
        if (piece.offset > cursor) {
            const Result<bool> done = split_disk(node, cursor, piece.offset, segments);
            if (done.error_if_failed() != nullptr) return *done.error_if_failed();
            is_complete = *done.value_or_null();
        }
        if (!is_complete) break;
        segments.push_back({piece.offset, piece.bytes.size(), SegmentSource::kDirty, {}, 0,
                            piece.bytes});
        cursor = piece.offset + piece.bytes.size();
    }
    if (is_complete && cursor < end) {
        const Result<bool> done = split_disk(node, cursor, end, segments);
        if (done.error_if_failed() != nullptr) return *done.error_if_failed();
        is_complete = *done.value_or_null();
    }
    // 解決できなかった範囲から始まる要求は失敗とする。前半が読める限り前半は返す (F-02)
    if (!is_complete && segments.empty()) return Error{ErrorCode::kCorruptExtentList};
    return segments;
}

// dirty 層に無い範囲 [begin, end) をディスクの区間にする。
// 範囲の最後まで区間にできたら true、解決できた範囲が途中で終われば false
Result<bool> FileSystem::split_disk(const Node& node, std::uint64_t begin, std::uint64_t end,
                                    std::vector<Segment>& segments) const {
    const auto* embedded = std::get_if<EmbeddedData>(&node.content());
    const std::uint64_t node_limit = readable_length(node, embedded);
    const std::uint64_t disk_end = std::min(end, node_limit);

    if (begin < disk_end) {
        // Allocation Descriptor を解決できた範囲より先は区間にしない (F-02)
        const std::uint64_t covered_end = std::min(disk_end, node.covered_length());
        if (begin >= covered_end) return false;

        if (embedded != nullptr) {
            // embedded data (immediate allocation) は 1 区間。実体のバイト列をそのまま持たせる
            segments.push_back({begin, covered_end - begin, SegmentSource::kEmbedded, {}, 0,
                                std::span<const std::byte>{*embedded}.subspan(begin, covered_end - begin)});
        } else if (const auto* extents = std::get_if<std::vector<FileExtent>>(&node.content())) {
            const Result<void> done = split_extents(*extents, begin, covered_end, segments);
            if (done.error_if_failed() != nullptr) return *done.error_if_failed();
        }
        // シンボリックリンクは read(2) の対象ではない
        if (covered_end < disk_end) return false;
    }

    // ノードの末尾と dirty 範囲の末尾の間（末尾を越えて書いたときの穴）はゼロ
    const std::uint64_t zero_begin = std::max(begin, node_limit);
    if (zero_begin < end) {
        segments.push_back({zero_begin, end - zero_begin, SegmentSource::kZeroFill, {}, 0, {}});
    }
    return true;
}

// エクステントの列から [begin, end) の区間を積む
Result<void> FileSystem::split_extents(std::span<const FileExtent> extents, std::uint64_t begin,
                                       std::uint64_t end, std::vector<Segment>& segments) {
    std::uint64_t expected = begin;
    for (const FileExtent& ext : extents) {
        const std::uint64_t from = std::max(begin, ext.file_offset);
        const std::uint64_t stop = std::min(end, ext.file_offset + ext.length);
        if (from >= stop) continue;
        if (from != expected) return Error{ErrorCode::kCorruptExtentList};
        expected = stop;

        // ゼロ埋めの判定は ExtentKind だけで決まる。
        // RecordedRangeMap を参照しない (F-02 の層の分離)
        const bool recorded = (ext.kind == ExtentKind::kRecorded);
        const std::uint64_t delta = from - ext.file_offset;
        LogicalBlockAddress location = ext.location;
        location.logical_block_number += static_cast<std::uint32_t>(delta / kLogicalBlockSize);
        segments.push_back({from, stop - from,
                            recorded ? SegmentSource::kPhysical : SegmentSource::kZeroFill,
                            location, static_cast<std::uint32_t>(delta % kLogicalBlockSize), {}});
    }
    return {};
}
```

**設計上の要点**:
- 区間は**ファイル内オフセット昇順・隙間なし**であることを実行時に検証する。
  隙間が生じるのはエクステント列が壊れている場合であり、その場合は `EIO` とする。
  検証対象がディスク由来のデータであるため、これは事前条件ではない
  （[architecture.md](../architecture.md) A-22）
- ECC ブロック境界をまたぐ区間は `read_block` の呼び出しが複数回に分かれるが、
  区間としては 1 つのままとする(取得元が同じであるため)
- **`split()` は `RecordedRangeMap` を参照しない**。ディスクの範囲をゼロで埋めるかどうかは
  `ExtentKind` だけで決まる。「Allocation Descriptor が種別 0 と宣言している以上、
  読めなければそれは構造的な破損である」という判断をこの層で完結させ、
  物理的な記録状態をここへ持ち込まない (F-02)
- **`Segment` は物理 LBA を持たない**。partition 内の論理ブロック位置
  (`LogicalBlockAddress`) とブロック内オフセットを持ち、物理 LBA への変換は
  読み出しの直前に `resolve_lba()` が `PartitionMapper` へ委ねる。
  Metadata Partition の partition mapping を区間の生成時に固定しないためである
- **embedded data と dirty 層の区間はバイト列そのものを持つ** (`Segment::bytes`)。
  取得元が RAM にあり、装置を読む経路を通らない。dirty 層の区間は`read_file()`が写し取った`View`を指し、埋め終わるまで生きている
- **dirty 層は、区間を作る前に 1 回だけ写し取る**（`DirtyLayer::collect()`）。ロックを持つ範囲は functional-design-fs.md「FileSystem」の設計上の要点が定める
- 読み出せる長さは Information Length と embedded data の実体長の小さい方とする。
  実体が申告より短い媒体があるためである

---

### 4. 疎ファイルの位置検出 (`lseek`) (F-02)

`SEEK_HOLE` / `SEEK_DATA` を、dirty の区間とノードの `FileExtent` 列だけを見て解決する。
**ディスク I/O を発行しない**ため、`BlockCache` にも `RecordedRangeMap` にも触れない。

```mermaid
flowchart TD
  S["offset から始める"] --> N["next_range(): 位置を含むか後ろの最初の dirty の区間と、<br/>同じロックの中のスナップショットを取る"]
  N --> Z{"位置がサイズ以上?<br/>（サイズはノードのサイズと dirty 範囲の末尾の大きいほう）"}
  Z -- はい --> H{"kHole を探していて、<br/>offset から進んだ?"}
  H -- はい --> E["サイズを返す"]
  H -- いいえ --> X["kNoDataAtOffset"]
  Z -- いいえ --> D{"位置が dirty の区間の中?"}
  D -- はい --> K["データ。区間の終わりまで"]
  D -- いいえ --> M["ノードの種別（下の表）。<br/>終わりは、次の dirty の区間の手前まで"]
  K --> W{"探している種別?"}
  M --> W
  W -- はい --> R["位置を返す"]
  W -- いいえ --> P["その終わりへ進む"] --> N
```

ノードの種別（`disk_region()`）:

| 位置 | 種別 | 終わり |
|---|---|---|
| ノードのサイズ以上 | 穴 | 限りなし |
| embedded data のファイル | データ | ノードのサイズ |
| エクステントの中 | 種別 0 はデータ、種別 1・2 は穴 | エクステントの終わり |
| 最後のエクステントより後ろで `covered_length` より前 | 穴 | `covered_length` |
| `covered_length` 以降 | データ | ノードのサイズ |

**設計上の要点**:
- **dirty の区間はデータとして報告する**。穴と報告すると、書いた直後のファイルを `cp` や `mv` が読まずに写し、中身がゼロになる
- **種別 1 (`kNotRecorded`) と種別 2 (`kNotAllocated`) の双方を穴として報告する**。
  どちらもディスクを読まずにゼロを返す範囲であり、利用者から見て区別する意味がない
- 穴の定義は POSIX 上「実装依存」であり、**全体をデータとして報告することも常に正当**である。
  したがって Allocation Descriptor を解決できなかった範囲 `[covered_length, size)` は
  **安全側に倒して「データ」として報告する**。穴と報告すると、
  `cp --sparse` が読めない範囲を「空だから飛ばしてよい」と誤認しうる
- ファイル末尾は常に穴である。末尾がデータであっても、解決できなかった範囲であっても、`SEEK_HOLE` は `size` を返す
- シンボリックリンクは `lseek(2)` の対象ではないため `kNoDataAtOffset` を返す
- 位置を進めるたびに `next_range()` を呼び直す。どの位置の答えも、その時点の dirty 層とバージョンの組に基づく。
  ロックは `next_range()` の中だけで持ち、次の位置へ進む間は持たない (F-20)

---

### 5. Descriptor Tag の検証 (F-07)

**目的**: 破損した descriptor を、内容を信用する前に棄却する。

```cpp
Result<DescriptorTag> DescriptorFactory::verify_tag(std::span<const std::byte> raw,
                                                    Lba expected_lba) {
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

    // Descriptor Version は 2 か 3 だけを受け入れる
    if (tag.descriptor_version < 2 || tag.descriptor_version > 3) {
        return Error{ErrorCode::kUnsupportedFormat};
    }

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

**目的**: UDF に記録された隠し属性と作成日時を、Samba を通して Windows に伝える。Samba は、ファイルごとに
xattr `user.DOSATTRIB` を `getxattr(2)` で読み、DOS 属性と作成日時を得る。

**合成規則**: 通常のファイルとディレクトリだけを合成する。ほかの種類は `ENODATA` を返す。

| DOS 属性ビット・日時 | 値 | 合成元 |
|----------------|----|--------|
| `FILE_ATTRIBUTE_READONLY` (0x01) | 常に 0 | 無し（下の「読み取り専用を 0 にする理由」） |
| `FILE_ATTRIBUTE_HIDDEN` (0x02) | File Characteristics の**Existence ビット** | File Identifier Descriptor の File Characteristics |
| `FILE_ATTRIBUTE_SYSTEM` (0x04) | 常に 0 | UDF に対応する概念がない |
| `FILE_ATTRIBUTE_DIRECTORY` (0x10) | `FileKind::kDirectory` | ICB Tag File Type = 4 |
| `FILE_ATTRIBUTE_ARCHIVE` (0x20) | 常に 0 | UDF に対応する概念がない |
| 作成日時 | Extended File Entry の生成日時、なければ File Times EA、それも無ければ Attribute Time | Extended File Entry / File Times EA |

作成日時は、ノードに生成日時が無い、`create_invalid` が立っている、1601-01-01 UTC より前、のどれかなら入れない。

隠しかは `InodeAttr::is_hidden` から取る。入れ方と理由は functional-design-udf-tree.md「DirectoryTreeBuilder」にある。

**値の並び**: Samba の版 5 の形式で、24 バイトである。整数はリトルエンディアンで書く。

| 位置 | 長さ | 内容 |
|---|---|---|
| 0 | 1 | 空の文字列の終わり（00h） |
| 1 | 1 | 詰め（00h） |
| 2 | 2 | 版（5） |
| 4 | 2 | 版（5）をもう一度 |
| 6 | 2 | 詰め（00h） |
| 8 | 4 | 有効な欄。DOS 属性の 0x01 と、作成日時を入れるときだけ 0x10 |
| 12 | 4 | DOS 属性 |
| 16 | 8 | 作成日時。1601-01-01 UTC からの 100 ナノ秒の数。入れないときは 0 |

この並びは、公開されている版 5 の値の先頭と、カーネルの SMB サーバーが書く版 4 の並びから求めた。Samba がこの値を読めることを**前提**とする。
崩れると、Windows から隠し属性と作成日時が見えない。ほかの動作には影響しない。

**優先順位**: ディスクに `user.DOSATTRIB` が記録されていればそれを返し、合成した値で上書きしない (F-16)。
`XattrView::get()` は次の順で解決する。

```
1. 記録された xattr（rurifs 固有の識別子の Implementation Use EA）に "user.DOSATTRIB" があればそれ
2. なければ synthesize_dosattrib() の結果
3. それも作れなければ ENODATA
```

**設計上の要点**:
- **合成した値は `listxattr(2)` の一覧に出さない**。一覧に出すと、拡張属性を写すコピー（`cp -a` など）が、合成した値をコピー先に記録する。
  記録した値は合成した値より優先されるので、コピー先の作成日時が元のファイルのものになり、全ファイルに xattr の記録が増える。Samba は名前を指定して読むので、一覧には要らない
- **`setxattr(2)`・`removexattr(2)` は、合成した値を「ある」と数えない**。記録が無いときの `XATTR_CREATE` は成功し、`XATTR_REPLACE` と削除は `ENODATA` になる。記録した値を消せば、合成した値に戻る
- **読み取り専用を 0 にする理由**: 1 にすると、書き込みできるマウントでも、既定の設定（`delete readonly` が無効）の Samba がファイルとディレクトリの削除を拒む。
  許可にも合わせない。Samba の既定の設定は許可から読み取り専用を決めないので、ほかのファイルシステムを共有したときと同じ見え方にする。
  読み取り専用のマウントでは、書き込みが `EROFS` で断られるので、印が無くてもディスクは変わらない
- **ここに書いた Samba の動作は、Samba のソースを読んで確かめた**（一次資料: `source3/smbd/dosmode.c`、`source3/smbd/file_access.c` の `can_set_delete_on_close()`、
  `docs-xml/smbdotconf/filename/mapreadonly.xml`）。Samba を動かして確かめてはいない

---

