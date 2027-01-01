# 開発ガイドライン (Development Guidelines)

本書は rurifs を実装する人が**日々従う規約と手順**を定める。

他文書との境界は次のとおり。

| 文書 | 扱う範囲 | 本書との境界 |
|------|---------|-------------|
| [architecture.md](architecture.md) | 技術選定、品質ゲートの**水準**、ツールの構成方針 | 本書は**書き方**を定める。「例外を使わない」「認知的複雑度 15」を決めたのは同書、「ではどう書くか」が本書 |
| [repository-structure.md](repository-structure.md) | ファイル・ディレクトリの配置と命名 | 本書は**識別子**の命名を定める。ファイル名は同書 |
| [functional-design.md](functional-design.md) | クラスの責務とインターフェース | 本書は個々のクラスに言及しない。共通して守る書き方のみ |
| [glossary.md](glossary.md) | ドメイン用語の定義 | 識別子に使う語は同書に従う。用語そのものの定義は同書 |

## 技術的根拠の置き場所

**同じ技術的根拠（外部資料の引用・数値・条件式・規範）を、複数の設計文書に
書かない。** 1 箇所を正本と決め、他の文書からは節見出しの名前で参照する。

複数箇所に同じ内容があると、1 箇所を直しても残りが古いまま残る。この食い違いは、
文書を通読しても見つからない（離れた 2 箇所を同時に突き合わせられないため）。
見つかるのは `grep` を実行したときだけで、たいていは次のレビューまで残る。

正本をどこに置くかは、その根拠が支えている決定がどの文書にあるかで決める。
技術選定の理由は `architecture.md`、機能の挙動を決めている根拠は
`functional-design.md`、書き方の規約は本書が正本になる。
実機ドライブの挙動差の観測記録（どのドライブで何を観測したか）は
[architecture.md](architecture.md)「実機ドライブとの差異の記録」に置く。

根拠を書くときは次に従う。

- **外部資料で確かめたことは、確かめた内容を文で書く。** 資料名・節番号の典拠を添えない。
  読み手が資料を開けるとは限らず、番号だけでは何も伝わらないため。`unversioned/` 配下への
  パスも書かない（CLAUDE.md「外部資料と参考実装の扱い」）

  ```
  ✅ Reserve VDS は Main VDS と同等の内容を持つため、Main に欠けたものは Reserve から得られる
  ❌ Reserve VDS へ切り替える（ECMA-167 3/8.4.2.2）
  ```

- **UDF 2.60 で確かめたことを 2.50（BD-RE）に当てはめるときは、2.50 にも同じ規定があることを確かめる。**
  2.60 は 2.50 に Pseudo Overwrite を足した版だが、それ以外の規定にも小さな差分がありうる

- **外部システムの挙動を根拠として書くときは、観測した範囲を超えて、いつでも成り立つと言い切らない。**
  そうした主張は、後から反証されるまで誤りとして残り、反証のたびに記述の修正が生じる。
  設計文書には、観測手順（何を実行したか、どの一次資料のどこを読んだか）と観測結果（何が起きたか）を
  文で書く。OS・カーネル・ライブラリの版は設計文書に書かない。版を書くと、その版が正しいか、
  今の環境と同じかを確かめ直す往復が生じるため。観測した環境の版は、その作業の `.steering/` に記録する

  ```
  ❌ 「{ライブラリ}は、Y をしない」（どの環境・どの使い方でもそうだと言い切っている）
  ✅ 「{何をしたか}と、Y は起きなかった（一次資料: {ファイル} の {関数}）」（試した範囲だけを書いている）
  ```

  設計上どうしても一般則が必要な場合は、事実としてではなく**前提**として書き、
  その前提が崩れたときに壊れる箇所を併記する

## 設計文書を分割するとき

見出しブロックを別のファイルへ移すと、次の 3 方向の参照が指す先を失う。本文を通読しても
壊れた参照は壊れて見えないため、分割の直後に `grep` で洗い出す。

| 方向 | 壊れる参照の例 | 探し方 |
|------|---------------|--------|
| 親文書 → 移した節 | 同じファイルの中のアンカー `](#見出し)`、「後述『節名』」 | 親文書の中で、移した見出し名と `](#` を検索する |
| 移した節 → 親文書・ほかの文書 | 「前掲」「前述」「後述」「本書『節名』」、`](#見出し)` | 移した範囲の中で、これらの語と `](#` を検索する |
| 外部 → 移した節 | ほかの設計文書・`tests/` のコメントからの「`移動元のファイル名`『節名』」、番号帯（`TU-XX`）での参照 | リポジトリ全体で、移動元のファイル名と、移した見出し名・番号帯を検索する |

見つけた参照は、移動先のファイル名を含む形（例: `test-specification-xxx.md`「節名」）に書き換える。
「前掲」「後述」のような同じファイルの中でしか成り立たない語は、ファイル名を含む表記に置き換える。

## 規約の強制手段

本書の規約は、**誰が守らせるか**によって 3 段階に分かれる。

| 段階 | 強制手段 | 違反したとき | 該当する規約 |
|------|---------|------------|------------|
| 機械が強制 | clang-tidy (`WarningsAsErrors: '*'`) | **ビルドが失敗する** | 識別子の綴り、認知的複雑度、`[[nodiscard]]` の破棄 |
| 機械が強制 | clang-format | **pre-commit フックが失敗する** | 整形 |
| 機械が検出 | sanitizer / 構造カバレッジ / テスト | テストの実行が失敗する | メモリ安全性、データ競合、未検証コード |
| 機械が検出 | テスト追跡性ゲート | ゲートが終了コード 1 を返す | テスト ID コメントの形、テスト仕様書の行とテストの対応 |
| 人間が確認 | コードレビュー | 指摘して修正 | 名前の適切さ、コメントの内容、責務の分離 |

clang-tidy が「ビルドが失敗する」なのは、ビルドに統合して実行しているためである
（方式と実行方法は [architecture.md](architecture.md)「静的解析・コード品質」）。

**機械が強制できる規約は、機械に強制させる。** 人間のレビューは、
機械が判断できないことだけに使う。本書で「レビュー観点」としているものは、
自動化を諦めた結果ではなく、**機械には判定できない**か**自動化すると誤検知が実装を歪める**
と判断したものである。

---

## 命名規則

### 一覧

| 対象 | 規則 | 例 |
|------|------|-----|
| 名前空間 | `lower_case` | `rurifs` / `rurifs::detail` |
| クラス・構造体 | `PascalCase` | `VolumeProbe` / `SenseData` |
| 列挙型 | `PascalCase` | `ErrorCode` |
| 列挙子 | `k` + `PascalCase` | `kUnsupportedFormat` |
| 関数・メソッド | `snake_case` | `verify_tag()` / `read10()` |
| 変数・引数 | `snake_case` | `chunk_bytes` |
| 非公開メンバ変数 | `snake_case_`（末尾アンダースコア） | `storage_` / `stats_` |
| 公開メンバ変数 | `snake_case`（末尾アンダースコアを付けない） | `Statistics::commands_issued` |
| 定数 (`constexpr` / `const` の静的変数) | `k` + `PascalCase` | `kSectorSize` |
| テンプレート型パラメータ | `PascalCase` | `T` / `Handler` |

**名前空間は単一の `rurifs` とする。** レイヤーはディレクトリと `#include` のパスで表し、
`rurifs::udf` のようなレイヤーごとの入れ子を作らない
（理由は [repository-structure.md](repository-structure.md)「ディレクトリと名前空間の対応」）。
入れ子にしてよいのは `rurifs::detail` のような**役割による区分**だけである。

**真偽値を返す関数・保持する変数**は `is_` / `has_` / `should_` / `can_` で始める。

```cpp
[[nodiscard]] bool has_value() const noexcept;
[[nodiscard]] bool is_recorded(Lba lba) const noexcept;
bool should_retry = false;
```

### clang-tidy による強制

