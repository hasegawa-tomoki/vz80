# tools/console — USBコンソール

VZ80のRP2350はUSB-CにUSBシリアル（CDC）のコンソールを出しています。普段の操作はWeb UIで足りますが、Wi-Fiが使えないときの設定や復旧、デバッグにはこのコンソールを使います。同じコマンドはWeb UIの「コンソール」欄や`POST /api/cmd`からも使えます。

## つなぐ

VZ80のUSB-CとPCをUSBケーブルでつなぎます。USBから給電されるので、MSXに挿していない基板単体でも動きます。

- macOS: `/dev/cu.usbmodemXXXX`。初めてつないだときは「アクセサリの接続を許可しますか」のダイアログを許可するまでポートが現れません。
- Windows: デバイスマネージャの「ポート(COMとLPT)」に`USB シリアル デバイス (COMn)`。ドライバは不要です。
- Linux: `/dev/ttyACM0`など。ユーザーを`dialout`グループに入れます。

速度は何でも構いません（USBなので無視されます）。改行はCRかLF。つながると`> `のプロンプトが出ます。

```sh
screen /dev/cu.usbmodemXXXX                      # 終了は Ctrl-A → k → y
python3 tools/console/vz80ctl.py info            # このディレクトリのスクリプト（下記）
```

WindowsはTera TermかPuTTYで該当のCOMポートを開きます。

## vz80ctl.py

コマンドを送って応答を表示するだけのスクリプトです。引数はコマンドとして順に送られます。スペースを含むコマンド（`fd V1 virtual 3`など）は引用符で1引数にしてください。

```sh
python3 tools/console/vz80ctl.py info                     # ボード情報を表示
python3 tools/console/vz80ctl.py jstatus                  # 状態を JSON で
python3 tools/console/vz80ctl.py espstatus                # ESP32 の版と Wi-Fi の状態
python3 tools/console/vz80ctl.py fd cart shelf            # 続けて複数のコマンド
python3 tools/console/vz80ctl.py "fd V1 virtual 3"        # スペースを含むコマンド
python3 tools/console/vz80ctl.py --port /dev/cu.usbmodem101 help
```

## コマンド一覧

`help`で同じ一覧が出ます。「停止中」とあるものは`stop`でZ80を止めてから使います（`run`で再開）。引数の`ADDR`、`OFF`、`PORT`、`VAL`は16進です。

### 状態

| コマンド | 内容 |
|---|---|
| `help` | コマンド一覧 |
| `info` | ファームウェアの版、チップID、クロック、温度 |
| `status` | MSXの稼働状態（run、bus、faultなど） |
| `jstatus` | 状態をJSONで。`fw`が版、`crash`が直前の異常終了の記録、`slot`が動作中のファームウェアスロット |
| `espstatus` | ESP32の版、Wi-Fiのモード（`sta`接続 / `ap`設定用アクセスポイント）、IP、空きヒープ |
| `slot` | 動作中のファームウェアスロット（A = 確定版、B = テスト起動中） |
| `slotmap` | スロット × サブスロット × ページの割り当てをJSONで |
| `shelf` | キャッシュ（SDカードのROM / FDD / HDDイメージのフラッシュ上のコピー）の一覧 |
| `fd` | ドライブの一覧（JSON） |
| `cart` | 仮想カートリッジの一覧（JSON） |
| `linkstat` | ESP32とのリンク（UART / SPI）のエラーと受信リングの状態 |
| `regs` | Z80レジスタ |
| `screen` / `jscreen` | テキスト画面（VRAMシャドウから。`jscreen`はJSON） |
| `vdpstate` / `vdpregs` | VDPレジスタとパレット（JSON）/ 観測したVDPレジスタ |
| `gpio` | バス側ピンのスナップショット |
| `pins [MS]` | NMI / INT / BUSRQ / RESETをMSミリ秒サンプリング |

### 設定

`set`と`vdpgap`、`refresh`の変更は`save`を打つまでフラッシュに保存されません。

