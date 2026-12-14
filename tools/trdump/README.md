# tools/trdump — MSX turboRの内蔵ROM吸い出し

MSXturboR（FS-A1ST / FS-A1GT）の内蔵ROMをファイルに書き出すMSX-DOS用プログラムです。  
VZ80のturboRモード（[docs/turbor.md](../../docs/turbor.md)）に必要な4本をそのまま作ります。turboR以外のMSXでも動きます。

ビルド済みの`TRDUMP.COM`は[release/msx/TRDUMP.COM](../../release/msx/TRDUMP.COM)にあります。

## 使い方

turboRでMSX-DOS（内蔵のDOS2でも、Nextorでも）を立ち上げ、`TRDUMP.COM`のあるディスクで実行します。

```
TRDUMP          BIOS ROM（MAIN.ROM（32 KB）、SUB.ROM（16 KB）、KANJI.ROM（32 KB）、TITLE.ROM（16 KB））をカレントドライブに書く
TRDUMP ALL      ROMの入っている 16 KB の区画をすべて S<p><s>P<n>.ROM として書き、表を出す
TRDUMP FIRM     内蔵ROM全体（スロット 3-3 の Panasonic マッパ経由）を A1GTFIRM.ROM（FS-A1GT、4 MB）または A1STFIRM.ROM（FS-A1ST、2 MB）に書く
```

### TRDUMPの出力物

#### BIOS ROM

- `MAIN.ROM`: BIOSとMSX-BASIC（BIOSが動いているスロット, ページ0〜1）
- `SUB.ROM`: SUB ROM（SUB ROMのスロット, ページ0）
- `KANJI.ROM`: 漢字ドライバ / 漢字BASIC（SUB ROMのスロット, ページ1〜2）
- `TITLE.ROM`: TITLE ROM（起動時のタイトル表示。スロット0-3, ページ1）

4本をそのままの名前でVZ80のSDカードの`/vz80/turbor/`に置きます。  
ディスクに96KBの空きが必要です。

#### ファームウェアROM

実行する機種によって以下のいずれかが出力されます。

- `A1STFIRM.ROM`: FS-A1ST、2MB
- `A1GTFIRM.ROM`: FS-A1GT, 4MB

どちらかのファイルをSDカードの`/vz80/turbor/`に置きます。
カレントディレクトリに2MB/4MBの空きが必要です。

## 起動ディスク（trdump.dsk）

`trdump.dsk`（[release/msx/TRDUMP.DSK](../../release/msx/TRDUMP.DSK)）は`TRDUMP.COM`の入った2DD（720KB）のイメージです。ブートセクタが`TRDUMP.COM`をディスクROMのBDOSで直接読み込んで実行します。  
起動するとメニューが表示されます。

```
1:MAIN/SUB/KANJI/TITLE
2:ALL
```

`1`でBIOS ROM（`MAIN.ROM` / `SUB.ROM` / `KANJI.ROM` / `TITLE.ROM`）、`2`で`TRDUMP ALL`（全区画）をこのディスク自身に書き出します。作業が完了したらディスクを抜いてリセットしてください。
ディスク容量の制限により、ファームウェアROMのダンプには使えません。

## ビルド

Nestor80（`N80`）が必要です: https://github.com/Konamiman/Nestor80/releases

```sh
N80=/path/to/N80 sh tools/trdump/build.sh      # tools/trdump/trdump.com
python3 tools/trdump/mkdisk.py                 # tools/trdump/trdump.dsk（trboot.s を SDCC の sdasz80 / sdldz80 で組む: brew install sdcc）
```

`mkdisk.py`に続けてファイル名を渡すと、そのファイルもイメージに入ります。

`tests/host/trdump_sim`は、この.COMをVZ80のZ80コア上で偽のMSX-DOSとスロットを相手に走らせて、書き出したファイルを確かめるシミュレータです（`make trdump_sim`）。