上記のうち綴りに関する規則は `readability-identifier-naming` で強制する。
ルート `.clang-tidy` の `CheckOptions` に以下を加える。

```yaml
CheckOptions:
  readability-identifier-naming.NamespaceCase: lower_case
  readability-identifier-naming.ClassCase: CamelCase
  readability-identifier-naming.StructCase: CamelCase
  readability-identifier-naming.EnumCase: CamelCase
  readability-identifier-naming.EnumConstantCase: CamelCase
  readability-identifier-naming.EnumConstantPrefix: k
  readability-identifier-naming.FunctionCase: lower_case
  readability-identifier-naming.VariableCase: lower_case
  readability-identifier-naming.ParameterCase: lower_case
  readability-identifier-naming.PublicMemberCase: lower_case
  readability-identifier-naming.PrivateMemberCase: lower_case
  readability-identifier-naming.PrivateMemberSuffix: _
  readability-identifier-naming.ProtectedMemberCase: lower_case
  readability-identifier-naming.ProtectedMemberSuffix: _
  readability-identifier-naming.ConstexprVariableCase: CamelCase
  readability-identifier-naming.ConstexprVariablePrefix: k
  readability-identifier-naming.GlobalConstantCase: CamelCase
  readability-identifier-naming.GlobalConstantPrefix: k
  readability-identifier-naming.ClassConstantCase: CamelCase
  readability-identifier-naming.ClassConstantPrefix: k
  readability-identifier-naming.TypeTemplateParameterCase: CamelCase
```

`CheckOptions` の書式の制約は [architecture.md](architecture.md)「認知的複雑度」の
注記のとおり（マップ形式。リスト形式と混在させられない）。

`readability-identifier-naming` は Google Test のマクロが生成する
`VolumeProbeTest_ParsesAvdp_Test` のような名前を誤検知するため、
`tests/.clang-tidy` で無効化してある。テストコードで無効化しているチェックの
全体像は [architecture.md](architecture.md)「ディレクトリ単位の無効化」にある。

ヘッダに出た指摘に適用される `.clang-tidy` は、コンパイル中の翻訳単位 (`.cpp`) の
位置で決まる（[architecture.md](architecture.md)「実行方法」）。ヘッダの指摘を
抑制したい場合にヘッダの隣へ `.clang-tidy` を置いても効かない。

### 機械に強制させないもの

| 対象 | 扱い | 理由 |
|------|------|------|
| 型エイリアス | **レビュー観点**。原則 `PascalCase`（`using DescriptorPtr = std::unique_ptr<Descriptor>`） | 標準ライブラリの型を模した型では標準の綴りに合わせる必要がある。`TypeAliasCase` を強制すると `Result<T>::value_type` が違反になり、`NOLINT` を撒くことになる |
| `is_` / `has_` などの接頭辞 | レビュー観点 | 戻り値の型からは意味を判定できない |
| 名前が内容を表しているか | レビュー観点 | 機械には判定できない、本質的にレビューの仕事 |

**標準ライブラリの型を模した型は、標準の綴りに合わせる。**
`Result<T>` の `has_value()` / `value_type` / `explicit operator bool` は `std::expected` に揃えたものであり、
本書の命名規則（`snake_case` の関数、`has_` 接頭辞）にも適合している。
利用者が `std::expected` の知識をそのまま使えることを、綴りの一貫性より優先する。

### 名前の選び方

- **ドメイン用語は [glossary.md](glossary.md) の語をそのまま使う**。
  規格が定めた語（`AnchorVolumeDescriptorPointer`、`LogicalVolumeIntegrityDescriptor`）は略さない
- 規格の略語は大文字を続けず `PascalCase` に落とす（`Avdp` ではなく文脈に応じて
  `AnchorDescriptor`、`Lba` は 3 文字までの略語として許容）
- 単位を持つ値は名前に単位を入れる（`chunk_bytes`、`timeout_ms`）。
  `size` や `count` だけの名前は、何を数えているか分からないため避ける

---

## コーディング規約

### 整形

clang-format が全てを決める（`BasedOnStyle: Google` / `IndentWidth: 2` / `ColumnLimit: 100`）。
**整形について議論しない。** ソースは UTF-8 (BOM なし) で保存する。

### 戻り値型

**前置戻り値型で書く。** 後置戻り値型 (`auto f() -> T`) は、戻り値の型が
引数に依存する場合（`decltype` を要する場合）に限る。

```cpp
// ✅ 宣言の先頭に戻り値の型がある
[[nodiscard]] Result<VolumeLayout> probe(DeviceSession& session);

// ❌ 引数リストを読み飛ばさないと戻り値が分からない
[[nodiscard]] auto probe(DeviceSession& session) -> Result<VolumeLayout>;
```

ヘッダは**宣言を並べて読む**ものであり、知りたいのは多くの場合「何が返るか」である。
先頭に型があれば縦に並べたときそこだけを追える。`modernize-use-trailing-return-type` は
この方針のため無効化してある（[architecture.md](architecture.md)）。

### const 正確性

- メンバ関数は状態を変えないなら `const`
- 引数は「所有権を渡さないなら `const T&`、渡すなら値渡し + `std::move`」
- ローカル変数も、再代入しないなら `const` を付ける。
  再代入されないことが読んだ瞬間に分かるほうが、行数の節約より価値がある

### `auto` を使ってよい場面

`auto` の可否は「型名の綴りが読み手に必要か」で決める。**次の 4 つに限って使う。**

| # | 場面 | 例 |
|---|------|-----|
| 1 | 右辺に型名が現れている | `auto reader = ByteReader{raw};`<br>`auto device = std::make_unique<ImageOpticalDevice>(path);` |
| 2 | 型名を書けない、または書くと壊れる | ラムダ、イテレータ、テンプレート依存型、構造化束縛 |
| 3 | `Result<T>` と、そこから `value_or_null()` で取り出したポインタを受ける | `auto raw = reader.bytes(2);` → `const auto* slice = raw.value_or_null();` |
| 4 | 受けた値を、そのまま別の関数へ渡すだけ | `auto raw = store.bytes(chunk);` → `return parse(raw);` |

```cpp
// ✅ 3: 直後の value_or_null() と error_if_failed() で Result であることが確定する。
//       中身の T は、続く layout-> の使用箇所で明らかになる
auto result = probe.run(session);
const auto* layout = result.value_or_null();
if (layout == nullptr) { return *result.error_if_failed(); }

// ❌ 型も意味も読み取れない。戻り値に対して型固有の操作を続ける場合は型を書く
auto n = compute();
```

**3 が `Result<T>` に限られる理由**: `Result` は本プロジェクトの全レイヤーで
戻り値の形が統一されており、`value_or_null()` で受けて `== nullptr` を検査する定型
（後述「`Result` から取り出す」）が直後に必ず現れる。読み手は型名を読まなくても、
そこにあるのが `Result` だと分かる。この保証がない型に同じ理屈は使えない。

ただし `T` に対して込み入った操作を続ける場合は、`Result<VolumeLayout>` と書く。
`layout->partition_start` 程度のフィールド参照であれば `auto` のままでよい。

**型を明記するのは次の場合**:

- 整数の**幅と符号が意味を持つ**とき（`std::uint32_t block_count = …`）。
  オンディスク構造の解析ではこれが常に該当する
- 呼び出し名から型が推測できず、かつその型固有の操作を続けて行うとき

### 参照で受けるか、値で受けるか

```cpp
// ✅ Descriptor::tag() は const DescriptorTag& を返す。参照で束縛してコピーを避ける
const DescriptorTag& tag = descriptor.tag();

// ✅ span は値で返る軽量なビュー。値で受ける（ポインタ + 長さのコピーで済む）
std::span<const PartitionEntry> entries = mapper.entries();

// ❌ 値を返す関数を参照で受ける。寿命延長された一時オブジェクトを指すだけで
//    コピーは減らない。型名を書けば、値型に & を付けていることが目に見える
const std::span<const PartitionEntry>& entries = mapper.entries();

// ❌ 同じ誤り。ただし値型に & を付けたことが型名に隠れて見えず、
//    読み手には「重いものを参照している」と映る
const auto& entries = mapper.entries();
```