| コマンド | 内容 |
|---|---|
| `set speed 0\|1\|2` | 0 = MSX等速、1 = Max、2 = MSXturboR相当 |
| `set sysclk MHZ` | RP2350のクロック（150 / 200 / 250 / 300）。起動に失敗すると自動で150に戻る |
| `set ram KB` | メインメモリ（メモリマッパ）の容量（64 / 256 / 512 / 1024）。次の起動から |
| `set vdpgap US` | VDPアクセスの最小間隔（µs）。画面が化けるときは大きく |
| `set refresh US` | リフレッシュの間隔（µs） |
| `set autostart 0\|1` | 電源投入時にZ80を自動で走らせるか |
| `set reset` | 設定を既定値に戻す |
| `save` | 設定をフラッシュに保存 |
| `vdpgap [US]` / `refresh [US]` | 現在値の表示と一時変更 |
| `board [auto\|1\|2]` | 基板の版（通常は自動判別）。`auto`で判別結果を消す |
| `link [uart\|spi]` | ESP32とのリンクの種類（V2.0はSPI）。通常は触らない |
| `wifi SSID PASS` | Wi-Fiの設定をESP32に保存して接続し直す（空白は使えない）。通常はSDカードの`vz80.cfg`で設定する |
| `wifi clear` | Wi-Fiの設定を消す |
| `led auto \| R G B` | ステータスLEDを自動 / 手動の色に |
| `locate [MS]` | LEDを白で点滅させて基板を探す |

### 実行制御

| コマンド | 内容 |
|---|---|
| `run` | Z80を走らせる（バスを有効にする） |
| `stop` | Z80を止める |
| `reset` | Z80とスロットモデルをリセット |
| `keys TEXT\|status\|cancel` | キー入力を送る（`\n`がEnter）。`status`で残り、`cancel`で中止 |
| `reboot` | RP2350を再起動する（MSXはBIOSから起動し直す） |
| `bootsel` | RP2350をUSBブートローダ（BOOTSEL）で再起動する |
| `esp reset` | ESP32だけを再起動する（MSXには影響しない） |

### ドライブとカートリッジ

マウントの変更はMSXの再起動後（`reboot`または電源の入れ直し）に反映されます。`I`はキャッシュの番号（`shelf`で確認）。

| コマンド | 内容 |
|---|---|
| `fd A\|B physical\|none\|virtual [I [wp]]` | ドライブA / Bを内蔵FDD / なし / 仮想（イメージI、`wp`で書き込み禁止）に |
| `fd V1.. virtual I [wp]` / `fd V1 eject` | Nextorの行にイメージをマウント / アンマウント |
| `fd swap X Y` | 行の入れ替え |
| `vd add fdd\|hdd` / `vd del N` / `vd order 1,2,..` | Nextorのドライブ行の追加・削除・並べ替え |
| `cart set CELL I [TYPE]` | スロットCELL（`1`、`2`、`0-1` ...）にROM Iをマウント。TYPE省略でマッパ自動判別（0自動1プレーン2 ASCII 8K 3 ASCII 16K 4コナミ5コナミSCC） |
| `cart eject CELL` | アンマウント |
| `cart learn CELL` | マッパの再判別 |
| `shelf put SIZE TYPE MTIME PATH` / `shelf get I` / `shelf del I` / `shelf type I T` / `shelf dirty I 0\|1` / `shelf find PATH` | キャッシュの操作（ESP32が使う。手で使うのは`del`と`type`くらい） |
| `fdsync` / `fddirty SHELF SECTOR` / `hdsync` / `hddirty SHELF BLOCK` | 仮想FDD / HDDの変更をカードへ書き戻すための内部コマンド（ESP32が使う） |

### ファームウェア

| コマンド | 内容 |
|---|---|
| `promote` | テスト起動中の版（スロットB）をスロットAにコピーして確定する |
| `fwup SIZE` | ESP32のリンク経由でRP2350のファームを受け取る（内部コマンド） |
| `esp dl` | ESP32をダウンロードモードで再起動する（USB書き込み用） |
| `esp bridge [IDLE_MS]` | USBとESP32のUARTを直結する。閉じるには0x1D（Ctrl-]）を3回送って300ms待つ |
| `esp log` | ESP32のログを表示 |
| `baud BPS` | ESP32リンクのUART速度を切り替える（内部コマンド） |

### デバッグ

