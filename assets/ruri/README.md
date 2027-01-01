# るり

<p align="center">
  <img src="rurifs_mascot.png" alt="ディスクを抱えたラッコのるり" width="360">
</p>

rurifs のマスコットの、ラッコの女の子。
お気に入りのディスクを、いつも大事に抱えています。

ラッコがお気に入りの石を手放さないように、るりはディスクを手放しません。
光ディスクに書き込むという文化が、波の向こうに消えてしまわないように。
今日も海にぷかぷか浮かびながら、大切な記録を守っています。

## Meet Ruri

Ruri is the sea otter mascot of rurifs, and she never lets go of her disc.

Just as a sea otter holds on to a favorite stone, Ruri holds on to her disc,
so that the art of writing to optical media doesn't drift away with the tide.

## 動画

<p align="center">
  <a href="rurifs_ruri.mp4"><img src="rurifs_title.png" alt="rurifs - Keeping the art of disc writing alive." width="720"></a>
</p>

[るりの紹介動画（30 秒）](rurifs_ruri.mp4)

## ファイル

| ファイル | 内容 |
|---------|------|
| `rurifs_mascot.png` | るりの絵（720 × 720、背景は透明） |
| `rurifs_title.png` | タイトル画像（1280 × 720） |
| `rurifs_ruri.mp4` | 紹介動画 |
| `rurifs_mascot.py` | るりの絵を作る Blender のスクリプト |
| `rurifs_movie.py` | 紹介動画を作る Blender のスクリプト |

## 絵と動画の作り方

Blender 5.2 を使います。2 つのスクリプトは同じディレクトリに置きます。

絵は、次のコマンドで `rurifs_mascot.png` として書き出されます。載せている絵は、これを 720 × 720 に切り抜いたものです。

    blender -b -P rurifs_mascot.py -- --render

動画は、次のコマンドで `rurifs_ruri.mp4` として書き出されます。

    blender -b -P rurifs_movie.py -- --render

タイトル画像は、次のコマンドで書き出される静止画のうち、29 秒の場面（`preview_29s.png`）を 1280 × 720 に縮小したものです。

    blender -b -P rurifs_movie.py -- --preview