**❌ の 2 つ目だけ `auto` を残しているのは、`const auto&` と書くこと自体が
戒めの対象だからである。** 1 つ目は誤りが目に見えるので、書いた本人が気づける。
2 つ目は気づけない。レビューで探すべきなのはこちらであり、
`auto` を外すと何を探せばよいのか分からなくなる。

ここで型名を書いているのは前節の規則どおりの帰結である。`mapper.entries()` /
`descriptor.tag()` の呼び出しからは型が読み取れず、受けた変数に対して型固有の操作
（範囲 for、添字、`tag.location` の参照）を続けるためである。

**値と参照のどちらで受けるかが問題になる場面では、`auto` を使わない。**
`auto` はまさにその区別を読み手から隠す。`const auto&` と書けば、
読み手は参照を返す重いものだと推測するが、実際には一時オブジェクトかもしれない。

`std::span` / `std::string_view` などのビュー型は**値で受ける**。
本プロジェクトのアクセサは `std::span` を返すものが多く、`const&` で受ける
対象は実際にはほとんどない。付ける前に、その関数が本当に参照を返しているか確かめる。

### 所有権とメモリ管理

| 場面 | 使うもの |
|------|---------|
| 単独所有 | `std::unique_ptr<T>` |
| 共有所有 | `std::shared_ptr<const T>`。**持ち主が複数あり、最後に手放すのがどれかを決められないときに限る**。例外は、読み込みの完了を待つスレッドが共有する状態（`PendingRead`）だけで、`const` を付けず、`BlockCache` のロックの下で書き換える |
| 所有しない参照 | 参照 `T&` / `std::span<T>` / 生ポインタ（null を取りうる場合のみ）。コンストラクタで受けた依存は参照メンバとして持つ |
| 連続バイト列 | `std::span<const std::byte>`。ポインタ + 長さの組を引き回さない |

- **`new` / `delete` / `malloc` / `free` を書かない。** `std::make_unique` を使う
- 生ポインタは**非所有**を意味する。所有する生ポインタをメンバに持たない
- OS リソース（fd、mmap、`fuse_session`）は必ず RAII 型で包む。
  `ScsiOpticalDevice`（fd をデストラクタで閉じる）がその例であり、新しい OS リソースを扱うときも同じ形にする

### エラーハンドリング

**通常のエラー経路に例外を使わない**（[architecture.md](architecture.md) A-2）。`Result<T>` を返す。

```cpp
// ✅ 早期 return で平坦に保つ
Result<DescriptorTag> DescriptorFactory::verify_tag(std::span<const std::byte> raw,
                                                    Lba expected_lba) {
  if (raw.size() < kTagSize) {
    return Error{.code = ErrorCode::kTruncatedDescriptor, .detail = "tag size"};
  }
  Result<DescriptorTag> tag = read_tag(raw);
  const DescriptorTag* parsed = tag.value_or_null();
  if (parsed == nullptr) {
    return *tag.error_if_failed();       // そのまま伝播させる
  }
  if (parsed->location != expected_lba) {
    return Error{.code = ErrorCode::kTagLocationMismatch, .lba = expected_lba};
  }
  return *parsed;
}
```

**規則**:

- 呼び出し側は値を指すポインタを受け、`nullptr` を検査してから伝播するか、
  その場で処理する。**握り潰さない**（次節「`Result` から取り出す」）
- `Result<T>` はクラス単位で `[[nodiscard]]`。意図的に捨てるときだけ
  `static_cast<void>(...)` と書く。書いた本人が意図を示す唯一の手段であり、
  レビューで検出できる形にするため
- `Error` に errno を入れない。errno への変換は `src/fuse/errno_map.cpp` だけが行う
- `throw` を書かない。`std::bad_alloc` のみ送出されうるものとし、捕捉せず
  プロセス終了を許容する。**`catch (...)` で握り潰さない**
- FUSE ハンドラは C 境界、rurifs が作るスレッドはスレッド境界であり、
  例外が漏れるとプロセスが落ちる。この 2 箇所は特に注意する

### `Result` から取り出す

`Result<T>` から取り出すメンバは 2 つある。どちらも**事前条件を持たない**。
`Result` がどちらの状態にあっても戻り値が決まる。

| メンバ | 値を保持しているとき | エラーを保持しているとき |
|--------|--------------------|----------------------|
| `value_or_null()` | 値を指すポインタ | `nullptr` |
| `error_if_failed()` | `nullptr` | `Error` を指すポインタ |

**ポインタを名前の付いた変数で受け、`== nullptr` と明示的に比較する。**

```cpp
Result<std::span<const std::byte>> raw = reader.bytes(2);
const std::span<const std::byte>* slice = raw.value_or_null();
if (slice == nullptr) {
  return *raw.error_if_failed();
}
return assemble_little_endian(*slice);
```

`if (slice)` と書かないのは、`readability-implicit-bool-conversion` が
これを弾くためである。ポインタの真偽値化は `nullptr` との比較として書く。

#### `Result<void>` には `error_if_failed()` しかない

値を持たないため、受けるポインタは 1 つだけである。
この形には検査を経ていない間接参照が無い。

```cpp
const Result<void> opened = device.open(path, exclusive);
const Error* failure = opened.error_if_failed();
if (failure != nullptr) {
  return *failure;
}
```

1 つの関数で 2 回以上検査する場合は、**検査する対象で変数名を分ける**
（descriptor の見出しを読んだ後なら `header`、表を読んだ後なら `tables` など）。
同じ名前を同じ関数の中で 2 度は宣言できず、`failure` を使い回すこともできない。

#### 値を先に検査する

**`value_or_null()` を先に検査する。**エラーを先に検査すると、
検査を経ていない間接参照が値を使う回数だけ増える。

```cpp
// ❌ エラーを先に検査する
const Error* error = raw.error_if_failed();
if (error != nullptr) {
  return *error;                  // 検査済み
}
const auto* slice = raw.value_or_null();
use(*slice);                      // 未検査
use_again(*slice);                // 未検査。値を使うたびに増える

// ✅ 値を先に検査する
const auto* slice = raw.value_or_null();
if (slice == nullptr) {
  return *raw.error_if_failed();  // 未検査。ここ 1 箇所に固定される
}
use(*slice);                      // 検査済み
use_again(*slice);                // 検査済み
```

#### 検査を経ていない間接参照が 1 件残る

上の `*raw.error_if_failed()` は、`slice == nullptr` が真であれば必ず非 null だが、
型はそれを知らない。`Result` は `nullptr` を返しうる 2 つの見え方に分かれており、
「どちらか一方だけが非 null」という関係を型が表現していないためである。

これを消そうとすると到達できない分岐を書くことになり、構造カバレッジ 100% の
ゲートを通らなくなる。**1 件残す。**そのうえで、上の書き方によって
**残る位置を「値が `nullptr` だと分かった直後」に固定する。**

**この誤りは静的解析では検出できない。**`clang-analyzer-*` を有効にした状態で
検査を省いた間接参照を書いても診断は 0 件だった（実測で確認）。
`std::get_if` を経由した経路を追えないためである。書き方で担保する。

#### 失敗しても `return` しない場合

戻り値を差し替える場合も同じ形にする。この形には検査を経ていない間接参照が無い。

```cpp
const T* value = result.value_or_null();
if (value == nullptr) {
  return fallback;
}
return *value;
```

#### 書いてはならない形

| 形 | 理由 |
|----|------|
| `if (const T* value = result.value_or_null())` | 条件の中で束縛しない。`==` との区別が付きづらい。宣言と検査は別の文に分ける |
| 検査と `return` をまとめたマクロ | 複数の文を 1 つの名前にまとめると、その裏に `return` が隠れ、読んだだけでは関数を抜けるかどうかが分からない |
| `use(*f().value_or_null())` | 一時オブジェクトに対する呼び出しは `= delete` されておりコンパイルが通らない。返るのは一時オブジェクトの内部を指すポインタであり、文末で無効になる |

