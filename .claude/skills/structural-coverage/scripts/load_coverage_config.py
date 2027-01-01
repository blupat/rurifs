#!/usr/bin/env python3
"""プロジェクト固有設定 `.structural-coverage-config.yaml` を読み込む共有モジュール。

`parse_coverage.py` と同じく「import でも CLI でも使えるモジュール」として作ってある。

- import 経由: `check_coverage_gates.py` が `load_config()` を呼び、クライテリア別の
  例外リストを取得する。
- CLI 経由: `collect_source_files.sh` が `--dirs` / `--extensions` を呼び、検証済みの
  リストを1行1値で受け取る（`mapfile` でそのまま bash 配列にできる形）。
  **例外リストは CLI に出さない**（bash 側で直列化・受け渡しを行わないため）。

設定ファイルが存在しない場合はエラーにせず、全キー未設定として扱う
（`dirs`/`extensions` は既定値、例外リストは3クライテリアとも空）。

設定ファイルのスキーマ:

    dirs: [src, include]
    extensions: [c, cc, cpp, cxx, h, hpp, hxx]
    exclude:
      - src/path/to/file.cpp
    exceptions:
      mcdc:
        src/path/to/file.cpp: 91.90
      bc: {...}
      rc: {...}

`dirs` の存在チェックは意図的に非対称にしてある。

- キー自体が無い（未設定）: 存在しないディレクトリは黙ってスキップする。`include/` を持たず
  ヘッダも `src/` に同居させる構成を、設定ファイル無しで扱えるようにするため。
- 明示指定: 存在しないディレクトリはエラーにする。設定のタイポで計測対象が黙って欠落し、
  カバレッジを過大評価してしまう事故を防ぐため（安全側に倒す）。

YAML の「キーが無い」と「明示的な空リスト（`dirs: []`）」の区別は
`dict.get(key, None)` でそのまま表現できる。設定ファイルが bash 構文だった頃に必要だった
`declare -p` による回りくどい判定は不要になった。

`exclude` は計測対象から外すファイルのプロジェクトルートからの相対パスで、完全一致で照合する。
単体テストが実行しないファイル（計装データを持たないファイル）を、すべてのゲートの
対象から外すために使う。存在しないパスと、`exceptions` に同じパスがある場合はエラーにする
（設定のタイポで除外が黙って効かなくなる事故と、矛盾した設定を防ぐため）。

使い方:
    python3 load_coverage_config.py --dirs
    python3 load_coverage_config.py --extensions
    python3 load_coverage_config.py --exclude
"""

import os
import sys

import yaml

# 設定ファイルはプロジェクトルートからの相対パスで探す（スクリプトはプロジェクトルートで
# 実行される前提。例外リストのキーも同じ基準の相対パスである）。
DEFAULT_CONFIG_PATH = ".structural-coverage-config.yaml"

# 既定値。設定ファイルに該当キーが無い場合にのみ使う。
# 拡張子の既定値が C/C++ の主要な組み合わせを網羅しているのは、このスキルが
# 「C++ヘッダを .h で書くプロジェクト」や「C専業プロジェクト」でも無改造で動くようにするため。
DEFAULT_DIRS = ("src", "include")
DEFAULT_EXTENSIONS = ("c", "cc", "cpp", "cxx", "h", "hpp", "hxx")

CRITERIA = ("mcdc", "bc", "rc")


def _load_document(path):
    """設定ファイルを読み、トップレベルの dict を返す（不在・空なら空 dict）。"""
    if not os.path.isfile(path):
        return {}
    with open(path, encoding="utf-8") as handle:
        # safe_load: 設定ファイルから任意の Python オブジェクトを構築させない。
        document = yaml.safe_load(handle)
    if document is None:  # 全行コメントのファイル
        return {}
    if not isinstance(document, dict):
        sys.exit(f"error: {path} のトップレベルはマッピングである必要があります")
    return document


def _string_list(document, key, path):
    """トップレベルの文字列リストを取得する。キーが無ければ None を返す。"""
    if key not in document:
        return None
    value = document[key]
    if not isinstance(value, list) or not all(isinstance(item, str) for item in value):
        sys.exit(f"error: {path} の {key} は文字列のリストである必要があります")
    return value


