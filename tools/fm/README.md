# tools/fm — MSX-MUSIC（FM音源）の識別用ROM

`fmbios.rom`は、FM音源（MSX-MUSIC、YM2413）を持たないMSXで、VZ80が合成するFM音源をソフトに見つけてもらうための16KBのROMです。

FM音源に対応したソフトの多くは実行中のMSXにFM音源が搭載されているかを各スロットの401Chに`OPLL`文字列があるかどうかで判断し、さらに4018hの文字列で`APRL`（内蔵）または`PAC2`（FM-PAC）を判別します。  

このROMは4018hから`APRLOPLL`文字列が置かれているのでスロットにマウントしておくとこのタイプのソフトでFM音源があると認識され、VZ80が合成するFM音源を使えるようになります。

## 使い方

1. `fmbios.rom`をSDカードに置きます。
2. Web UIのスロット設定で、空いているスロットにマウントします（4000h〜7FFFhの16KB）。
3. `FM音源設定`が`自動`か`VZ80`になっていることを確かめ、MSXを再起動します。

turboRモードでファームウェアROMを使用する場合はMSX-MUSICのROMをVZ80がスロット0-2に出すので、このROMは不要です。

## 入っているもの

- 識別文字列`APRLOPLL`（4018h）
- FM BIOSの入口（公開されている仕様の番地に、仕様から書き起こしたもの。元のROMのコードやデータは含みません）
  - 4110h `WRTOPL`: レジスタに1バイト書く（A = レジスタ、E = データ）
  - 4113h `INIOPL`: 全チャンネルを止める
  - 4122h `TSTBGM`: 常にA = 0（演奏していない）
  - 411Ch `RDDATA`: バッファを0で埋める（ROM音色のデータは入っていません）
  - 4116h `MSTART` / 4119h `MSTOP` / 411Fh `OPLDRV`: 何もせずに戻る

## できないこと

- FM BASIC（`CALL MUSIC`、`PLAY #2`）は使えません。
- FM BIOSの演奏ルーチン（`MSTART`）を使用するソフトでは動作しません。

## ビルド

```sh
python3 tools/fm/build.py     # SDCC の sdasz80 / sdldz80 が要ります: brew install sdcc
```