**行数が減ることを、書き方を選ぶ根拠にしない。**

### 事前条件を作らない書き方

**`src/` と `include/` に `assert` を書かない。事前条件を持つ API を作らない**
（[architecture.md](architecture.md) A-22）。

事前条件は「呼び方を誤れば異常終了する」という規約であり、守られたかどうかを
型では確かめられない。検査を書いても、誤りが見つかるのはその経路を通るテストを
書いたときだけである。**誤った呼び方そのものを書けなくする**ほうを選ぶ。

| 状況 | 書き方 |
|------|-------|
| 答えが無い場合がある | 戻り値の型でそれを表す（`const T*` を返し、無ければ `nullptr`） |
| 呼ぶ順序に決まりがある | 状態ごとに別の型を返す（RAII のスコープ型など） |
| 一時オブジェクトに対して呼ばれると壊れる | 右辺値修飾のオーバーロードを `= delete` する |
| **実行時に起こりうる失敗**（ディスクの内容が壊れている、I/O エラー） | `Result<T>` |

実例が 2 つある。

- `Result` の取り出し系メンバは全域関数である。`value_or_null()` と
  `error_if_failed()` はどちらの状態に対しても戻り値が決まる（前述「`Result` から取り出す」）
- `JsonWriter` は開いたスコープを `ObjectScope` / `ArrayScope` として返す。
  閉じ方の取り違え、配列へのキー付け、オブジェクトへの裸値の書き込みは、
  いずれも実行時の検査ではなくコンパイルエラーになる

**ディスクから読んだ値を検査しないという意味ではない。** ディスクの内容は
信頼できない入力であり、検証は必ず行う。ただし失敗を異常終了で表さず、
`Result` で返す。壊れたディスクを挿しただけでプロセスが落ちることを避けるためである。

**戻り値の型で表せない不変条件は、コードに検査として残さない。** 不変条件が
成り立つのは値の作られ方によるものであり、崩せる書き方が残っているなら、
検査を足すのではなく崩せないように型か API を直す。

> `tests/support/` の生成器には `assert` が残っている。生成器は自身が組み立てた
> データを扱うため、扱いを本節と分けている。`src/` `include/` の規約はここに及ばない。

### 型の制約は `static_assert` で表明する

前節の `= delete` と RAII のスコープ型は「誤った呼び方を書けなくする」手段である。
書けなくなっていることは、**型を定義した側が `static_assert` で表明する。**
`= delete` を外す、メンバを足すといった変更で制約が崩れたとき、
その型の翻訳単位のビルドが止まる。

**置き場所は、型を定義したモジュールの実装ファイル（`src/` の `.cpp`）の無名名前空間である。**
検証に使うコンセプトを公開ヘッダに出さないためである。
テンプレート引数に依存する制約（`result.hpp` の `T` の `noexcept` ムーブなど）だけは、
その型の定義と同じヘッダに置く。`tests/` には置かない。
型の制約は型を定義した側が表明するものであり、観点から書くテストではない。
実例は `src/common/result.cpp`（`Result` の右辺値修飾オーバーロード）と
`src/dump/json_writer.cpp`（スコープ型の API とコピー・ムーブ禁止）にある。

**requires 式には具体型を直接書かず、テンプレート引数を取るコンセプトを経由する。**
具体型を直接書くと名前探索がその場で走り、メンバが無い時点でコンパイルエラーになる。
「呼べない」と判定される前に落ちるため、検証にならない。

```cpp
template <typename R>
concept ValueOrNullOnRvalue = requires(R& result) { std::move(result).value_or_null(); };

static_assert(!ValueOrNullOnRvalue<Result<int>>, "右辺値に value_or_null() は無い");
static_assert(ValueOrNullOnLvalue<Result<int>>, "左辺値には value_or_null() がある");
```

**成り立つ側も併せて書く。** 綴りを誤ったコンセプトはどの型に対しても偽になり、
`!` を付けた `static_assert` だけでは常に通ってしまう。

**テスト ID もテスト仕様書の行も持たない。** 実行時のテストケースではないため
`ctest` の件数には現れず、構造カバレッジにも影響しない。
何を守るかは機能設計書（`= delete` する理由、スコープ型がコピーもムーブも
できない理由）が持つ。コードに WHY を書かない（後述「コメント」）。
`static_assert` のメッセージ文字列はビルドが止まったときに読む文であり、コメントではない。
一覧は持たず、`grep -rn 'static_assert' src/ include/` で探す。

### 判定文の書き方

**判定文は Clang が MC/DC 計装できる形で書く。**
複合判定文（`&&` / `||` で条件を繋いだ判定文）を書いてよい。
禁じられているのは、条件を繋ぐことそのものではなく、
**独立性ペアを作れない書き方**と、**Clang が計装を諦める書き方**の 2 つである。

```cpp
// ❌ b が真なら a も必ず真、という不変条件があると独立性ペアを作れない
if (a && b) { ... }

// ✅ 導出できる条件を判定文から落とす
if (b) { ... }
```

- **繋ぐ前に、各条件が独立に真偽を取れることを確かめる**（MC/DC の独立性ペアを
  作れること）。これは A-8 が元から要求していることで、新しい制約ではない。
  作れない組み合わせは、上の例のように**他方から導出できる条件を落とす**。
  落とすのは導出できる条件だけであり、判定文を細切れにすることが目的ではない
- **Clang が MC/DC 計装を諦める形を書かない。** 具体的には次の 2 つ:
  - 論理演算子の直下に**否定された複合式をネストさせない**（`a && !(b || c)`）
  - **1 つの判定文の条件数を増やしすぎない**（Clang の上限を超えると計装されない）
- 判定文が増えて認知的複雑度が上がるなら、**関数を抽出する**。
  検査そのものを削って複雑度を下げてはならない（A-9 との優先順位は A-8 が上）。
  独立に真偽を取れる条件どうしを 1 つの判定文に繋ぐことは、削ることには当たらない
- 早期 return のガード節はネストを増やさないため、認知的複雑度をほとんど上げない。
  閾値 15 はこの書き方を前提にしている
- ビット演算の `&` / `|` は本節の対象外である。判定文の条件ではないため計装に関わらない

**「書いてはいけない形」を人が覚える必要はない。ゲートが名指しする。**
計装漏れ検知ゲートの 5a が `ファイル:行:列` 付きで検知する
（[architecture.md](architecture.md)「構造カバレッジ」）。
規約の暗記を要求しないことが、規約が守られる条件である。

### ラムダ式

**ラムダ式を使ってよいのは、標準ライブラリに渡す次の 2 つだけである。** どちらも 1 つの式に収める。

| 使い方 | 例 |
|------|-----|
| アルゴリズム（`std::ranges::sort` / `all_of` / `any_of` / `find_if` / `transform` / `erase_if` など）に渡す条件・変換・射影 | `std::ranges::any_of(extents, [&](const FileExtent& e) { return refers(e); })` |
| 条件変数の待ちの条件（`wait(guard, 条件)`） | `changed_.wait(guard, [this, ticket] { return *unfinished_.begin() == ticket; });` |

どちらも標準化されて意味が定まっており、条件が 1 つの式で済む。
1 つの式に収まらない処理は名前のある関数にし、ラムダ式はそれを呼ぶだけにする。

それ以外にラムダ式を使わない。

| 使わない形 | 代わりに |
|-----------|---------|
| 自前の関数・テンプレートに処理を引数として渡す | 部品や状態を持つクラスを設計し、呼び出し側がそのオブジェクトを持って順に呼ぶ。通知を受ける側が要るならインターフェースを実装させる |
| 関数の中で定義するローカル関数 | メンバー関数か匿名名前空間の関数 |
| 定義してすぐ呼ぶ | スコープを区切るなら `{ }` のブロック、値を作るなら名前のある関数 |

