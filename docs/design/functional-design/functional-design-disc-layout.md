# 機能設計書: BD-R / BD-RE のディスク上の配置と記録の手順

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、rurifs が BD-R / BD-RE に何をどの位置へ記録するかを定める。論理フォーマットと、後から行う書き込みの両方がこれに従う。

クラスの詳細は置かない。配置を計算して記録する部品は [functional-design-udf.md](functional-design-udf.md)「DiscLayout」「format_image」「LogicalFormatter」にある。

`C` は READ CAPACITY から得た総ブロック数、`N` は最終の LBA（C − 1）、1 ブロックは 2,048 バイト、1 クラスタは 32 ブロックである。

## 全体の配置

BD-R と BD-RE でボリューム構造とメタデータ・ファイルデータの開始位置をそろえる。違いを Access Type、空き領域の管理、トラックの有無に限るためである。

| 項目 | BD-R（UDF 2.60 POW） | BD-RE（UDF 2.50） |
|---|---|---|
| Partition | 開始 288、長さ C − 576 | 同じ |
| メタデータの範囲の先頭 | LBA 25,600（Track 2） | LBA 25,600 |
| ファイルデータの範囲の先頭 | LBA 549,888（Track 3） | LBA 549,888 |
| 範囲の分け方 | トラック | 割り当ての順序（トラックは 1 本） |
| Access Type | 0（pseudo-overwritable） | 4（overwritable） |
| Unallocated Space Bitmap | 記録しない | 記録する |
| Metadata Bitmap File | 記録しない | 記録する |
| Metadata Mirror File の Extended File Entry | Track 2 | Partition の末尾 |
| Duplicate Metadata Flag | 0 | 0 |

Partition はディスクの全体を使う。記録したデータに合わせて小さくすると、後からファイルを足せないためである。

ボリューム構造の位置はどちらも同じである。

| LBA | 内容 |
|---|---|
| 0〜15 | ゼロ |
| 16〜18 | Volume Recognition Sequence（BEA01、NSR03、TEA01） |
| 32〜47 | Main VDS の領域。PVD、Partition Descriptor、LVD、USD、IUVD、Terminating Descriptor の順 |
| 64〜67 | LVID の領域。64 が LVID、65 が Terminating Descriptor |
| 256 | AVDP |
| C − 257（N − 256） | AVDP |
| C − 32〜C − 17 | Reserve VDS の領域。並びは Main VDS と同じ |
| C − 1（N） | AVDP |

AVDP を 3 か所に置くのは、どれか 1 か所が読めなくても他から辿れるようにするためである。

## 値

| 項目 | 値 |
|---|---|
| UDF Revision（Domain Identifier の Suffix、Metadata Partition と LV Info の Identifier の Suffix、LVID の Minimum / Maximum UDF Write Revision） | BD-R 2.60、BD-RE 2.50 |
| LVID の Minimum UDF Read Revision | 2.50。2.50 の実装が読めることを示す |
| Tag Serial Number | 0。disaster recovery を支援しないため。M6・M7 で書く Descriptor も 0 にする |
| Partition Number | 0 |
| Partition Map | Type 1（参照番号 0）、Metadata（参照番号 1） |
| Allocation Unit、Alignment Unit | 32 ブロック。POW と ECC ブロックがクラスタ単位なので、構造をクラスタごとに分けると更新の範囲が狭くなる |
| File Set Descriptor | Metadata Partition のブロック 0 |
| ルートディレクトリの Extended File Entry | Metadata Partition のブロック 1。親を指す File Identifier Descriptor を埋め込む。空のディレクトリの内容は 40 バイトで、別のブロックが要らない |
| File Entry の種類 | Extended File Entry（Metadata File・Mirror・Bitmap を含む） |
| File Link Count | Metadata File・Mirror・Metadata Bitmap File は 0、ルートは 1 |
| ルートディレクトリの Permissions 欄 | 許可 0755 を`udf_permissions_of()`で変換した 7CA5h |
| Space Bitmap Descriptor の Descriptor CRC Length | 8。更新のたびに全体の CRC を計算し直さなくて済む |
| Implementation Identifier | `*rurifs`。Suffix は OS Class 4（UNIX）、OS Identifier 5（Linux） |
| Metadata File と Mirror の Extended File Entry の Extended Attributes 欄 | ホスト側ジャーナルの識別鍵の Extended Attribute 1 つ（functional-design-journal.md「識別鍵」） |
| LVID | Integrity Type は Close、Next Unique ID は 16、ファイル数 0、ディレクトリ数 1。Free Space Table は BD-R が 2 つとも FFFFFFFFh で、空きはディスクに記録せずドライブから得る |
| Volume Identifier、File Set Identifier | `RURIFS` |
| Logical Volume Identifier | `RURIFS_` と、ボリューム集合識別子の日時の 16 進 8 文字。ディスクごとに値を変えるためである |

