# tools/romdb — ROMのマッパ種別データベース

MAMEのソフトウェアリスト（`hash/msx1_cart.xml`、`msx2_cart.xml`、`msxr_cart.xml`。ライセンスは各ファイル先頭の`license:CC0-1.0`）から、ROMファイル全体のCRC32 → VZ80のマッパ種別のテーブルを作ります。生成物は`firmware/esp32c3/main/romdb.h`（約2,250件、ソート済みの配列）で、リポジトリに入れてあります。

```sh
python3 tools/romdb/mkromdb.py            # GitHub から 3 ファイルを取ってきて romdb.h を書き直す
python3 tools/romdb/mkromdb.py DIR        # DIR にある msx1_cart.xml などを使う
```

## MAMEの種別名とVZ80の対応

| 名前 | マッパの種別 |
|---|---|
| `nomapper` | plain |
| `ascii8` | ASCII 8K |
| `ascii16` | ASCII 16K |
| `konami` | Konami |
| `konami_scc` | Konami SCC |
| `ascii8_sram` | ASCII 8K + SRAM（8KB） |
| `ascii16_sram` | ASCII 16K + SRAM（8KB） |
| `rtype` | R-Type |

SRAMの内容はSDカードの`ROM 名.srm`に保存されます。上記以外はテーブルに入れず、中身から推定します。

## VZ80での使われ方

- ESP32はキャッシュへの取り込み時にCRC32を計算し、テーブルにあればその種別を`shelf type I T db`で記録します（RPの`tsrc` = `db`）。
- `/api/romdb`（POST）は、キャッシュにあるROMのうち根拠のないもの（推定のまま）をテーブルで引き直します。Web UIの「ROM認識」ダイアログの「データベースで再判定」がこれです。
- テーブルにないものはRPが中身から推定し（`cart_guess_type`）、起動後の書き込みで学習します（`tsrc` = `learn`）。Nextorのカーネルは中身で見分けてASCII 16Kに決め打ちします（`known`）。ユーザが手で選んだものは`user`で、推定も学習も上書きしません。
