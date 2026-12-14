# tools/console — USBコンソール

VZ80のRP2350はUSB-CにUSBシリアル（CDC）のコンソールを出しています。  
Wi-Fiが使えないときの設定や復旧、デバッグに使えます。コンソールコマンドはWeb UIの「コンソール」欄や`POST /api/cmd`からも使えます。

## 接続

VZ80のUSB-CとPCをUSBケーブルでつなぎます。USBから給電されるので、MSXに挿していない基板単体でも動きます。

- macOS: `/dev/cu.usbmodemXXXX`。初めてつないだときは「アクセサリの接続を許可しますか」のダイアログを許可するまでポートが現れません。
- Windows: デバイスマネージャの「ポート(COMとLPT)」に`USB シリアル デバイス (COMn)`。ドライバは不要です。
- Linux: `/dev/ttyACM0`など。ユーザーを`dialout`グループに入れます。

速度は何でも構いません（USBなので無視されます）。改行はCRかLF。つながると`> `のプロンプトが出ます。

## vz80ctl.py

コマンドを送って応答を表示するだけのスクリプトです。引数はコマンドとして順に送られます。スペースを含むコマンド（`fd V1 virtual 3`など）は引用符で1引数にしてください。

```sh
python3 tools/console/vz80ctl.py info                     # 基板の情報を表示
python3 tools/console/vz80ctl.py jstatus                  # 状態を JSON で
python3 tools/console/vz80ctl.py espstatus                # ESP32 の版と Wi-Fi の状態
python3 tools/console/vz80ctl.py fd cart shelf            # 続けて複数のコマンド
python3 tools/console/vz80ctl.py "fd V1 virtual 3"        # スペースを含むコマンド
python3 tools/console/vz80ctl.py --port /dev/cu.usbmodem101 help
```

## コマンド一覧

`help`コマンドでも表示されます。  
「停止中」とあるものは`stop`でZ80を止めてから使います（`run`で再開）。引数の`ADDR`、`OFF`、`PORT`、`VAL`は16進です。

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
| `shelf` | キャッシュの一覧（SDカードのROM / FDDイメージのフラッシュ上のコピーと、登録済みのHDDイメージ） |
| `hdc` | HDDイメージのキャッシュ（使った部分を64KB単位で保持）の統計 |
| `fd` | ドライブの一覧（JSON） |
| `cart` | 仮想カートリッジの一覧（JSON） |
| `linkstat` | ESP32とのリンク（UART / SPI）のエラーと受信リングの状態 |
| `fm` | FM音源（YM2413）の合成の状態。1サンプルあたりの所要時間、音声リングの状態、MSX-MIDIタイマの状態 |
| `regs` | Z80レジスタ |
| `screen` / `jscreen` | テキスト画面（VRAMシャドウから。`jscreen`はJSON） |
| `vdpstate` / `vdpregs` | VDPレジスタとパレット（JSON）/ 観測したVDPレジスタ |
| `gpio` | バス側ピンのスナップショット |
| `pins [MS]` | NMI / INT / BUSRQ / RESETをMSミリ秒サンプリング |
| `sample PIN [MS]` | GPIOを1本だけMSミリ秒（既定200）読んでHighの割合とエッジ数を表示（基板の立ち上げ用。例: V2.0のリンクはCS=44、SCK=41、MOSI=42、MISO=46） |

### 設定

`set`と`vdpgap`、`refresh`の変更は`save`を打つまでフラッシュに保存されません。

