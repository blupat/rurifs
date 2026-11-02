# blurayfs

blurayfs は、Blu-ray ディスク（BD-ROM / BD-R / BD-RE）を Linux でマウントし、
中のファイルを普通のファイルと同じように読めるようにするツールです。
マウントには FUSE を使うため、root の権限は要りません。

現在は読み取り専用です。書き込み（記録）への対応は今後予定しています。

## 動作要件

| 項目 | 要件 |
|------|------|
| OS | Ubuntu 24.04 LTS（x86_64） |
| ドライブ | Blu-ray ドライブ。`/dev/sr0` のようなブロックデバイスノードで使う |
| 権限 | ドライブのデバイスノードのグループ（Ubuntu では `cdrom`）に属していること |
| 実行に要るパッケージ | `fuse3` |
| ビルドに要るパッケージ | `cmake`（3.20 以上）・`ninja-build`・`clang-20`・`libfuse3-dev`・`libgtest-dev` |
| ディスクの形式 | UDF 2.50 / 2.60 で、Metadata Partition を使って記録されたもの |

これ以外の形式（Metadata Partition を使わない UDF、UDF 以外の形式など）のディスクは、
マウントできず、理由が表示されます。

`cdrom` グループに入るには、次を実行してからログインし直します。

    sudo usermod -aG cdrom $USER

`clang-20` は、LLVM の apt リポジトリ（https://apt.llvm.org/）から入れます。

## ビルドとインストール

    git clone <リポジトリの URL>
    cd blurayfs
    cmake --preset release
    cmake --build --preset release

できたバイナリ（`blurayfs`）は `build-release/src/` にあります。どこからでも使えるようにするには、
次のようにコピーします。

    sudo install -m 755 build-release/src/blurayfs /usr/local/bin/

## クイックスタート

1. 必要なパッケージを入れ、`cdrom` グループに入ります（入った後はログインし直します）。

       sudo apt-get update
       sudo apt-get install -y cmake ninja-build libfuse3-dev libgtest-dev fuse3 wget
       wget https://apt.llvm.org/llvm.sh
       chmod +x llvm.sh
       sudo ./llvm.sh 20
       sudo usermod -aG cdrom $USER

2. 「ビルドとインストール」の手順でビルドし、インストールします。

3. ディスクをドライブに入れ、マウントします。

       mkdir -p ~/bd
       blurayfs /dev/sr0 ~/bd

   ディスクを読めるようになるまで待ち（最大 90 秒）、マウントが終わるとコマンドが戻ります。
   マウントできなかったときは理由が表示されます。

4. 中のファイルを読みます。

       ls ~/bd

5. 使い終わったらアンマウントします。

       fusermount3 -u ~/bd

すべてのオプションは `blurayfs --help` で確かめられます。

## 自動マウントを止める

デスクトップ環境（GNOME など）は、ディスクを入れると自動でマウントします。
先にデスクトップ環境がマウントすると、blurayfs は次の表示でマウントに失敗します。

    blurayfs: device_busy: cannot open device: /dev/sr0
    blurayfs: the device is held by another process; try 'findmnt' or 'lsof' on the device, or check for an automount unit

GNOME では、次のコマンドで自動マウントを止められます。

    gsettings set org.gnome.desktop.media-handling automount false

すでにマウントされている場合は、`findmnt /dev/sr0` でマウント先を確かめ、
アンマウントしてから blurayfs でマウントし直します。

## ほかのユーザーから読めるようにする

既定では、マウントしたユーザーだけがファイルを読めます。ほかのユーザーからも
読めるようにするには、`-o allow_other` を付けます。

    blurayfs -o allow_other /dev/sr0 ~/bd

root 以外のユーザーがこのオプションを使うには、`/etc/fuse.conf` に次の 1 行が要ります。

    user_allow_other

`-o allow_other` を付けたときに誰が読めるかは、ファイルの所有者とアクセス権で決まります。
blurayfs は、所有者とアクセス権をディスクに記録された値で見せ、読めるかどうかの判定はカーネルが行います。
ディスクに記録された値を使わずに所有者を決めるには `-o uid=` / `-o gid=` を、
アクセス権を絞るには `-o umask=` / `-o fmask=` / `-o dmask=` を使います。
ディスク上の setuid / setgid / sticky ビットは、常に落とします。

## 知っておくべき制限

### ほかのプロセスからのドライブへの命令は防げない

マウントしている間、blurayfs はドライブのデバイスノードを排他的に開きます。
これにより、ほかのプロセスが同じドライブをマウントすることは防げます。
しかし、デバイスノードを開ける権限を持つプロセスが、ドライブへ直接命令（`ioctl(SG_IO)`）を
送ることは防げません。これに root の権限は要らず、ドライブのグループ（`cdrom` など）に
属していれば送れます。

ドライブをほかの利用者に触らせたくない場合は、デバイスノードの所有者とアクセス権を、
使う利用者だけに絞ってください。

### コピープロテクト

blurayfs はコピープロテクト（AACS、BD+ など）を扱いません。
ディスクに記録されたバイト列をそのまま返し、復号は上位のアプリケーションが行います。

## 免責事項

blurayfs は「現状のまま（AS IS）」提供します。明示か黙示かを問わず、いかなる保証もしません。
blurayfs を使ったことによって生じた、ディスク・ドライブ・データの破損や消失、
その他の損害について、作者は一切の責任を負いません。
大切なデータを扱う前には、必ずバックアップを取ってください。

## ライセンス

MIT License です。全文は [LICENSE](LICENSE) にあります。