ボリューム集合識別子は 128 バイトの dstring で、順に次を持つ（すべて ASCII）。

1. 32 ビットの日時の 16 進 8 文字
2. 乱数 4 バイトの 16 進 8 文字
3. `rurifs`
4. 乱数 16 バイトの 16 進 32 文字

メタデータを複製しない（Duplicate Metadata Flag が 0）のは、メタデータの記録が 2 か所になり、BD-R では上書きによる NWA の消費も 2 倍になるためである。Metadata Mirror File の Extended File Entry は Metadata File と同じ領域を指す。耐久性を上げたいという要求が出たら、Mirror の領域を外周側に足す形で追加できる。

## BD-R の配置

トラックを 4 本にする。

| トラック | 範囲 | 用途 | 物理フォーマットと論理フォーマットの後の状態 |
|---|---|---|---|
| 1 | LBA 0〜25,599 | ボリューム構造と LVID の更新先 | 開（NWA = 288） |
| 2 | LBA 25,600〜549,887 | メタデータ | 開（NWA = 25,696） |
| 3 | LBA 549,888〜C − 289 | ファイルデータ | 開（未記録） |
| 4 | LBA C − 288〜C − 1 | 末尾のボリューム構造 | 閉 |

Track 2 の先頭の並びは次のとおりである。

| LBA | 内容 |
|---|---|
| 25,600 | Metadata File の Extended File Entry |
| 25,632 | Metadata Mirror File の Extended File Entry |
| 25,664〜25,695 | Metadata File の最初の領域（32 ブロック）。先頭が File Set Descriptor、次がルート |

Metadata File の領域を事前に広く取らないのは、上書きのコピーの置き場所として空きを残すためである。

Track 1 の 25,600 ブロックは、LVID の上書きのコピーを記録する。Track 2 は 1 GiB である。Track 4 の 288 ブロックは、N − 256 と N の AVDP をどちらも収める最小のクラスタ境界である。大きさは容量によらず同じである。

USD の extent は 0 個である。Track 1 と Track 4 の Partition の外は記録済みで、割り当てられないためである。

## BD-RE の配置

`L` は Partition の長さ（C − 576）、`U` は Unallocated Space Bitmap を収める大きさを 32 ブロックの倍数へ切り上げた値である。LBA は Partition の中のブロック番号 + 288 になる。

| ブロック | 内容 | Unallocated Space Bitmap |
|---|---|---|
| 0〜U − 1 | Unallocated Space Bitmap | 割り当て済み |
| U | Metadata File の Extended File Entry | 割り当て済み |
| U + 1 | Metadata Bitmap File の Extended File Entry | 割り当て済み |
| U + 32〜 | Metadata Bitmap の Space Bitmap Descriptor | 割り当て済み |
| 〜25,311 | 管理領域の残り（ここまでが管理領域） | 割り当て済み |
| 25,312〜549,599 | メタデータの範囲。先頭の 512 ブロックが Metadata File の最初の領域 | Metadata File の分だけ割り当て済み |
| 549,600〜L − 33 | ファイルデータ | 空き |
| L − 32 | Metadata Mirror File の Extended File Entry | 最後の 32 ブロックを割り当て済み |

Metadata Mirror File の Extended File Entry を離すのは、1 つの ECC ブロックの障害で両方を失わないためである。

Space Bitmap Descriptor を Extended File Entry に埋め込まないのは、ファイルが増えると収まらなくなり、外へ移す処理が要るためである。

USD には Partition の外の空きを登録する（LBA 19〜31、48〜63、68〜255、257〜287、C − 288〜C − 258、C − 256〜C − 33、C − 16〜C − 2）。

## 論理フォーマットの手順

物理フォーマットの後に行う。記録する内容をすべて組み立ててから、最初の記録を発行する。すべて 32 ブロック単位で書き、余りはゼロで埋める。ECC ブロックの一部だけを書くと read-modify-write が起きるためである。