ラムダ式の中の処理は、機能設計書の「メソッド一覧」に載る単位（メンバー関数・匿名名前空間の関数）にならない。
渡した先がテンプレートなら、呼び出し側ごとに関数が複製されて構造カバレッジも別に数えられる。

### オンディスク構造の解析

ディスクから読んだバイト列は**すべて信頼できない入力**として扱う。

```cpp
// ❌ 構造体への reinterpret_cast。アラインメント違反と境界チェック漏れを同時に招く
const auto* tag = reinterpret_cast<const DescriptorTag*>(raw.data());

// ✅ ByteReader を通してフィールド単位に読む。境界チェックは ByteReader が持つ
ByteReader reader{raw};
Result<std::uint16_t> id = reader.le16();
const std::uint16_t* tag_id = id.value_or_null();
if (tag_id == nullptr) { return *id.error_if_failed(); }
```

- **オンディスク構造の解析は `ByteReader` を通してのみ行う** (F-07)
- 多バイト整数は**バイト単位で組み立てる**。`memcpy` + ホストエンディアン依存の
  読み出しをしない。x86_64 のみをサポートするが、この規則は
  テストで検証できる不変条件として維持する
- 長さフィールド・オフセット・カウントは**使う前に上限と照合する**。
  ICB の循環、AED 連鎖、ディレクトリ深さには明示的な上限を設ける
- パースの失敗は `ParseFailureLog` に記録する。ログに出して捨てない

### 並行性

- デバイス I/O は必ず `DeviceSession` 経由。`OpticalDevice` を直接握らない (F-20)
- スレッドは `std::jthread` を使い、`detach()` しない。そのスレッドが使うもの（FUSE のセッション・通知先・
  ツリーなど）を壊す前に止めて join する
- スレッドは `fuse_daemonize()` の後に作る。`fuse_daemonize()` は fork でバックグラウンドへ移り、fork の後の
  子プロセスに残るのは fork を呼んだスレッドだけで、それより前に作ったスレッドは消える
- スレッドは、libfuse がセッションを終わらせるシグナル（SIGHUP・SIGINT・SIGTERM）を止めた状態で作る。
  理由は functional-design-fuse.md「非メンバ関数: main.cpp の `on_` で始まる関数と main」の「シグナルの扱い」
- rurifs のスレッドから、自分のマウントポイントの下にあるファイルを読み書きしない。その操作はカーネルを
  通って自分の FUSE の要求になり、要求を処理するスレッドを待つことになる（rurifs で確かめてはいない）
- 作るスレッドは、機能設計書に、目的・作る者・止める者を書く
- 共有される可変状態は `std::atomic` かミューテックスで保護する。
  `Statistics` のカウンタは `std::atomic<std::uint64_t>` で、
  `memory_order_relaxed` の加算でよい（統計値に順序は要らない）
- ロックを保持したままコールバックを呼ばない。libfuse の通知の関数（`fuse_lowlevel_notify_*`）を呼ぶことも
  これに当たる
- **TSan で警告 0 件**を維持する。単一スレッドで通ることは根拠にならない。
  実行は `./scripts/sanitize.sh tsan` だけを使う（A-21）。終了コード 2 は
  「データ競合を調べられなかった」を意味し、0 件の根拠にならない（A-20）

### `#include` の書き方

| 対象 | 書き方 |
|------|--------|
| 本プロジェクトのヘッダ | `#include "rurifs/udf/volume_probe.hpp"`（`include/` からの相対。同一ディレクトリでも `./` を使わない） |
| 標準ライブラリ・システム・外部ライブラリ | `#include <span>` / `#include <fuse3/fuse_lowlevel.h>` |

パスを常にヘッダルートからの絶対形にするのは、`#include` を見ただけで
どのレイヤーに依存しているかが分かるようにするためである。レイヤー規則の違反は
主に `#include` として現れるため、そこを読みやすくしておく。

### 循環依存の回避

同一レイヤー内でヘッダが相互参照する場合は、前方宣言を優先する。
それで解けない場合は純粋仮想インターフェースを下位レイヤーへ抽出する
（`OpticalDevice` が実ドライブと仮想イメージを同じ型で扱う形が既にこの解決である）。

### `noexcept`

- 失敗しえない小さなアクセサ・ムーブ・デストラクタに付ける
- 付けた関数の中で失敗しうる処理（確保を伴う操作）を書かない
- 迷ったら付けない。後から付けるのは容易で、外すのは互換性を壊す

### コメント

**本節が定めるのは `src/` と `include/` のコメントである。**
`tests/` のコメントは正本の所在が違うため、後述「テストコードの書き方」→「コメント」が
別に定める。

**コードコメントには WHAT も WHY も書かない。どちらも設計文書が正本である。**

| 種類 | 正本 |
|------|------|
| WHAT（何をするか。引数の意味・戻り値の意味・失敗時の `ErrorCode`） | 機能設計書（`functional-design.md`、分割後は該当するサブドキュメント）。公開メソッドだけでなく、private メンバ・匿名名前空間の定数やヘルパーも「メソッド一覧」「フィールド一覧」に書く（[architecture.md](architecture.md) A-23、[functional-design.md](functional-design.md)「クラス詳細の記載方針」） |
| WHY（なぜこの上限値か、なぜこの順序かなど）とその根拠 | 前述「技術的根拠の置き場所」で決まる文書。該当するクラスの「説明」「設計上の要点」、または該当するメソッドの「メソッド一覧」の欄 |

「短い説明はコードに残し、詳しい説明だけ設計書に移す」という程度による線引きはしない
（程度で線を引く基準は書く人によって判断がブレる）。設計書に書く前の段階で行き先が
無いことを理由に、コード側へ書いてよいことにもならない。

```cpp
// ✅ シグネチャだけを書く。何を返すか・失敗時の ErrorCode は
//    functional-design-udf.md「VolumeProbe」の「メソッド一覧」を見れば分かる
[[nodiscard]] Result<VolumeLayout> probe(DeviceSession& session);

// ❌ Doxygen 形式 (///) で「何を返すか」「失敗時の ErrorCode」を書く
/// AVDP を読み、ボリューム構造の位置を返す
///
/// @param session  ロック済みのデバイスセッション
/// @return         成功時は VolumeLayout。
///                 AVDP が 3 箇所いずれにも無い場合 kUnsupportedFormat、
///                 Tag の CRC 不一致は kBadTagCrc
[[nodiscard]] Result<VolumeLayout> probe(DeviceSession& session);
```

**実装中に関数（メンバー関数・匿名名前空間の関数）を足したら、同じ作業の中で
設計書の「メソッド一覧」に書く。** 認知的複雑度の上限に合わせて関数を分けたときも同じである。
関数を消したらメソッド一覧の行も消す。設計書に無い関数は、トレーサビリティ（A-23）を欠いたまま残る。

**例外は 1 つだけ**: 設計書に置き場所が無い WHY に限り、要点を 1〜2 文でコードに
書いてよい。A-23 によりクラス・メソッド・フィールドの単位には必ず置き場所があるため、
該当するのは関数本体の中の文の順序やローカル変数の扱いなど、クラス詳細のどの項目にも
対応しないものである。

**書いてはならないコメント**:

