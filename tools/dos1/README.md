# tools/dos1

MSX-DOS 1のディスクROM（16KB、内蔵FDD用）を自分のMSXから吸い出し、FDCドライバの部分だけを
VZ80の仮想ドライブ用ドライバ（`vz80dos1.s`）に差し替えたROMを作ります。  
NextorのDOS 1モードで起動しないディスクを起動する時に使用します。

作成したROMをSDカードの`/vz80/DOS1.ROM`に置き、ドライブ設定の`ディスクシステム`でDOS 1を選択すると、内蔵FDDやそのFDCエミュレーションを使わずに、DOS 1カーネルからVZ80の仮想FDD（V1、V2 …）をA: / B: として使えます。Disk BASIC、`CALL FORMAT`、ブートセクタから起動するゲームが動きます。

## 手順

1. ディスクROMを吸い出す
   * [tools/trdump](../trdump/README.md)の`TRDUMP ALL`をMSX-DOS上で実行すると、
    `ROM (AB header)`と表示された区画がファイルになります。ディスクROMはDisk BASICの入っている
    16KBの区画です（HB-F1XDJではスロット3-2ページ1 → `S32P1.ROM`）。
2. パッチROMを作る
   * SDCCの`sdasz80` / `sdldz80`が必要です: `brew install sdcc`

      ```sh
      python3 tools/dos1/mkdos1rom.py S32P1.ROM DOS1.ROM
      ```

      カーネルの配置（4010hのジャンプ表、初期化ルーチンがドライバを呼ぶ3か所、OEM命令のフック、
      GETWRK、DPB表、ブートセクタの雛形）を確かめてから書き換えます。違う配置のROMは拒否します。
3. できたROMをSDカードの`/vz80/DOS1.ROM`に置き、ドライブ設定の`ディスクシステム`でDOS 1を選択してMSXを再起動します。Nextorと同時には使えません。

## クリーンルームのDOS 1カーネル（`kernel.s` → `VZ80DOS1.ROM`）

吸い出し元のディスクROMを持っていない機種（FDDなしのMSX2など）のために、MSX-DOS 1互換のディスクROMを
一から書いたものです。  

`python3 tools/dos1/mkkernel.py`で`VZ80DOS1.ROM`ができます。SDカードの`/vz80/`に置き、ドライブ設定の`ディスクシステム`でDOS 1を選択してMSXを再起動します。

### できること

- DOS形式のディスク（ブートセクタがEBh/E9hで始まる）からの起動。本物のカーネルと同じ手順で、C000hに
  ブートセクタを読み、C01EhをCy = 0で一度呼んでから、ページ0をRAMにしてBIOS入口のスタブ（000Ch /
  0014h / 001Ch / 0024h / 0030h / 0038h）を置き、Cy = 1、HL = DISKVE（F323h）、DE = F368hで飛び込みます。
- BDOS（F37Dh）: コンソール（01h〜0Bh）、0Ch、0Dh、0Eh、19h、1Ah、1Bh、FCBのオープン（0Fh）、クローズ、
  検索（11h/12h）、順次読み（14h）、ランダム読み（21h）、ファイルサイズ（23h）、ランダムレコード設定（24h）、
  ランダムブロック読み（27h）、絶対セクタの読み書き（2Fh/30h）。書き込み系のFCB関数（15h/16h/22h/26h/28h）
  と削除・改名はエラーを返します。
- 4010h〜401Fhのドライバ入口（DSKIOなど）とPHYDIO（H_PHYD）。
- メモリ配置は2ドライブ機のMSX-DOS 1と同様です。
  - HIMEM DE78h、DPB F196h/F1ABh、セクタバッファEF96h、FATバッファ、固定ワークエリアF1C9h〜F37Fh、RAMAD0〜3 / MASTER / DRVTBL / SDOSON / SDOSOF / XFER
- システムファイルのないディスクや起動コードのないディスクでは、普通のMSX-BASICに戻ります
  - Disk BASICは含みません

### できないこと

* MSXDOS.SYSからのDOSの起動（Nextorを使ってください）
* Disk BASIC
* FCBでの書き込み
* 他のディスクインタフェースとの共存。