途中で失敗したディスクを読めるボリュームにしないため、最後に書くものを媒体ごとに決める。BD-RE は Volume Recognition Sequence を最後に書く。BD-R は LBA の順にしか書けず Volume Recognition Sequence を最後にできないので、Metadata File の領域を持つ Track 2 を最後に書く。

**BD-R**

1. `RESERVE TRACK` を LBA 25,600、549,888、C − 288 で発行し、4 トラックにする
2. Track 4 の 288 ブロックを記録する。書き切ると Track 4 が閉じる
3. Track 1 の 288 ブロックを記録し、`SYNCHRONIZE CACHE`。Track 2 を書く前にそこまでの記録を確かめるためである
4. Track 2 の 96 ブロックを記録する
5. `SYNCHRONIZE CACHE`

この手順は、未記録の位置を NWA の順に 1 回ずつ書くので、記録済みの位置への上書きは起きない。上書きは、物理フォーマットで SRM+POW にした媒体が受け付けるもので、論理フォーマットの後に rurifs が File Entry や LVID を更新するときに行う（「記録が進んだときの扱い」）。途中で失敗した BD-R は、トラックの分割と記録の一部が残るので最初からやり直せない。続きから書く処理は持たない。Track 1 の記録の後に失敗すると Volume Recognition Sequence は残るが、File Set Descriptor が無いのでファイルシステムを読めない。File Set Descriptor は Track 2 の最後のクラスタにあるので、Track 2 のどの位置で失敗しても同じである。

**BD-RE**

1. LBA 0〜31 をゼロで上書きし、`SYNCHRONIZE CACHE`。BD-RE の再フォーマットでは古い Volume Recognition Sequence が残っているためである
2. Partition の中の構造を記録する
3. 末尾の AVDP と Reserve VDS（LBA C − 288〜C − 1）を記録する
4. Main VDS、LVID、AVDP（LBA 32〜287）を記録し、`SYNCHRONIZE CACHE`
5. Volume Recognition Sequence（LBA 0〜31）を記録し、`SYNCHRONIZE CACHE`

途中で失敗した BD-RE は最初からやり直せる。

## 記録が進んだときの扱い

### LVID を書く時点

LVID を Open で書くのは、マウントの最初の記録と、ホスト側ジャーナルの識別鍵の記録のときだけである。Close で書くのはアンマウントだけである（BD-R・BD-RE）。

```mermaid
sequenceDiagram
    participant F as Flusher
    participant C as MetadataCommitter
    participant D as ドライブ
    F->>C: commit()（最初の記録）
    C->>D: LVID Open
    C->>D: メタデータ
    F->>C: commit()（2 回目以降）
    C->>D: メタデータ
    Note over F: finish()（アンマウント）
    F->>C: commit()（残りの記録）
    F->>C: close_integrity()
    C->>D: LVID Close
```

- BD-R は LVID の上書きのたびに開いたトラックを ECC ブロック 1 つ消費する（Track 1 を使い切るまでは Track 1）。記録のたびに書かないことで、消費は記録の回数ではなく、書き込みをしたマウントの回数で決まる
- BD-RE は、同じ ECC ブロックの書き換えの回数と、光ピックアップの往復が減る
- 記録の無いマウントは LVID を書かない。ただし、ホスト側ジャーナルが残っていたマウントは、ディスクの LVID が Open なら、記録しなくてもアンマウントで Close にする（functional-design-journal.md「LVID を閉じる」）
- Close にするのは、最後の記録がすべての手順を終え、記録を止めておらず、復旧した中身（functional-design-journal.md「メタデータの上書きのレコード」）をすべて書き終えたときだけである。それ以外は Open のまま残る。rurifs が Open にした LVID のディスクは読み書きできる
- 異常終了すると、LVID は Open のまま、中身は最初の記録の時点の値で残る

### BD-R

