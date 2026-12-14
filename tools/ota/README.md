# tools/ota — Wi-Fi経由のファームウェア更新

ESP32のHTTP APIにファームを送るスクリプトです。  
Web UIの「ファームウェア」と同じ経路を、コマンドラインから使えます。  

## 使い方

```sh
python3 tools/ota/vz80ota.py <ip addr> pkg release/vz80-X.Y.Z.vzp     # RP2350 + ESP32 をパッケージで（/api/fw）
python3 tools/ota/vz80ota.py <ip addr> rp  firmware/rp2350/build/vz80.uf2   # RP2350 だけ（/api/rp-fw）
python3 tools/ota/vz80ota.py <ip addr> esp firmware/esp32c3/build/vz80-esp.bin   # ESP32 だけ（/api/esp-fw）
```

`<ip addr>`はVZ80のIPアドレス。

## 動作

- **pkg**: ESP32がヘッダを検証し、RP2350部分をlink経由でスロットBに書いてRP2350を再起動（テスト起動）、続けてESP32部分を空いているOTAスロットに書いてESP32自身を再起動します。応答は「ok X.Y.Z installed (...)」。
- **rp**: RP2350だけをスロットBに書いて再起動します。
- **esp**: ESP32だけをOTAスロットに書いて再起動します。

RP2350の新しい版は「テスト起動」で起動し、20秒問題なく動けば自動で確定（スロットAにコピー）、起動に失敗すれば元の版に戻ります。ESP32も同様に、起動後に確定するまではロールバックの対象です。Web UIの「この版に確定」「元に戻す」で手動でも操作できます。

RP2350を更新するとMSXは再起動します。
