# CPU速度ベンチマーク

VZ80の速度設定（MSX2 / turboR / Max）を、WebMSX（https://webmsx.org）のMSX2+とturboRと同じBASICプログラムで比べた記録です（2026-09-23、ファームウェア0.3.18、RP2350 150MHz、Sony HB-F1XDJ）。

## プログラム

MSX BASICで入力します。`TIME`は1/60秒ごとに増えるシステム変数なので、表示される数値を60で割ると秒になります。

```basic
10 TIME=0
20 FOR I=0 TO 30000:A=A+1:NEXT
30 PRINT TIME
40 TIME=0
50 FOR I=1 TO 5000:A=SQR(I)*3.14:NEXT
60 PRINT TIME
```

- ループ1: 倍精度の加算とループ制御だけの、インタプリタの基本速度。
- ループ2: SQRと乗算で、数値演算（math pack）中心。

WebMSXでは次のURLを開くと、起動直後に同じ内容が1行で自動入力されます（`MACHINE=MSX2P`を`MSXTR`にするとturboR）。

```
https://webmsx.org/?MACHINE=MSX2P&BASIC_ENTER=TIME%3D0%3AFOR%20I%3D0%20TO%2030000%3AA%3DA%2B1%3ANEXT%3APRINT%20TIME%3ATIME%3D0%3AFOR%20I%3D1%20TO%205000%3AA%3DSQR(I)*3.14%3ANEXT%3APRINT%20TIME
```

VZ80ではWeb UIの「速度」を切り替えてから`RUN`します。コンソールなら`set speed 0|2|1`（0 = MSX2、2 = turboR、1 = Max）です。

## 結果

TIMEのティック数（1/60秒）。小さいほど速い。

| 機種・設定 |                     | ループ1 | ループ2 | 対MSX2+（ループ1） |
|---|---------------------|---:|---:|---:|
| WebMSX MSX2+ |                     | 8,828 | 未計測（13分以上） | 1.00 |
| WebMSX turboR | R800, MSX BASIC 4.0 | 1,584 | 7,689 | 5.57 |
| VZ80 MSX2 | MSX2+相当に調整          | 8,968 | 未計測 | 0.98 |
| VZ80 turboR | turboR相当に調整       | 1,558 | 7,799 | 5.67 |
| VZ80 Max | 150MHz, 制限なし       | 956 | 5,219 | 9.23 |

### RP2350のクロック別（Maxモード）

MSX2 / turboRモードは実時間に調整するので処理速度はRP2350のクロックに依存しません。  
Maxモードは速度調整なしにRP2350の最高速で動作します。  
  
| RP2350クロック | ループ1 | ループ2 | 対MSX2+（ループ1） | RP2350温度 |
|---:|---:|---:|---:|---:|
| 150MHz | 956 | 5,219 | 9.2 | 48 ℃ |
| 200MHz | 707 | 3,829 | 12.5 | 49 ℃ |
| 250MHz | 562 | 3,045 | 15.7 | 51 ℃ |
| 300MHz | 464 | 2,525 | 19.0 | 52 ℃ |

* クロックにほぼ比例して速くなります。  
* 300MHzは電圧を1.30Vに上げるオーバークロック設定です。    
* turboRのBASICは4.0、HB-F1XDJは3.0なので厳密には一致しません。