- ファイルデータはファイルデータ用のトラック（論理フォーマットの直後は Track 3）の NWA へ追記する。新しいメタデータはメタデータ用のトラックの NWA へ追記し、Metadata File の領域を 32 ブロック単位で足す。ファイルの更新でメタデータが飛び飛びになるのを防ぐためである
- 既存のメタデータと LVID は記録済みの位置へ上書きする。ドライブは上書きした ECC ブロックのコピーを開いたトラックの NWA に記録し、そのトラックの NWA を 32 ブロック進める。コピーを記録するトラックはドライブが決める
- 上書きは 1 回ごとに NWA を 32 ブロック消費するので、最小にする。rurifs はコピーの記録先に依存せず、上書きの後、次に追記の位置を割り当てる前に、開いたトラックをすべて問い合わせ直す。ファイルデータの書き込みが失敗した後（記録し直しの上書きを含む）も、次の割り当ての前に問い合わせ直す。書いたデータが失われたと分かっている間は、書き直しを終えるまで問い合わせ直さない
- 追記の前に、追記するトラックの NWA を問い合わせ、`TrackSpace`の値より先にあれば問い合わせた値から追記する。ドライブがベリファイの失敗を NWA へ交替すると、計算した NWA より進むためである
- 上書きで NWA が進むため、メタデータを追記する記録の追記は前の領域に続かず、Metadata File の Allocation Descriptor が 1 つ増える。File Entry に入りきらなくなったら、Allocation Extent Descriptor をメタデータ用のトラックの NWA から取る（BD-R の Physical Partition は空きを持たないため）。Metadata File の領域には含めない
- 開いたトラックは常に 4 本以内にする
- メタデータ用のトラックが尽きたら、ファイルデータ用のトラックを NWA で分割して閉じ、未記録の領域をさらに分割してメタデータ用とファイルデータ用を作る
- ファイルデータ用のトラックが尽きたら、メタデータ用のトラックの空きの後ろ側を分割してファイルデータに使う
- 分割は、トラックを使い切ってからだけ行う。メタデータ用の空きが ECC ブロック（32 ブロック）で `u` 個あるとき、後ろの `u/2` 個を分けてファイルデータ用にする。ファイルデータ用の未記録の空きが `u` 個あるとき、前半の `u/2` 個をメタデータ用にし、記録済みの部分があれば先に NWA で分ける。分ける位置は ECC ブロックの境界である。どちらも `u` が 2 未満なら分けない
- どのトラックがメタデータ用かは、Metadata File の最後の位置を含むトラックで決める。そのトラックが使い切られていれば、その後ろの開いたトラックが 2 本以上あるとき最初のものがメタデータ用である。ファイルデータ用は、Metadata File の最後の位置を含むトラックより後ろの、最後の開いたトラックである。分割で範囲が動くため、再マウントでも同じ規則で決める

#### 上書きのコピーの記録先

実ドライブ 1 台（BD-R SL、SRM+POW）で、記録済みの位置を 1 ECC ブロックずつ上書きし、`READ TRACK INFORMATION` でどのトラックの NWA が進んだかを見た。コピーは次の順で選ばれた。

```
上書きした位置を含むトラック
  ├─ 開いていて空きがある → そのトラックの NWA
  └─ 閉じている（使い切った・NWA で分割した）
        ├─ 後ろに開いたトラックがある → 後ろの最初の開いたトラックの NWA（空のトラックでも選ぶ）
        └─ 後ろに無い → 先頭に戻って、最初の開いたトラックの NWA
コピーを記録したトラックが埋まると、そのトラックは閉じ、次のコピーは次の開いたトラックへ移る
```

| 上書きした位置 | コピーを記録したトラック |
|---|---|
| 空きのある開いたトラック | そのトラック |
| 最後のトラック（閉じている） | 先頭の開いたトラック |
| 閉じたトラック（後ろに空の開いたトラックがある） | 後ろの最初の開いたトラック。それが埋まって閉じた後は、その次の開いたトラック |

上書きはどれも成功し、Spare Area は使われなかった。開いたトラックをすべて使い切った後は確かめていない。仮想ディスクはこの選び方を模擬する（functional-design-device.md「ImageOpticalDevice」）。

#### メタデータの記録の順序と止まり方

`MetadataCommitter` は、BD-R では次の順に記録する。追記の位置を割り当てる前の上書きは、復旧した中身（functional-design-journal.md「メタデータの上書きのレコード」。異常終了の後の最初の記録だけ）と、LVID の Open と、Metadata File と Mirror の File Entry の一方を他方から作り直す上書き（正とする側でないほうが読めないか違うとき）だけにし、その後に開いたトラックをすべて問い合わせ直してから割り当てる。コピーがどのトラックの NWA を進めたかを決めないためである。作り直しを追記の前に置くのは、Metadata File を伸ばす処理がこの File Entry を読むためである。この記録で変える、それ以外の File Entry と Allocation Extent Descriptor の上書きは、追記をすべて終えてから行う。

