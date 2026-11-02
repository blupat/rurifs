# devcontainer をリビルドする前後の手順

devcontainer をリビルドすると、**コンテナのファイルシステムは作り直される**。
Claude Code の会話ログ・設定・認証情報はホームディレクトリにあり、
バインドマウントではないため消える。

リビルドの前に退避し、後で書き戻す。

> **本書と `scripts/claude-backup.sh` `scripts/claude-restore.sh` は
> 特定のプロジェクトに依存しない。** 他のプロジェクトへはそのままコピーできる。
> 退避先はスクリプトが実行時に決めるため、書き換える箇所はない。

## 何が消えて、何が残るか

残るのは、ホストからバインドマウントされている場所だけである。
あるパスがどのマウントに属するかは `findmnt -T` で分かる。

```bash
findmnt -n -o TARGET,SOURCE,FSTYPE -T .       # リポジトリのルート
findmnt -n -o TARGET,SOURCE,FSTYPE -T "$HOME" # ホームディレクトリ
```

`TARGET` が `/` で `FSTYPE` が `overlay` なら、コンテナのレイヤー上にある。
リビルドで消える。ワークスペースフォルダはホストのディレクトリを指しているはずである。

| パス | リビルド後 | 内容 |
|------|----------|------|
| ワークスペースフォルダ | **残る** | リポジトリ本体。`.git` を含むため、コミット済み・未コミットの変更はどちらも残る |
| `unversioned/` | **残る** | 上記の一部。gitignore 対象のため、退避先として使える |
| `~/.claude/` | **消える** | 会話ログ、メモリ、プラグイン、認証情報 |
| `~/.claude.json` | **消える** | セッション一覧などの状態。`~/.claude/` とは別のファイル |

`~/.claude.json` を見落としやすい。ホーム直下にあり、ディレクトリではない。

以下のコマンドは、**リポジトリのルートで**実行する。
退避先には `unversioned/` を使う。gitignore 対象であり、
ワークスペースフォルダの一部なのでリビルドしても残るためである。

## 退避（リビルドの前）

**Claude Code を終了してから実行する。** 起動中は `~/.claude.json` が
書き換わり続けるため、退避したものと終了後の状態が食い違う。

**リビルドの直前に実行する。** 会話ログは進行中に追記されるため、
早く取ると途中までのものになる。

```bash
rm -rf unversioned/claude-home
mkdir -p unversioned/claude-home
cp -a ~/.claude/. unversioned/claude-home/
cp -a ~/.claude.json unversioned/claude-home.json
du -sh unversioned/claude-home
```

認証情報をリポジトリのフォルダに置きたくない場合は、続けて次を実行する。
書き戻した後に再ログインが必要になる。

```bash
rm -f unversioned/claude-home/.credentials.json
```

> `unversioned/` は gitignore 対象のため、コミットされることはない。
> ただしホストのファイルシステム上には平文で置かれる。
> `.credentials.json` は OAuth トークンである。

## リビルド

VS Code のコマンドパレットから **Dev Containers: Rebuild Container** を実行する。

## 書き戻し（リビルドの後）

**Claude Code を起動していない状態で、素のターミナルから実行する。**
Claude Code の起動中に書き戻すと、終了時に `~/.claude.json` が
起動中の状態で上書きされ、書き戻した内容が消える。

```bash
mkdir -p ~/.claude
cp -a unversioned/claude-home/. ~/.claude/
cp -a unversioned/claude-home.json ~/.claude.json
chmod 600 ~/.claude.json
chmod 600 ~/.claude/.credentials.json 2>/dev/null || true
```

`.credentials.json` 側を `|| true` で受けているのは、認証情報を除いて
退避した場合にこのファイルが無く、`chmod` が失敗するためである。

会話の再開:

```bash
claude --resume
```

一覧から目的のセッションを選ぶ。リビルドの前に何を確認すると決めていたかも、
書き戻した会話ログの中に残っている。

## 補助スクリプト

`scripts/claude-backup.sh` と `scripts/claude-restore.sh` に
上記と同じ処理を置いている。

```bash
./scripts/claude-backup.sh                   # 退避
./scripts/claude-backup.sh --no-credentials  # 認証情報を除いて退避
./scripts/claude-restore.sh                  # 書き戻し
```

退避先は実行時に決まる。既定はリポジトリ直下の `unversioned/` で、
`CLAUDE_BACKUP_DIR` に絶対パスを指定すると変えられる。
書き戻すときは退避したときと同じ値を指定する。

退避の前に 2 つ検査する。どちらも退避先の指定を誤ったときのためのものである。

| 検査 | 該当したとき |
|------|------------|
| 退避先が gitignore 対象か | **中止する。** 会話ログと OAuth トークンをコミットしうる状態になるため |
| 退避先がコンテナのルートファイルシステム上にないか | 警告して続行する。その場所へ退避してもリビルドで消える |

## 名前付きボリュームを使わない理由

`devcontainer.json` の `mounts` に名前付きボリュームを足せば
`~/.claude` は自動で残る。採っていない理由は 2 つある。

1. `.devcontainer/` はリポジトリを共有する全員に配られる。
   個人の作業環境の都合をそこへ持ち込むと、他の利用者の環境にも影響する
2. 導入した回のリビルドではボリュームが空で始まるため、
   結局この退避と書き戻しが 1 回必要になる