| コマンド | 内容 |
|---|---|
| `watch [DIV] [io\|all]` | 動作中のバスを受動的にキャプチャ |
| `iotrace [N]` | 直近N件のI/Oアクセス |
| `fdtrace [N]` | 直近N件のFDCレジスタアクセス（7FF8-7FFF） |
| `vzlog` | vz80ディスクポートの直近のレジスタアクセス |
| `vdpcmds [N]` | 直近N件のエミュレートしたVDPコマンド |
| `pctrace on\|off\|dump [N]` | 全命令のPC / SPを記録 |
| `brk pc LO HI \| sp MIN \| off` | 条件でZ80を止める（`pctrace on`が必要） |
| `peek ADDR [LEN]` / `poke ADDR VAL...` | 物理アドレスの読み書き（停止中） |
| `speek ADDR [LEN]` | ページテーブル経由の読み出し |
| `ioread PORT [N] [GAP_US]` / `iowrite PORT VAL` | I/Oの直接読み書き（停止中） |
| `vram ADDR [LEN]` | VRAMシャドウの16進ダンプ |
| `vramdelta [full]` | 前回から変わったVRAMブロック（バイナリ、Web UIが使う） |
| `snapshot` | VDPからVRAM全体を読み戻す（停止中） |
| `slotscan` | 実機の全スロット / サブスロット / ページを探る（停止中） |
| `romcheck [fix]` | ROMキャッシュを実機から読み直して比較（停止中） |
| `romhex NAME OFF LEN` | キャッシュしたROMの16進ダンプ |
| `flashdump OFF [LEN]` / `far read ADDR [LEN]` / `far test ADDR` | フラッシュのダンプ（`far`は16MBより上） |
| `rpmem ADDR [LEN]` | RP2350メモリのダンプ |
| `qmi` / `atrans [BASE_KB SIZE_KB]` | QMI / XIPレジスタ、ATRANS0 |
| `flash` / `psram [BYTES] [nocache]` / `psram init CLKDIV` | フラッシュのJEDEC ID、PSRAMのテストと初期化 |
| `sram` | 64KiB SRAMのパターンテスト（停止中） |
| `bus` / `z80bench [TSTATES]` | バスエンジンのベンチ / バスなしのコア速度 |
| `audio tone HZ [LEVEL] \| off` | V2.0のテストトーン |
| `espstate up\|joining\|unset` | ESP32がLEDの状態を伝えるための内部コマンド |

## ファームウェアの更新

通常はWeb UIの「ファームウェア」か、microSDカードのルートに`vz80-X.Y.Z.vzp`を置く自動更新を使います。Wi-Fi経由のコマンドライン版は[tools/ota](../ota/README.md)。ここではUSBで書く手順をまとめます。

### RP2350

`picotool`（Raspberry Piのツール）を使います。vz80が起動してUSBシリアルが見えている基板なら、1行で書けます。基板は自動でBOOTSELに落ち、書き込み後に再起動します。

```sh
picotool load -f -v firmware/rp2350/build/vz80.uf2
```

macOSではBOOTSELのデバイスが別のUSB機器として初めて見えるため、「アクセサリの接続を許可しますか」のダイアログが出ることがあります。picotoolが「no accessible RP-series devices in BOOTSEL mode」と言って止まったときはダイアログを許可し、BOOTSEL状態のまま待っている基板に続けて書きます。

```sh
picotool load -v -x firmware/rp2350/build/vz80.uf2
```

USBシリアルが見えない基板は、BOOTボタンを押しながらUSBをつなぐとブートローダで起動します。`RP2350`というUSBストレージとして見えるので、`picotool load -v -x`で書くか、`vz80.uf2`をそのストレージにコピーします。他のファームウェアが残っている基板は、先に`picotool erase -a`で消してから書きます。

書き込み後は`info`で版を確認します。

### ESP32

ESP32はRP2350のコンソール経由で書きます（`esp dl` → `esp bridge` → esptool → `esp reset`を[tools/flash/espflash.py](../flash/README.md)が順に行います）。ESP-IDFのesptoolが必要です。

```sh
python3 tools/flash/espflash.py --app-only firmware/esp32c3/build      # アプリだけ（Wi-Fi 設定は残る）
python3 tools/flash/espflash.py firmware/esp32c3/build                 # ブートローダ + パーティション + アプリ（初回や全消去後）
python3 tools/flash/espflash.py --both-slots firmware/esp32c3/build    # 両方の OTA スロットに書く
```

`--both-slots`は壊れた版が入ったスロットを確実に消したいときだけ使います。書いた版が起動しなかったときに戻る先がなくなるので、まず片方に書いて起動を確認してからにしてください。書き込み後は`espstatus`で版を確認します。

### 更新のあとで

RP2350の新しい版は「テスト起動」（スロットB）で起動し、20秒問題なく動けば自動で確定、起動に失敗すれば元の版に戻ります。`slot`で状態を、`promote`で手動の確定ができます。USBの`picotool`で書いた場合はスロットAに直接書かれるので、この仕組みは通りません。