```mermaid
sequenceDiagram
    participant C as MetadataCommitter
    participant T as TrackSpace
    participant D as ドライブ
    C->>D: 復旧した中身を上書き（異常終了の後の最初の記録だけ）
    C->>D: 読み込み（File Entry・Metadata File）
    C->>D: LVID Open（マウントの最初の記録だけ）
    C->>D: Metadata File か Mirror の File Entry を作り直して上書き（要るときだけ）
    C->>T: refresh（必ず）
    C->>D: 追記するトラックの NWA を問い合わせる（READ TRACK INFORMATION）
    C->>T: allocate（メタデータ用）
    C->>D: 新しい内容を追記（NWA の位置へ LBA の昇順）
    C->>D: 追記するトラックの NWA を問い合わせる（READ TRACK INFORMATION。Allocation Extent Descriptor が要るときだけ）
    C->>T: allocate（メタデータ用。Allocation Extent Descriptor が要るときだけ）
    C->>D: 新しい Allocation Extent Descriptor を追記し、既存のものを上書き（伸ばしたときだけ）
    C->>D: Metadata File・Mirror の File Entry を上書き（伸ばしたときだけ）
    C->>D: 切り替える File Entry の ECC ブロックを上書き
    C->>T: refresh（成功・失敗のどちらでも）
```

- Unallocated Space Bitmap と Metadata Bitmap は書かない。書き込み済みのブロックは空きに戻さない
- ディレクトリの内容は、変わったブロックだけを新しい位置へ書き、その File Entry の Allocation Descriptor を直して上書きで切り替える（一部の置き換え）。変わらないブロックは今の位置のまま指す。消したエントリの FID は取り除かずに Deleted ビットを立て（ICB を 0、名前の圧縮 ID を 254・255）、足したエントリの FID は末尾に足す。取り除くと後ろの FID がずれ、後ろのブロックがすべて変わるためである。全体を書き直す条件は functional-design-udf-tree.md「MetadataCommitter」が定める。BD-RE も同じ書き方にする
- 1 回の記録が上書きする ECC ブロックの数は `n + (伸ばしたとき 2 + 連鎖の AED の数)` である（マウントの最初の記録は、LVID の Open の 1 と、復旧した中身の ECC ブロックの数を加える）。n は切り替える File Entry を含む異なる ECC ブロックの数、伸ばしたときの 2 は Metadata File と Mirror の File Entry、作り直す回は、さらに 1（作り直す側の File Entry。正とする側も書き直したときは 2）が加わる。連鎖の AED の数は、記録の前から Metadata File の Allocation Extent Descriptor の連鎖にある AED の数（伸ばすたびに書き直す。新しく足す AED は追記であり数えない）。LVID の Close では Free Space Table を書き換えない
- 使い切ったトラックにある File Entry の上書きも、コピーが開いたトラックに記録されるので、上書き用の空きを予約しない。上書きがドライブの都合で失敗したときは次の表のとおり扱う

| 手順 | 失敗したとき |
|---|---|
| 復旧した中身の上書き | `Error` を返す。書けなかったものは残り、次の記録で書く |
| LVID Open・追記 | `Error` を返す。次の記録はできる。Open を書けていなければ、次の記録で書く |
| File Entry の作り直し | `Error` を返す。次の記録で作り直す |
| Allocation Extent Descriptor の追記と上書き、Metadata File・Mirror の File Entry の上書き | 記録を止める |
| 切り替え | 記録を止める |
| LVID Close（アンマウント） | WARNING を出す。LVID は Open のまま残る |

### BD-RE

Metadata File に足す範囲は、次の順で取る。1 回の記録で要る分をすべて取ってから、まとめて 1 回で伸ばす。空きが離れていて多く置くときに、空きを残したまま伸ばす分は、512 ブロックずつではなく、要る分を 1 つの続いた場所から 1・2 と同じ順に探して取り、3 は行わない（functional-design-udf-tree.md「MetadataCommitter」）。4 と 5 はどちらでも同じである。

