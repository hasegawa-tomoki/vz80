# tools/flash — USB経由のESP32-C3書き込み

RP2350のコンソール（USB CDC）を通してESP32をダウンロードモードに入れ、RP2350の`esp bridge`（USBとESPのUARTをつなぐモード）越しにesptoolで書き込みます。    
ESP32に何も書き込まれていない状態でのみ必要です。

## 前提

- RP2350にVZ80のファームが入っていること。
- ESP-IDFが入っていて、`~/.espressif/python_env/*/bin/python`にesptoolがあること。
  - ESP-IDFの環境なら自動で見つけます。別の場所なら`--python`で指定してください。
- ESP32側のファームをビルド済みであること（`firmware/esp32c3/build/`）。

## 使い方

```sh
python3 tools/flash/espflash.py firmware/esp32c3/build                 # ブートローダ + パーティション + アプリ（初回や全消去後）
python3 tools/flash/espflash.py --app-only firmware/esp32c3/build      # アプリだけ（NVS の Wi-Fi 設定などを残す）
python3 tools/flash/espflash.py --both-slots firmware/esp32c3/build    # 両方の OTA スロットにアプリを入れて ota_0 から起動
```

USBポートは`/dev/cu.usbmodem*`を自動で選びます（複数あるときは`--port`で指定）。  
パーティション配置は`firmware/esp32c3/partitions.csv`で指定します（ota_0が0x10000、ota_1が0x200000）。

## 手順

1. コンソールに`esp dl`を送り、ESP32をENとIO9でダウンロードモードに入れる（ROMの"waiting for download"を確認）。
2. `esp bridge 120000`でブリッジを開き、esptoolを`--before no_reset --after no_reset`で実行。
3. 終わったら0x1Dを3回送ってブリッジを閉じ、`esp reset`でESP32を通常起動させる。

書き込み後は`python3 tools/console/vz80ctl.py espstatus`でESP32の版とWi-Fiの状態が見えます。

## RP2350側の書き込み

RP2350は`picotool`で書込します。  
VZ80のファームが起動していてUSBシリアルが見えている基板なら`picotool load -f -v firmware/rp2350/build/vz80.uf2`で書込が完了します。  
USBシリアルが見えない基板はBOOTボタンを押しながらPCにUSBを接続するとRP2350のドライブが認識されるので`picotool load -v ... && picotool reboot`とするとファームウェアを書込できます。    
他のファームウェアが残っている基板は先に`picotool erase -a`してファームウェアを削除してください。  
