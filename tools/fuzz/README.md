# ファジングのツール

壊れたディスクイメージを読ませて、マウントのときにディスクの中身を解釈する処理（`VolumeProbe`・`DirectoryTreeBuilder`・`AllocationDescriptorReader`）が、
クラッシュ・メモリの誤り・無限ループ・メモリの使い過ぎ・解放し忘れを起こさないかを確かめる。
libFuzzer がイメージのバイト列を変えながらハーネスを何度も呼び、AddressSanitizer がメモリの誤りを見つける。

毎回は回さない。ビルド・`ctest`・品質ゲートのどれにも組み込んでいない。ディスクを読む処理を大きく変えた後などに、手で回す。

## ファイル

| ファイル | 中身 |
|---------|------|
| `fuzz_udf.cpp` | ハーネス。libFuzzer から受け取ったバイト列をディスクイメージとして仮想ドライブに入れ、マウントと同じ順に `VolumeProbe::probe` → `classify_format` → `TreeBuildPipeline::wire` → `DirectoryTreeBuilder::build` を呼ぶ。結果は確かめずに捨てる |
| `make_seeds.cpp` | `ImageBuilder` で正しいイメージ 4 つ（既定のイメージ・Metadata Partition を持たないイメージ・Extended Attribute を持つイメージ・2 つの partition を持つイメージ）を作り、`seeds/` に書き出す |

ハーネスは、Tag Identifier が `DescriptorFactory` の知っている値（1〜9・256〜266）である位置を 4 バイトおきに探し、
そのタグのチェックサムと CRC を計算し直してから rurifs に渡す。直さないと、変えたイメージのほとんどが CRC の検査で弾かれ、奥の処理まで届かないためである。
Tag Location は直さない。`DescriptorFactory` が知っている Tag Identifier が変わったら、`is_known_tag()` も直す。

## 回し方

リポジトリの最上位で行う。ビルドツリーは通常の `build/` とは別の `build-fuzz/` にし、作業ディレクトリも `build-fuzz/fuzz/` にする。

### 1. ライブラリを AddressSanitizer とカバレッジ計装を付けてビルドする

```
cmake -S . -B build-fuzz -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER=clang++-20 \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,fuzzer-no-link -O1 -fno-omit-frame-pointer"
cmake --build build-fuzz --target rurifs_virtual_disc rurifs_core rurifs_common \
  rurifs_image_support
```

### 2. ハーネスとシードを作るプログラムをビルドする

```
mkdir -p build-fuzz/fuzz/seeds build-fuzz/fuzz/corpus
clang++-20 -std=c++20 -g -O1 -fno-omit-frame-pointer -fsanitize=fuzzer,address \
  -Iinclude -Itests -isystem /usr/include/fuse3 tools/fuzz/fuzz_udf.cpp \
  build-fuzz/src/librurifs_virtual_disc.a build-fuzz/src/librurifs_core.a \
  build-fuzz/src/librurifs_common.a build-fuzz/tests/librurifs_image_support.a \
  -o build-fuzz/fuzz/fuzz_udf
clang++-20 -std=c++20 -O1 -fsanitize=address -Itests tools/fuzz/make_seeds.cpp \
  build-fuzz/tests/librurifs_image_support.a -o build-fuzz/fuzz/make_seeds
```

### 3. シードを作る

```
cd build-fuzz/fuzz && ./make_seeds
```

`seeds/` に 2,097,152 バイト（1024 ブロック）のイメージが 4 つできる。

### 4. 回す

```
cd build-fuzz/fuzz
./fuzz_udf -max_len=2097152 -timeout=10 -rss_limit_mb=2048 -max_total_time=1800 corpus/ seeds/
```

| 設定 | 値 | 理由 |
|------|----|------|
| `-max_len` | 2097152 | シードと同じ大きさ。大きくした入力は、挿入した位置より後ろのブロックの区切りがずれ、ほとんどが最初の段階のエラーで終わる |
| `-timeout` | 10 | 1 入力でこれを超えたら無限ループとみなす |
| `-rss_limit_mb` | 2048 | メモリの使い過ぎを検出する |
| `-max_total_time` | 1800 | 回す時間（秒）。必要に応じて変える |

1 つ目のディレクトリには空の `corpus/` を指定する。libFuzzer は新しい分岐を通った入力を 1 つ目のディレクトリに書き出すため、`seeds/` を 1 つ目にすると正しいイメージに壊れたイメージが混ざる。
2 回目からは、前回の `corpus/` をそのまま使えば続きから探せる。

## 結果の見方

画面の `cov:` は通った分岐の数、`ft:` は分岐と通った回数の段階の組の数である。異常が無ければ `Done … runs in … second(s)` で終わる。

異常を見つけると、その入力を作業ディレクトリにファイルとして書いて止まる。ファイルの中身はイメージそのもので、`rurifs-dump` にもそのまま渡せる。

| ファイル名 | 止まった原因 |
|-----------|-------------|
| `crash-*` | AddressSanitizer が見つけたメモリの誤り、`assert` の失敗、捕まえていない例外など |
| `timeout-*` | 1 入力が `-timeout` の秒数を超えた |
| `oom-*` | メモリが `-rss_limit_mb` を超えた |
| `leak-*` | 解放し忘れたメモリがあった |

`./fuzz_udf crash-…` のようにファイルを 1 つ渡すと、変えずに 1 回だけ呼ぶので、同じ異常を再現できる。
壊れた位置は、元のシードと `cmp -l` で比べ、違う位置を 2048 で割るとブロック番号になる。

## 対象を広げるとき

書き込みの処理など、別の処理を対象にするときは、`LLVMFuzzerTestOneInput` の中で、その処理をマウントのときと同じ順に呼ぶ。
新しいディスクの作りを通したいときは、`make_seeds.cpp` にシードを足す。