1. 512 ブロック（1 MiB）ずつ、直前の extent のすぐ後ろ。続けて足した分は Allocation Descriptor を増やさず長さを増やす。1 個の長さの上限は 2^30 − 1 バイトなので、1 GiB に達する直前で次の Allocation Descriptor に分ける
2. 続く領域が使えないときは、データの範囲、その前の順に、連続した 512 ブロックの空きを取り、Allocation Descriptor を足す
3. 連続した 512 ブロックがどこにも無く、Metadata File の空きも無ければ、空いている ECC ブロックをディスク全体から 16 個まで集め、続く範囲ごとに Allocation Descriptor を足す。Alignment Unit Size が 32 ブロックを超えるディスクでは集めない
4. Extended File Entry に Allocation Descriptor が入らなくなったら、Allocation Extent Descriptor に続ける（1 つに入りきらなければ複数）。AED は、データの範囲、取れなければその前から割り当てた ECC ブロックの先頭に置き、Mirror の Extended File Entry も同じ AED を指す。AED と Extended File Entry の最後の 1 枠は継続のために空けておく
5. 伸ばした Metadata Bitmap が Metadata Bitmap File の今の領域に入らなければ、データの範囲、取れなければその前に新しい場所を割り当てて写し変え、切り替えた後に古い表のブロックを空きに戻す

伸ばすときは Metadata File、Mirror の順に Extended File Entry を更新する。Metadata File と Mirror の Extended File Entry は、読めるほう（両方読めれば Metadata File）を正とし、もう一方が読めないか、Allocation Descriptor が指す区間が違えば、マウントして最初の記録で LVID を Open にした後に正とする側から作り直す。新しい領域はゼロで書かず、使うブロックだけを記録する。未記録のクラスタはすべてゼロで読める。

ファイルデータは、メタデータの記録の前に、まったく使われていない ECC ブロックか、書くファイルが全体を予約した（種別 1 の）ECC ブロックへ書いて`SYNCHRONIZE CACHE`する。`SYNCHRONIZE CACHE`が失敗したら、書いたものをすべて同じ位置に書き直す（functional-design-fs.md「Flusher」）。その内容を読むものとして指すバージョンは無いので、途中で止まっても前のバージョンは壊れない。

メタデータは次の順で記録し、各段階で記録できたことを確かめる（書き込みの共通の手順）。

1. LVID を Open にする（マウントの最初の記録だけ）。Metadata Partition の空きが足りないか、空きが離れていて多く置くときは、続けて Metadata File を伸ばす
2. 書き直すディレクトリの内容のうち File Entry に収まらないものの、置き換えるブロック（「BD-R」→「メタデータの記録の順序と止まり方」の一部の置き換え）と、ディレクトリとファイルの Allocation Extent Descriptor と、新しく作るファイル・ディレクトリの File Entry を、まったく使われていない ECC ブロックへ書く。続けて書いて、記録できたことを最後にまとめて確かめる。使っている ECC ブロックの中の空いているブロック（隙間）が多いときは、その空いたブロックに入れて、4 で書く（functional-design-udf-tree.md「MetadataCommitter」の「使っている ECC ブロックの空いたブロックに入れる」）。作る File Entry は 4 で親を切り替えるまでどの File Identifier Descriptor からも指されない
3. Metadata Bitmap を書く。2 と 4 で新しく使うブロックを使用中にする。Unallocated Space Bitmap を書き、前の記録の後に書いたファイルデータのブロックを使用中にする
4. 使っている ECC ブロックを、全体を同じ位置に上書きする。空いたブロックに新しいメタデータだけを入れる ECC ブロックを先に、書き直すディレクトリとファイルの File Entry がある ECC ブロックを後に書く。File Entry は新しい内容へ向け、ECC ブロックごとに、ここで切り替わる。File Entry が指す新しいメタデータは、同じ ECC ブロックにあるか、先に書き終えている。
   File Entry の位置は変えないので、子ディレクトリの親を指す File Identifier Descriptor は変わらず、変わっていないディレクトリは書き直さない。
   異なるディレクトリ間の移動は、移動先のディレクトリを含む ECC ブロックを先に切り替える。移動先が新しく作るディレクトリなら、それを木に入れるディレクトリの File Entry がある ECC ブロックを先に切り替える。止まったときに、移動したものが移動元と移動先のどちらかにあるようにするためである
5. Metadata Bitmap と Unallocated Space Bitmap を書く。置き換えた古い内容・Allocation Extent Descriptor・ファイルデータのブロックと、消したファイル・ディレクトリの File Entry・Allocation Extent Descriptor・内容・ファイルデータのブロックを空きにする