| 形 | 理由 |
|----|------|
| `///`（Doxygen マーカー）、`@file` / `@brief` ヘッダ、クラス宣言直前の説明文 | WHAT を書かないため、使う理由が無い。コメントは常に `//` |
| 設計書の節見出しを指すポインタ（`// functional-design-device.md「MediaInfo」参照`） | 見出し名が変わってもコメント側は追随せず、型検査で検出できない食い違いを生む。コードから設計書へ辿る経路は、実装前に `docs/design/` を読む前提（CLAUDE.md「実装前の確認」）に委ね、コード側に個別の道しるべを持たせない |
| 規格の節番号による参照（`// ECMA-167 3rd Edition 4/7.2.1`） | 決定の理由は文で書く。節番号は根拠を何も伝えない（前述「技術的根拠の置き場所」）。規格が定めた数値の意味は「フィールド一覧」「設計上の要点」に書く |
| 実機ドライブの回避策の要点 | 根拠の一部であり、正本は設計書にある |
| 設計書と重複する根拠の本文（外部資料の引用、版番号ごとの条件、観測環境・観測結果） | 同じ根拠が 2 箇所にあると片方だけ更新されて食い違う（前述「技術的根拠の置き場所」） |
| ファイル名の列挙・クラス所属の断定など、コードの変更で陳腐化しうる具体的事実 | 理由は CLAUDE.md「文章表現」を参照 |

### ログ

- 出力は `Logger` 経由。`std::cout` / `printf` を直接書かない
  （`rurifs-dump` の `Reporter` は例外で、これが標準出力の担当）
- ログにディスクの内容そのものを出さない。位置 (LBA)、種別、長さを出す
- ホットパス（`read(2)` の 1 ブロックごと）にログを置かない

---

## テストコードの書き方

配置とファイル名は [repository-structure.md](repository-structure.md) が定める。本節は中身の書き方を扱う。

**何を検証するか（観点）は [test-specification.md](test-specification.md) が定める。**
本節が定めるのは、どう検証するかの書き方である。

### テスト ID コメント

**各テストマクロ（`TEST` / `TEST_F` / `TEST_P` / `TYPED_TEST` など）の直前行に、
テスト仕様書の行の ID を `// TU-01-02` の形で 1 つ書く。**
空行を挟まず、装飾も説明も付けない。

```cpp
// ✅ 直前行に ID だけを書く
// TU-17-03
TEST(VolumeProbeTest, ReturnsNoAnchorFoundWhenNoAnchorExists) { … }

// ❌ 範囲で書く（grep が空振りし、仕様書の 1 行から実装へ辿れない）
// --- read_file: エクステント (TU-47-03 〜 TU-47-09) ---
TEST(FileSystemTest, ReadsAcrossExtents) { … }

// ❌ 説明を付ける / 2 つ書く
// TU-16-24: 未知の Tag Id を読み飛ばす
// TU-16-25 / TU-16-26
TEST(DescriptorFactoryTest, SkipsUnknownTagId) { … }
```

この形はテスト追跡性ゲートが検査する。ID と観点とテストの対応は
[test-specification.md](test-specification.md)「追跡性」が定める。

### 命名

```cpp
// TEST(<クラス名>Test, <期待結果と条件を述べる 1 つの PascalCase 句>)

// ✅ 失敗ログのテスト名だけで原因が分かる
TEST(ByteReaderTest, ReturnsTruncatedWhenReadingBeyondEnd) { … }
TEST(VolumeProbeTest, ReturnsNoAnchorFoundWhenNoAnchorExists) { … }

// ❌ アンダースコアで区切る（Google Test が予約している。クラス名が衝突しうる）
TEST(ByteReaderTest, ReadBeyondEnd_ReturnsTruncated) { … }

// ❌ 何を確かめているか分からない
TEST(VolumeProbeTest, Test1) { … }
TEST(VolumeProbeTest, Works) { … }
```

テストスイート名は `<クラス名>Test`、ケース名は**アンダースコアを含まない単一の
`PascalCase` 句**とする。条件は `For` / `When` / `After` を含む形で句の中に織り込む。
**失敗したときにテスト名だけで原因が分かること**を基準にする。

**アンダースコアを使わない理由**: Google Test はテストスイート名・テスト名の
アンダースコアを予約しており、公式 FAQ が明示的に禁じている。
`TEST(A_B, C)` と `TEST(A, B_C)` は同じクラス名 `A_B_C_Test` を生成するため、
区切りに使うと別のテストと静かに衝突しうる。読みやすさのために区切りたくなるが、
言語仕様上の地雷を踏むことになる。

### 構造

```cpp
TEST(MetadataPrefetcherTest, MergesExtentsIntoOneChunkWhenTheGapIsSmall) {
  // Given
  const std::array extents{PhysicalExtent{100, 4096}, PhysicalExtent{4200, 4096}};

  // When
  const std::vector<Chunk> chunks = prefetcher.plan(extents, kChunkBytes);

  // Then
  ASSERT_EQ(chunks.size(), 1U);
  EXPECT_EQ(chunks[0].lba, 100U);
}
```

- Given / When / Then のコメントで 3 段に分ける
- **1 テスト 1 検証観点**。失敗したときにどの観点が壊れたか一意に分かるようにする
- 続行不能なら `ASSERT_`、それ以外は `EXPECT_`

#### `Result` から取り出す

製品コードと同じく `value_or_null()` / `error_if_failed()` を使う。
`ASSERT_NE(pointer, nullptr)` が間接参照を検査するため、
**テストには検査を経ていない間接参照が 1 件も残らない。**

```cpp
Result<VolumeLayout> result = probe.run();
const VolumeLayout* layout = result.value_or_null();
ASSERT_NE(layout, nullptr);
EXPECT_EQ(layout->logical_block_size, 2048U);
```

エラー側も同じ形で書く。

```cpp
const Error* error = result.error_if_failed();
ASSERT_NE(error, nullptr);
EXPECT_EQ(error->code, ErrorCode::kBadTagChecksum);
```

この 3 行を関数にまとめることはできない。`ASSERT_*` は失敗時に `return;` へ
展開されるため、包んだ関数から抜けるだけでテストは続いてしまう。
まとめる手段はマクロしかないが、**テストコードでもマクロは使わない**。
理由は製品コードと同じである（「`Result` から取り出す」）。

### コメント

`tests/` は**テストケースファイル**と**テスト支援コード**で正本の所在が違うため、
規則を分ける。`src/` と `include/` のコメントは前述「コメント」が定める。

#### テストケースファイル（`tests/unit/**/*_test.cpp`、`tests/integration/`、`tests/e2e/`）

観点（何を検証するか）の正本は [test-specification.md](test-specification.md)、
手順（どう検証するか）の正本はコード自身である。
**書いてよいコメントは次の 3 種類に限る。**

| 種類 | 形 |
|------|---|
| テスト ID | テストマクロ直前行の `// TU-01-02`（前述「テスト ID コメント」） |
| 段落 | `// Given` / `// When` / `// Then`（前述「構造」） |
| 手順の WHY | コードから読み取れない理由に限り 1〜2 文（例: 「Blank Check の読み直しはリトライを伴わないため `Sleeper` は呼ばれない」）。`src/` で認めている唯一の例外と同じ |

**それ以外は書かない。** 特に次を書かない。

| 形 | 理由 |
|----|------|
| テスト仕様書の行の 3 列（前提条件 / 入力値・シナリオ・期待結果）と同じ内容 | 観点の正本は仕様書であり、重ねて書くと片方だけ更新されて食い違う。「仕様書の行と同じか」で照合できるため、量や程度の判断は生じない |
| ファイル冒頭の `@file` / `@brief` ヘッダ、`///`（Doxygen マーカー） | `src/` と同じ理由。ヘッダが持つ「どのクラスのテストか」は仕様書の番号体系にある |
| `// --- read_file: エクステント (TU-47-03 〜 TU-47-09) ---` のような区切りコメント | ID の範囲表記であり、テスト追跡性ゲートが禁じる形でもある |
| 設計書の節見出しを指すポインタ、規格の節番号による参照 | `src/` と同じ理由 |

テスト ID は設計書（テスト仕様書）へのポインタだが、ゲートが対応を検査するため、
「見出し名が変わってもコメント側が追随しない」という禁止の理由が当たらない。
**コードに書いてよい設計書へのポインタは、これ 1 種類だけである。**

#### テスト支援コード（`tests/support/`）

