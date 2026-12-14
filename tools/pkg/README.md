# tools/pkg — ファームウェアパッケージ（.vzp）

RP2350のUF2とESP32-C3のアプリイメージを1つのファイル`vz80-X.Y.Z.vzp`にまとめるスクリプトです。Web UIの「ファームウェア」、`tools/ota/vz80ota.py`、SDカードのルートに置く自動更新（0.6.0以降）は、いずれもこの形式を受け取ります。

## 形式

64バイトのヘッダに続けてRP2350のUF2、ESP32のアプリの順に連結したものです。

| オフセット | 内容 |
|---|---|
| 0 | `VZP1`（マジック）、ヘッダ長64 |
| 8 | 版のラベル（24バイト、`VERSION`の文字列） |
| 32 | RP2350部分のオフセット・長さ・チェックサム |
| 44 | ESP32部分のオフセット・長さ・チェックサム |
| 56 | フラグ（未使用）、ヘッダのチェックサム |

チェックサムは`s = s * 31 + byte`の32ビット和です。受け取る側（`firmware/esp32c3/main/web.c`の`fw_check_header` / `fw_install`）はヘッダを検証してから、RP2350部分をlink経由でスロットBにお試し書き込みし、ESP32部分を空いているOTAスロットに書いて再起動します。SDからの自動更新はラベルの版が動作中より新しいときだけ書き込まれます。

## ビルド

先に両方のファームをビルドしておきます（`README.md`の「ビルド」を参照。版は`VERSION`の1行で決まります）。

```sh
python3 tools/pkg/mkpkg.py $(cat VERSION) firmware/rp2350/build/vz80.uf2 firmware/esp32c3/build/vz80-esp.bin vz80-$(cat VERSION).vzp
```

できた`.vzp`は次のどれかで書き込みます。

- Web UIの「ファームウェア」でファイルを選んで「適用+再起動」。
- `python3 tools/ota/vz80ota.py <ip> pkg vz80-X.Y.Z.vzp`。
- SDカードのルートに置く。起動時、起動後にSDカードを刺した時、Web UIなどから更新された場合、30秒ごとのポーリングで発見された時に書き込まれます。