| コマンド | 内容 |
|---|---|
| `set speed 0\|1\|2` | 0 = MSX2（Z80の3.58MHz相当）、1 = Max、2 = MSXturboR相当 |
| `set sysclk MHZ` | RP2350のクロック（150 / 200 / 250 / 300）。起動に失敗すると自動で150に戻る |
| `set ram KB` | メインメモリ（メモリマッパ）の容量（64 / 256 / 512 / 1024）。次の起動から |
| `set vdpgap US` | VDPアクセスの最小間隔（μs）。画面が化けるときは大きく |
| `set refresh US` | リフレッシュの間隔（μs） |
| `set autostart 0\|1` | 電源投入時にZ80を自動で走らせるか |
| `set reset` | 設定を既定値に戻す |
| `save` | 設定をフラッシュに保存 |
| `vdpgap [US]` / `refresh [US]` | 現在値の表示と一時変更 |
| `board [auto\|1\|2]` | 基板の版（通常は自動判別）。`auto`で判別結果を消す |
| `link [uart\|spi]` | ESP32とのリンクの種類（V2.0はSPI）。通常は触らない |
| `set machine 0\|1` | 機種: 0 = MSX2（そのまま）、1 = turboR（docs/turbor.md）。次の起動から |
| `set tone HZ` | V2.0: 起動時からJ3にテストトーンを出す（配線作業用。0で止める。`save`で保存、作業後に`set tone 0` → `save`） |
| `set sccvol PCT` | V2.0: SCC合成の音量（%、既定350、最大400。内蔵PSGとの釣り合い用。`save`で保存） |
| `set fm 0\|1\|2` | FM音源（MSX-MUSIC）: 0 = 自動（本体にあれば本体、なければVZ80が合成）、1 = 本体、2 = VZ80が合成（V2.0） |
| `set fmvol PCT` | V2.0: FM音源合成の音量（%、既定350、最大400） |
| `set pcmvol PCT` | V2.0: turboRのPCMの音量（%、既定350、最大400） |
| `set slotexp 0\|2\|4\|6` | カートリッジスロットの仮想拡張（ビット1 = スロット1、ビット2 = スロット2）。次の起動から |
| `set firmsw 0\|1` | turboRモード: 内蔵ソフトの前面スイッチの値（実験用） |
| `machine [msx2\|turbor]` | 機種の表示と設定（保存まで行う） |
| `rom [main\|sub\|kanji\|firm I\|none]` | turboR用の内蔵ROM上書き（キャッシュ番号I、32KB / 16KB / 32KB。`firm`はファームウェアROM全体）。引数なしで現在の設定をJSONで |
| `wifi SSID PASS` | Wi-Fiの設定をESP32に保存して接続し直す。空白を含むSSIDは`wifi "My SSID" PASS`のように二重引用符で囲む（パスワードの空白はそのままで可）。通常はSDカードの`vz80.cfg`で設定する |
| `wifi clear` | Wi-Fiの設定を消す。SSIDとパスワードはESP32のフラッシュからも消去される（表示名などほかの設定は残る）。SDカードの`vz80.cfg`は書き換えないので、SSIDが書かれたカードを挿して起動するとまた保存される |
| `shipclear yes` | 出荷用クリア。基板を人に渡す前に、基板に残っている情報を消去して再起動する。対象はWi-Fiの設定・表示名・マウント履歴（ESP32）、フラッシュのキャッシュ全体（イメージ、ROM、ハードディスクイメージの内容）、本体の設定（既定値に戻る）。一覧から外すだけでなくフラッシュの中身を消去するので、数分かかることがある。ファームウェアとSDカードは変更しない |
| `led auto \| R G B` | ステータスLEDを自動 / 手動の色に |
| `locate [MS]` | LEDを白で点滅させて基板を探す |

### 実行制御

| コマンド | 内容 |
|---|---|
| `run` | Z80を走らせる（バスを有効にする） |
| `stop` | Z80を止める |
| `reset` | MSXをリセット。V2.0は本体の/RESETも引く（リセットボタンと同じ）。V1.0はZ80とスロットモデルだけ |
| `keys TEXT\|status\|cancel` | キー入力を送る（`\n`がEnter、`\e`がESC）。`status`で残り、`cancel`で中止 |
| `reboot` | RP2350を再起動する（MSXはBIOSから起動し直す） |
| `bootsel` | RP2350をUSBブートローダ（BOOTSEL）で再起動する |
| `esp reset` | ESP32だけを再起動する（MSXには影響しない）。リンクを115200bpsに戻してから再起動し、起動メッセージを1.5秒ぶん表示する |
| `esp reboot` | ESP32をソフトウェアで再起動する |
| `esp txpower N` | Wi-Fiの送信電力（8〜20dBm、0で既定の20dBm）。通常はSDカードの`vz80.cfg`で設定する |

### ドライブとカートリッジ

マウントの変更はMSXの再起動後（`reboot`または電源の入れ直し）に反映されます。`I`はキャッシュの番号（`shelf`で確認）。

| コマンド | 内容 |
|---|---|
| `fd A\|B physical\|none\|virtual [I [wp]]` | ドライブA / Bを内蔵FDD / なし / 仮想（イメージI、`wp`で書き込み禁止）に |
| `fd V1.. virtual I [wp]` / `fd V1 eject` | Nextorの行にイメージをマウント / アンマウント |
| `fd swap X Y` | 行の入れ替え |
| `vd add fdd\|hdd` / `vd del N` / `vd order 1,2,..` | Nextorのドライブ行の追加・削除・並べ替え |
| `cart set CELL I [TYPE]` | スロットCELL（`1`、`2`、`0-1` ...）にROM Iをマウント。TYPEは番号か名前（0 auto / 1 plain / 2 ascii8 / 3 ascii16 / 4 konami / 5 konami-scc / 6 snatcher / 7 sdsnatcher / 11 ascii8-sram / 12 ascii16-sram / 13 rtype）。省略で自動判別。NextorのROMは`3`（ascii16）を指定する |
| `cart eject CELL` | アンマウント |
| `cart learn CELL` | マッパの再判別 |
| `shelf put SIZE TYPE MTIME PATH` / `shelf get I` / `shelf del I` / `shelf type I T [db\|user\|learn\|known\|name]` / `shelf dirty I 0\|1` / `shelf find PATH` | キャッシュの操作（ESP32が使う。手で使うのは`del`と`type`くらい） |
| `fdsync` / `fddirty SHELF SECTOR` / `hdsync` / `hddirty SHELF BLOCK` | 仮想FDD / HDDの変更をカードへ書き戻すための内部コマンド（ESP32が使う） |
| `csram [put I SIZE \| get I OFF LEN \| clean I \| init I \| crc I \| dirty I]` | SRAM付きカートリッジのSRAMをカードの`<ROM名>.srm`とやり取りする内部コマンド（ESP32が使う） |
| `sdjob ok\|err TEXT` | MSX側のSDカードAPIからのマウントの結果を受け取る内部コマンド（ESP32が使う） |

