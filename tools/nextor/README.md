# tools/nextor — VZ80用Nextorドライバ

NextorカーネルにVZ80の仮想ドライブ（仮想FDD / 仮想HDD）を見せるデバイスベースドライバと、カーネルと結合してROMにするスクリプトです。できた`nextor-vz80.rom`をSDカードに置いてスロットにマウントすると、VZ80の仮想ドライブがNextorのドライブ（A:、B:、…）になります。

| ファイル | 内容                                                                                                                          |
|---|-----------------------------------------------------------------------------------------------------------------------------|
| `vz80drv.mac` | ドライバ本体。RP2350がI/Oポート40h〜4Chに出す「VZ80ディスクポート」を叩くだけで、機種に依存しません。基板が名乗るユニット数と種類の分だけデバイスを名乗り、Nextorがその順にドライブ文字を付けます。       |
| `mknexrom.py` | カーネル本体（`Nextor-2.1.2.base.dat`）とドライバのバイナリを、Nextor 2.1 Driver Development Guideの手順どおりに結合して128KB（ASCII 16Kマッパ）のROMにします。 |
| `build.sh` | 上記2つを使用してnextor-vz80.romを生成するビルドスクリプト。                                                                                    |

## ビルド

必要なもの:

- Nestor80（`N80`）: https://github.com/Konamiman/Nestor80/releases
- Nextor 2.1.2のカーネル本体`Nextor-2.1.2.base.dat`: https://github.com/Konamiman/Nextor/releases

```sh
N80=/path/to/N80 BASE=/path/to/Nextor-2.1.2.base.dat sh tools/nextor/build.sh
```

`tools/nextor/nextor-vz80.rom`が生成されます。  
SDカードの`/vz80/nextor-vz80.rom`に置くと、Web UIの「ドライブ設定」の「仮想FDDを追加」が使えます。  