生成器・フィクスチャの仕様は機能設計書に載らない。
[architecture.md](architecture.md) は `tests/support/image/` が `src/` に依存しないことを
定めるだけであり、[test-specification-support.md](test-specification/test-specification-support.md) は
生成器の**テスト**の表であって生成器の設計ではない。
**何をするか・引数・戻り値・失敗条件の正本はコード自身であり、`//` でコードに書く。**
量は決めない（決めても検査できない）。

`src/` の「書いてはならないコメント」を読み替える。

| `src/` での扱い | `tests/support/` での扱い | 理由 |
|----------------|--------------------------|------|
| `///`、`@file` / `@brief` ヘッダ、クラス宣言直前の説明文を書かない | `///` と Doxygen タグ（`@file` / `@brief` / `@param` / `@return` など）は**禁止**。クラス宣言直前の説明文は `//` で**許可** | 形は `src/` と揃える。説明文の正本はコードにある |
| 設計書の節見出しを指すポインタを書かない | **禁止** | `src/` と同じ理由。見出し名の変更に追随しない |
| 規格の節番号による参照を書かない | **禁止** | `src/` と同じ理由 |
| 設計書と重複する根拠を書かない | **禁止** | `architecture.md` や機能設計書にある根拠は写さない（前述「技術的根拠の置き場所」） |

### 死亡テストを書かない

**`EXPECT_DEATH` を使わない。** 死亡テストは事前条件違反の分岐を網羅するための
ものであり、事前条件を持つ API を作らなくなった時点で対象が無くなった
（前述「事前条件を作らない書き方」、[architecture.md](architecture.md) A-22）。
`tests/` に `EXPECT_DEATH` は 1 件も無い。

誤った呼び方が書けるかどうかは、`src/` の `static_assert` でコンパイル時に確かめる
（前述「型の制約は `static_assert` で表明する」）。

死亡テストを削除したことで、出荷構成 (`release`) との食い違いも消えた。
`NDEBUG` を定義すると `assert` が消えて `EXPECT_DEATH` の対象が異常終了しなくなるため、
死亡テストは出荷構成では成立せず、除外か `GTEST_SKIP()` を要していた。

### テストダブル

- 外部依存は**インターフェース経由で差し替える**。
  ドライブは `OpticalDevice` の実装を差し替える（`ImageOpticalDevice`）
- 状態を持たない関数を 1 つだけ差し替えるときは、インターフェースを作らず、既定値を持つ関数ポインタにする
- **可能な限り本物の実装を使う。** 仮想ディスクイメージがあるため、
  UDF 解析系はモックではなく実データでテストできる
- モックは「実物では再現できない条件」に限る。I/O エラー、Unit Attention、
  タイムアウトは `ImageOpticalDevice` のエラー注入機構 (F-06) で作る
- **`tests/support/image/` は `src/` に依存しない**。
  検証の基準を製品コードから独立させるため（[repository-structure.md](repository-structure.md)）

### カバレッジとの向き合い方

構造カバレッジは **5 ゲート**である。RC / BC / MC/DC の 3 クライテリアに加え、
**全関数が 1 回以上実行されたか**（functions）と、**計装漏れの検知**を課す
（[architecture.md](architecture.md)「構造カバレッジ」）。

**カバレッジを埋めるためのテストを書かない。**
数値が埋まらないときは、まず「そのコードは必要か」を疑う。
到達できないコードは削除する。これが A-8 の前提である。

**functions ゲートは「未使用の関数を残せない」ことを意味する。**
呼ばれない関数はテストからも呼べないため、ゲートが必ず落ちる。
書いたが使っていない関数は、テストを足して埋めるのではなく削除する。
これは上の「まずそのコードが必要かを疑う」と同じ判断である。

**計装漏れ検知は、100% という数字そのものを守っている。**
llvm-cov は**計装されたものしか報告しない**。Clang が計装を諦めた論理式は、
カバレッジの分母からも消える。つまり**計装が漏れるほど数字は良くなる**。
100% という表示が、検証したことの証明ではなく検証を免れたことの結果に
なりうる。計装漏れ検知は、この一点を防ぐためにある。
これも「数値そのものを目的にしない」という同じ精神の帰結である。

---

## Git 運用

### ブランチ戦略

リポジトリは 2 つある。開発は非公開リポジトリで行い、公開リポジトリには `main` とリリースのタグだけを push する。
リモートは、非公開リポジトリを `origin`、公開リポジトリを `public-repo` という名前で登録する。

```mermaid
flowchart LR
    D["develop"] -->|作る| W["作業ブランチ<br/>feature/*"]
    W -->|作る| I["integrate/*"]
    I -->|PR / Squash and Merge| D
    D -->|PR / merge commit| M["main"]
    M -->|push| P["公開リポジトリの main"]
```

| ブランチ | 用途 |
|---------|------|
| `main` | 公開する履歴。非公開リポジトリの `develop` → `main` の PR で更新する |
| `develop` | 統合先。作業ブランチはここから作る |
| `feature/[対象]` | 作業ブランチ。機能追加・バグ修正・リファクタリング・ドキュメントの変更のどれにも使う。作業記録（`.steering/` と `ideas/`）を持ち、統合した後も消さない |
| `integrate/[対象]` | 作業ブランチから作る統合用のブランチ。`.steering/` には `.gitkeep` だけを、`ideas/` には `initial-requirements.md` だけを残し、ほかを消す。PR を統合したら消す |

- `integrate/*` → `develop` は Squash and Merge で統合する。squash commit のメッセージは PR のタイトルと説明から作る
- `develop` → `main` は merge commit で統合する。統合したら `develop` を `main` まで fast-forward してから、次の作業ブランチを作る
- 統合した作業ブランチでは作業を続けない。次の作業は `develop` から新しい作業ブランチを作る
- `integrate/*` を作る前に、`docs/plan/development-plan.md` の状態と残っている作業を更新する。
  `develop` から作業記録がなくなっても、計画を追えるようにするため
- 公開してよいかは、`integrate/*` → `develop` と `develop` → `main` の両方の PR で確かめる。
  `develop` に入った内容は、後のコミットで消しても `develop` → `main` の merge で公開リポジトリの履歴に入るため
- 機械で判定できる項目は、ワークフロー `publication-check` が検査し、違反があれば失敗する（下表）。
  PR を統合する前に、このジョブが成功していることを確かめる。
  規格書の本文・図表の引き写し、参考実装のコードのコピー、公開を想定していない記述が無いかは、機械では判定できないため人が確かめる

| 検査 | 違反とするもの |
|------|--------------|
| 作業記録 | `.steering/` の `.gitkeep` と `ideas/` の `initial-requirements.md` 以外のファイル |
| 秘密情報 | gitleaks が検出したトークン・秘密鍵・パスワード |
| `unversioned/` からの流入 | `unversioned/` 配下の追跡されたファイル、`docs/prd/`・`docs/plan/`・`docs/design/` から `unversioned/` 配下へのパス・リンク、バイナリファイル |
| 個人情報 | メールアドレス、`/home/<名前>/`・`/Users/<名前>/` の絶対パス。`.github/publication-check-allow.txt` に `email` で書いたアドレスと、`home-user` で書いた名前の `/home/<名前>/` を除く |

検査する範囲は、公開リポジトリに入るものに合わせて PR の種類で変える。

| PR | 範囲 |
|----|------|
| `integrate/*` → `develop` | head のツリーと、PR のタイトル・説明（squash commit のメッセージになる）。作業ブランチの個々のコミットは `develop` に残らないため見ない |
| `develop` → `main` | 上に加えて、`main` に無い各コミットのメッセージ・作者とコミッターのメールアドレス・差分 |

誤検知は `.github/publication-check-allow.txt`（gitleaks は `.gitleaks.toml`）で除外する。除外は PR の差分に出るため、レビューで確かめる。

### リリース

リリースのタグは、`develop` → `main` の PR を統合した後に、非公開リポジトリの `main` の merge commit に付ける。

