# turboRモード

VZ80を、ソフトから見てMSXturboRに近づける機能です。
turboRのBIOSが起動し、R800の命令とturboR固有のポートが使えるところまでをサポート範囲にします。

## 用意するもの

turboRモードを有効にするにはturboR実機のファームウェアROMまたはBIOS ROMが必要です。
ファイルは`A1GTFIRM.ROM` → `A1STFIRM.ROM` → BIOS ROMの順に検索/使用されます。

### ファームウェアROM

turboRの内蔵ROMは物理的に1本（GT 4MB、ST 2MB）で実装されており、それを1ファイルにダンプしたものです。
ファームウェアROM（`A1GTFIRM.ROM`（FS-A1GT、4MB）または`A1STFIRM.ROM`（FS-A1ST、2MB））をSDカードの`/vz80/turbor/`に置くとturboRモードを有効にできます。  
この方法ではMSX-JEも使えます。

turboR実機のMSX-DOSで`TRDUMP.COM FIRM`を実行するとファームウェアROMが出力されます。

### BIOS ROM

以下の4本のファイルをSDカードの`/vz80/turbor/`に置くとturboRモードを有効にできます。  
この方法ではMSX-JEは使えません。

| ファイル名 | サイズ | 内容 |
|---|---|---|
| MAIN.ROM | 32KB | BIOS + MSX-BASIC 4.0（スロット0-0、0000h〜7FFFh） |
| SUB.ROM | 16KB | SUB ROM（スロット3-1、0000h〜3FFFh） |
| KANJI.ROM | 32KB | 漢字ドライバ / 漢字BASIC（スロット3-1、4000h〜BFFFh） |
| TITLE.ROM | 16KB | 起動時のタイトル表示（スロット0-3、4000h〜7FFFh） |

turboR実機のMSX-DOSで`TRDUMP.COM`を実行すると、`MAIN.ROM` / `SUB.ROM` / `KANJI.ROM` / `TITLE.ROM`が出力されます。

### TRDUMP.COM

`TRDUMP.COM`は`release/msx/`にあります。
起動ディスクのイメージ`release/msx/TRDUMP.DSK`もあります。そのまま起動でき、メニューの`1`でBIOS ROMをそのディスクに書き出します。`TRDUMP.DSK`はディスクの容量の制約でBIOS ROMの吸い出しにしか使用できません。
ファームウェアROMを吸い出す場合は、MSX-DOS2などで2MB/4MBのファイルが出力できるメディア上で`TRDUMP.COM`を実行してください。

## 設定

1. ファームウェアROMまたはBIOS ROMのダンプファイルをSDカードの`/vz80/turbor/`に置きます。
2. Web UIの「CPU設定」で「機種」をturboRにします。右に表示される「設定」ボタンを押すとROMの使用状況が表示されます。
3. MSXを再起動します。

turboRモードにすると、メインメモリが実機の容量（FS-A1GTのファームウェアROMでは512KB、それ以外は256KB）より小さい場合は、自動でその容量に設定されます。

## 中で何をしているか

- **turboRメモリマップの再現**: BIOS ROMを使用した場合、スロット0-0にMAIN ROM、スロット3-1にSUB ROMと漢字ドライバ、スロット0-3にタイトル表示ROMをマップします。ファームウェアROMを使用した場合は、これらをファームウェアROMから切り出してマップします。さらにスロット3-3のHB-F1XDJのFM-BASICを隠し、そこにファームウェア全体をPanasonicマッパのカートリッジとして載せます。スロット0-2が空いていれば、turboRのMSX-MUSIC ROMもマップします。
- **MSX-JEの学習とユーザー辞書はSDカードに残ります**: ファームウェアROMのSRAM（32KB）を、ROMと同じ場所の`<ROM 名>.srm`（例: `A1GTFIRM.ROM.srm`）に保存します。書き込みが5秒止まった時点で保存し、次の起動で読み戻します。
- **S1990**: ポートE4h（レジスタ番号）/ E5h（データ）。レジスタ6のCPU選択（bit 5: 1 = Z80）とROM / DRAMモード（bit 6）を受け付け、`GETCPU`に返します。DRAMモードは「ROMの内容をRAMに写して速くする」仕組みですが、VZ80のROMは最初からSRAMにあるので、モードを覚えるだけで済ませています。
- **タイマ**: ポートE6h / E7hの16ビットフリーランカウンタ（255.68kHz）。E6hへの書き込みでクリアされます。
- **PCM**: ポートA4h / A5h。A5hのbit 0は15.75kHzのサンプル周期ごとに立ちます。A4hに書いた値は、A5hのbit 1（出力有効）が立っていれば基板V2.0の音声出力（J3）へ流れます（基板V1.0では受け取るだけ）。A/D（録音）は無音を返します。
- **ポーズ / LED**: ポートA7h。読み出しは0（ポーズ解除）、書き込みは捨てます。

## できないこと

- **VDP**: VDP機能は拡張できないため、MSX2機で使用する場合はV9958由来の画面モードは使用できません。
- **MSX-DOS2**: turboRのMSX-DOS2はFS-A1ST/GTのFDC前提のため、VZ80では動作しません。Nextorを使用してください。
- **内蔵ソフト**: A1 Cockpit, MSX-Viewは起動しません。