def _resolve_dirs(document, path):
    configured = _string_list(document, "dirs", path)
    if configured is None:
        return [name for name in DEFAULT_DIRS if os.path.isdir(name)]
    for name in configured:
        if not os.path.isdir(name):
            sys.exit(
                f"error: dirs に指定されたディレクトリが存在しません: {name}\n"
                f"  {path} の dirs を確認してください"
            )
    return list(configured)


def _resolve_extensions(document, path):
    configured = _string_list(document, "extensions", path)
    if configured is None:
        return list(DEFAULT_EXTENSIONS)
    return list(configured)


def _resolve_exclude(document, path):
    configured = _string_list(document, "exclude", path)
    if configured is None:
        return []
    for name in configured:
        if not os.path.isfile(name):
            sys.exit(
                f"error: exclude に指定されたファイルが存在しません: {name}\n"
                f"  {path} の exclude を確認してください"
            )
    return list(configured)


def _resolve_exceptions(document, path):
    """クライテリア名 -> {相対パス: 下限値(float)} を返す。"""
    section = document.get("exceptions")
    if section is None:
        section = {}
    if not isinstance(section, dict):
        sys.exit(f"error: {path} の exceptions はマッピングである必要があります")

    unknown = sorted(set(section) - set(CRITERIA))
    if unknown:
        sys.exit(
            f"error: {path} の exceptions に未知のクライテリアがあります: {', '.join(unknown)}\n"
            f"  使用できるのは {', '.join(CRITERIA)} のみです"
        )

    result = {}
    for criterion in CRITERIA:
        entries = section.get(criterion)
        if entries is None:
            entries = {}
        if not isinstance(entries, dict):
            sys.exit(
                f"error: {path} の exceptions.{criterion} はマッピングである必要があります"
            )
        floors = {}
        for source_path, floor in entries.items():
            if not isinstance(source_path, str):
                sys.exit(
                    f"error: {path} の exceptions.{criterion} のキーは"
                    f"文字列（相対パス）である必要があります: {source_path!r}"
                )
            if isinstance(floor, bool) or not isinstance(floor, (int, float)):
                sys.exit(
                    f"error: {path} の exceptions.{criterion}[{source_path}] は"
                    f"数値（下限値%）である必要があります: {floor!r}"
                )
            floors[source_path] = float(floor)
        result[criterion] = floors
    return result


def load_config(path=DEFAULT_CONFIG_PATH):
    """設定を解決して返す。

    戻り値:
        {
          "dirs": [...],                 # 検証済み（存在するディレクトリのみ）
          "extensions": [...],           # ドット無しの拡張子
          "exclude": [...],              # 計測対象から外すファイル（存在確認済み）
          "exceptions": {"mcdc": {...}, "bc": {...}, "rc": {...}},
        }
    """
    document = _load_document(path)
    dirs = _resolve_dirs(document, path)
    extensions = _resolve_extensions(document, path)

    if not dirs or not extensions:
        sys.exit(
            "error: 走査対象のディレクトリまたは拡張子が空です\n"
            f"  ディレクトリ: {' '.join(dirs) or '(なし)'}"
            f" / 拡張子: {' '.join(extensions) or '(なし)'}"
        )

    exclude = _resolve_exclude(document, path)
    exceptions = _resolve_exceptions(document, path)

    conflicts = sorted(
        {name for floors in exceptions.values() for name in floors} & set(exclude)
    )
    if conflicts:
        sys.exit(
            f"error: exclude と exceptions の両方に指定されたファイルがあります: "
            f"{', '.join(conflicts)}\n"
            f"  {path} を確認してください"
        )

    return {
        "dirs": dirs,
        "extensions": extensions,
        "exclude": exclude,
        "exceptions": exceptions,
    }


def main():
    options = ("--dirs", "--extensions", "--exclude")
    if len(sys.argv) != 2 or sys.argv[1] not in options:
        sys.exit(f"usage: {sys.argv[0]} {' | '.join(options)}")

    config = load_config()
    for value in config[sys.argv[1][2:]]:
        print(value)


if __name__ == "__main__":
    main()