次の手順は `./tools/release.sh vX.Y.Z` が順に実行し、失敗した手順で止まる。手順 6 の前に、送るブランチ・タグ・コミット数を表示し、
`y` が入力されたときだけ手順 6 と 7 で送る。

1. ローカルの `main` を `origin/main` まで fast-forward する（`main` をチェックアウトしていなければ `git fetch origin main:main`）
2. `git archive main` で `main` の内容を一時ディレクトリへ取り出し、そこで `CXX=clang++ cmake --preset release -DBUILD_TESTING=ON -DCMAKE_COMPILE_WARNING_AS_ERROR=ON`・
   `cmake --build --preset release`・`ctest --preset release` を実行する。いずれかが失敗したら次の手順に進まない。
   作業ツリーではなく取り出した内容で行うのは、チェックアウト中のブランチや未コミットの変更ではなく、タグを付ける `main` を検査するためである。
   出荷構成でしか現れない不具合（`NDEBUG` と最適化の下での挙動）をタグを付ける前に見つけるために行う
3. `git fetch public-repo` の後、`python3 .github/scripts/publication_check.py --base public-repo/main --head main --mode merge` を実行する。
   公開リポジトリに `main` が無いときは `--base` を省き、`main` の全履歴を検査する。終了コードが 0 でなければ次の手順に進まない
4. `git tag -a vX.Y.Z -m "vX.Y.Z" <main の merge commit>` で注釈付きタグを作る。メッセージはバージョン名だけにする
5. `git merge-base --is-ancestor vX.Y.Z main` で、タグが `main` に含まれることを確かめる。終了コードが 0 でなければ push しない
6. `git push origin vX.Y.Z` で非公開リポジトリへ送る
7. `git push --no-verify public-repo main vX.Y.Z` で公開リポジトリへ送る

- 公開リポジトリへは、送るタグを名前で指定する。`--tags` や `--mirror` で非公開リポジトリの参照をまとめて送らない。
  `main` に含まれないコミットを指すタグを送ると、そのコミットの祖先にある作業ブランチの履歴と作業記録が公開リポジトリに渡るため
- タグは公開リポジトリの GitHub Releases では作らない。非公開リポジトリで作って両方へ送り、同じタグが同じコミットを指すようにする。
  リリースの説明が要るときは、タグを送った後に公開リポジトリの GitHub Releases に書く
- 公開リポジトリへの push は pre-push フックを無効にして行う（`--no-verify`）。`main` の内容は、`develop` → `main` の PR の前に
  clang-tidy を含むチェックを通している（後述「プルリクエスト」）。pre-push の clang-tidy は push するコミットではなく
  チェックアウト中の作業ツリーを解析するため、公開リポジトリへの push で動かしても `main` を検査したことにならない

### コミットメッセージ

Conventional Commits に従う。

```
<type>(<scope>): <subject>

<body>

<footer>
```

| 要素 | 規則 |
|------|------|
| type | `feat` / `fix` / `docs` / `style` / `refactor` / `perf` / `test` / `build` / `chore` |
| scope | 省略してよい。書くときの中身は定めない |
| subject | 日本語可。命令形、句点なし、50 文字程度まで |
| body | **なぜその変更が必要か**を書く。何をしたかはコードを読めば分かる |

```
feat(udf): Metadata Partition の partition mapping を実装

Metadata File の Allocation Descriptor を辿り、Logical Block Number を
物理ブロック番号へマッピングする。ミラーの参照は Metadata File 側が
壊れていた場合のフォールバックとしてのみ行う。

Refs: F-03
```

- 1 コミット 1 目的。整形だけの変更を機能変更に混ぜない
- PR のタイトルは subject と同じ規則に従う。`integrate/*` → `develop` の squash commit の subject になるため
- 1 つの PR では 1 つの目的だけを扱う。`develop` には PR ごとに 1 つのコミットが残るため

### プルリクエスト

**作成前のチェック**: `integrate/*` → `develop` の PR を作る前に、すべて行う。
`develop` → `main` の PR を作る前には、最新の `develop` をチェックアウトし、すべてを行う。
squash の時点で `develop` が先へ進んでいると、統合後の `develop` のツリーは、どのチェックも通っていないため。

- [ ] `cmake --build --preset dev` がエラー・警告なしで通る
- [ ] `ctest --preset dev` が全て緑
- [ ] sanitizer で該当箇所のテストが通る（`./scripts/sanitize.sh`。終了コード 2 は未検証を意味する）
- [ ] 構造カバレッジの 5 ゲートすべてに合格（`./scripts/coverage.sh`）
- [ ] clang-format 適用済み（pre-commit フックが通る）
- [ ] clang-tidy の指摘が 0 件（`./scripts/lint.sh`。pre-push フックが同じものを実行する）
- [ ] 影響を受ける `docs/design/` を更新した（変更不要なら「変更なし（理由）」を PR に書く）
- [ ] 公開してよいかの検査が通る（`python3 .github/scripts/publication_check.py --base origin/develop --mode squash`。
  `develop` → `main` では `--base origin/main --mode merge`。PR のタイトルと説明は PR の上でワークフローが検査する）

**PR テンプレート**:

```markdown
## 概要
[変更内容の簡潔な説明]

## 変更理由
[なぜこの変更が必要か。対応する要求 ID (F-xx) があれば記載]

## 変更内容
- [変更点]

## テスト
- [ ] ユニットテスト追加
- [ ] 統合テスト追加 / 更新
- [ ] 構造カバレッジの 5 ゲートを維持

## ドキュメント
- [更新した docs/design/ のファイル、または「変更なし（理由）」]

## 関連
Refs: F-xx
```

---

## コードレビュー基準

機械が強制する項目（整形、命名の綴り、複雑度、警告）は**レビューで指摘しない**。
品質ゲートで止まるので、指摘する意味がない。レビューは以下に集中する。

### 本プロジェクト固有の観点

- [ ] ディスクから読んだ値を、使う前に検証しているか（長さ、オフセット、循環）
- [ ] `Result` のエラーを握り潰していないか。伝播先で意味が保たれているか
- [ ] 事前条件を作っていないか（誤った呼び方が書けない形になっているか）
- [ ] 複合判定文の各条件が独立に真偽を取れるか（独立性ペアを作れるか）
- [ ] 下位レイヤーから上位レイヤーへの `#include`、またはフロントエンドの間の `#include` がないか（[architecture.md](architecture.md)「明文化された例外」を除く）
- [ ] `DeviceSession` を経由しているか。ロックを跨ぐ状態を持ち込んでいないか
- [ ] 実機の挙動差への回避策を architecture.md「実機ドライブとの差異の記録」に記録し、コードコメントには残していないか

### 一般的な観点

- [ ] 名前が内容を表しているか。glossary の用語と一致しているか
- [ ] コードに残ったコメントが、設計書に置き場所の無い WHY だけになっているか（WHAT、設計書へのポインタ、設計書と重複する根拠が無いか）。`tests/` は前述「テストコードの書き方」→「コメント」の 3 種類に収まっているか
- [ ] 責務が分離されているか。1 つの関数が 2 つのことをしていないか
- [ ] 不要なコピーがないか（`const&` / `std::move` / `std::span`）
- [ ] テストの検証内容が、テスト仕様書の対応する行と一致しているか（**対応の有無はテスト追跡性ゲートが検査する**。レビューが見るのは内容の一致と、観点そのものの妥当性）
- [ ] テストが仕様を表現しているか。実装をなぞっただけになっていないか
- [ ] 短く書けることを変更の根拠にしていないか。行数の増減は判断材料にしない

### コメントの書き方

優先度を明示する。`[必須]` / `[推奨]` / `[提案]` / `[質問]`。

```markdown
✅ [推奨] ここは O(n) の線形探索です。エントリ数が数千になるため、
   unordered_map にすると readdir のレイテンシ要件（1ms）に余裕が出ます。

❌ この書き方は良くないです。
```