### ファームウェア

| コマンド | 内容 |
|---|---|
| `promote` | テスト起動中の版（スロットB）をスロットAにコピーして確定する |
| `fwup SIZE` | ESP32のリンク経由でRP2350のファームを受け取る（内部コマンド） |
| `esp dl` | ESP32をダウンロードモードで再起動する（USB書き込み用） |
| `esp bridge [IDLE_MS]` | USBとESP32のUARTを直結する。閉じるには0x1D（Ctrl-]）を3回送って300ms待つ |
| `esp log [MS]` | ESP32からリンクに流れてくる文字をMSミリ秒（既定500）表示。V2.0でSPIリンク確定後はUARTに何も流れない。ESP32のログはWebの`/api/log`、パニックの要約は`/api/status`の`coredump`で見る |
| `baud BPS` | ESP32リンクのUART速度を切り替える（内部コマンド） |

### デバッグ

| コマンド | 内容 |
|---|---|
| `watch [DIV] [io\|all]` | 動作中のバスを受動的にキャプチャ |
| `iotrace [N]` | 直近N件のI/Oアクセス |
| `fdtrace [N]` | 直近N件のFDCレジスタアクセス（7FF8-7FFF） |
| `kbd [reset]` | キーボード（PPI）の行の読み出し回数の記録 |
| `key dRB uRB ...\|clear` | キーマトリクスの行R・ビットBを押す / 離す（Web UIの画面が使う） |
| `vzlog` | VZ80ディスクポートの直近のレジスタアクセス |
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
| `addrcheck` | アドレス線の自己診断（BIOSの内容と照合。停止中） |
| `romhex NAME OFF LEN` | キャッシュしたROMの16進ダンプ |
| `flashdump OFF [LEN]` / `far read ADDR [LEN]` / `far test ADDR` | フラッシュのダンプ（`far`は16MBより上） |
| `rpmem ADDR [LEN]` | RP2350メモリのダンプ |
| `qmi` / `atrans [BASE_KB SIZE_KB]` | QMI / XIPレジスタ、ATRANS0 |
| `flash` / `psram [BYTES] [nocache]` / `psram init CLKDIV` | フラッシュのJEDEC ID、PSRAMのテストと初期化 |
| `rdtest OFF N STRIDE PATH` | カード上のファイルをESP32経由で4KiBずつN回読み、所要時間を測る |
| `sram` | 64KiB SRAMのパターンテスト（停止中） |
| `bus` / `z80bench [TSTATES]` | バスエンジンのベンチ / バスなしのコア速度 |
| `audio [tone HZ [LEVEL] \| off]` | V2.0の音声: 引数なしでストリーム（SCC / FM音源 / turboR PCM）の統計、`tone`でテストトーン |
| `opllbench [N]` | FM音源の合成の所要時間を測る（Nサンプル、既定は1秒ぶん） |
| `s1990 [REG VAL]` | turboRモードのS1990の状態（CPU選択、DRAMモード、タイマ） |
| `espstate up\|joining\|unset` | ESP32がLEDの状態を伝えるための内部コマンド |

## ファームウェアの更新

通常はWeb UIの「ファームウェア」か、microSDカードのルートに`vz80-X.Y.Z.vzp`を置く自動更新を使います。Wi-Fi経由のコマンドライン版は[tools/ota](../ota/README.md)。ここではUSBで書く手順をまとめます。

### RP2350

`picotool`（Raspberry Piのツール）を使います。VZ80が起動してUSBシリアルが見えている基板なら、1行で書けます。基板は自動でBOOTSELに落ち、書き込み後に再起動します。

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

### テスト起動と確定

RP2350の新しい版は「テスト起動」（スロットB）で起動し、20秒問題なく動けば自動で確定、起動に失敗すれば元の版に戻ります。`slot`で状態を、`promote`で手動の確定ができます。USBの`picotool`で書いた場合はスロットAに直接書かれるので、この仕組みは使えません。