アンマウントで LVID を Close にするときは、最後の記録の時点の Free Space Table、Size Table、Next UniqueID、ファイル数、ディレクトリ数を入れる。

3 を 4 の前、5 を 4 の後に置くのは、どの時点で止まっても、参照されているブロックが Space Bitmap の上で使用中になっているようにするためである。
食い違いは、使用中だが参照されていないブロックが残る向きにだけ起きる。残ったブロックは、ホスト側ジャーナルが残っていれば、次の読み書きできるマウントで空きに戻す（functional-design-journal.md「空きに戻す候補」）。
Tag Serial Number は 0 にする。

各書き込みは、失敗したら同じ位置に記録し直し、記録し直しも失敗したら読み直して確かめる（functional-design-udf-tree.md「MetadataCommitter」の書き込みの共通の手順）。
それでも書けていないときの扱いは、手順ごとに次の図のとおりにする。

```mermaid
flowchart TD
  s1["1. LVID を Open にする（最初の記録だけ）"] -- 書けていない --> e1(["Error を返す。ツリーは変わっていないので、次の記録はできる"])
  s1 --> x["Metadata File を伸ばす（要るときだけ）"]
  x -- 割り当てられない --> e1
  x -- 書けていない --> e4
  x --> s2["2. 書き直すディレクトリの新しい内容と Allocation Extent Descriptor を、まったく使われていない ECC ブロックへ続けて書く"]
  s2 -- まったく使われていない ECC ブロックに書けていない --> e2(["割り当てたブロックを空きに戻して Error を返す。LVID は Open のまま。次の記録はできる"])
  s2 --> s3["3. Metadata Bitmap と Unallocated Space Bitmap を書き、新しく使うブロックとファイルデータのブロックを使用中にする"]
  s3 -- 書けていない --> e2
  s3 --> s4["4. 使っている ECC ブロックを、同じ位置で上書きする（空いたブロックに入れる新しいメタデータと、ディレクトリとファイルの File Entry）"]
  s4 -- 書けていない --> e4(["記録を止める。ERROR のログを残し、LVID は Open のまま Error を返す。そのマウントでは以後記録しない"])
  s4 --> s5["5. Metadata Bitmap と Unallocated Space Bitmap を書き、古いブロックを空きにする"]
  s5 -- 書けていない --> w(["WARNING を出して成功を返す。後の記録が成功しなければ、アンマウントで Close にしない"])
  s5 --> ok(["成功"])
```

Metadata File を伸ばす途中に書けなかったときは、伸びたかどうかが決まらないので、4 と同じく記録を止める。

#### 書き換えの回数の目標

同じ ECC ブロックの書き換えは、2,000 回程度に収めることを設計の目標値にする。
超えた ECC ブロックは、メタデータの記録（Streaming・VNR を 0 にした書き込み）でドライブが Spare Area へ記録する。少数なら問題にならないが、多数になると Spare Area を使い切り、書き込みがエラーになる。
そのため、Spare Area の消費（おおよそ「メタデータを書き換えた ECC ブロックの総回数 ÷ 2,000」）が Spare Area の大きさに対して十分に小さくなるようにする。

同じ位置に書き換える ECC ブロックは次のとおりである（ルートのファイル 1 つを書き続けた場合の回数）。

| 場所 | 記録 1 回あたり |
|---|---|
| LVID | 0（書き込みをしたマウント 1 回あたり 2） |
| Metadata Bitmap | 2 |
| Unallocated Space Bitmap | 1 |
| ディレクトリの File Entry | 1 |
| 隙間に新しいメタデータを入れる ECC ブロック | 多くて 1 |

書き換えの回数は、次で抑える。

- LVID は記録のたびに書かない（「LVID を書く時点」）
- 記録の契機を `flush_interval`・`dirty_limit`・空きのための書き出し・アンマウントに限り、まとめて記録する。空きのための書き出しは、断ったときか、使える空きの残りが 256 MiB より少なく、記録すると空く場所が 16 MiB 以上あるときだけ行う（functional-design-fs.md「SpaceAccount」）

ファイルデータはデータの範囲から割り当て、空きが尽きたらメタデータの範囲の後ろ側から割り当てる。メタデータは前から、データは後ろから使うので、メタデータの範囲を最後まで無駄なく使える。空き容量にはメタデータの範囲の未使用分を含める。
