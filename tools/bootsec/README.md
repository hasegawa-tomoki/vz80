# tools/bootsec — 自作ブートセクタ

Web UIの「イメージ作成」が作る空のディスクイメージ（DOS1 / DOS2形式の2DD）に書き込む、ブートセクタのZ80コードです。ソースは`vzboot.mac`（MIT、約170バイト）、`gen.sh`が2通りにアセンブルして`firmware/esp32c3/main/bootcode.h`にCの配列として書き出します。

## 生成

```sh
N80=/path/to/N80 sh tools/bootsec/gen.sh
```

Nestor80（N80）で`dos1.bin`と`dos2.bin`をアセンブルし、`bootcode_dos1[]` / `bootcode_dos2[]`として`bootcode.h`を書き換えます。生成物の`bootcode.h`もリポジトリに入れてあるので、Nestor80がなくてもESP32側のファームはビルドできます。ESP32の`h_mkimg`（`files.c`）がこの配列をセクタ0のオフセット1Ehに置きます。
