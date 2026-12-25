# NodeMCU PC 韌體（真實 ESP8266 機器碼）

此目錄放的是**真正的 ESP8266 韌體映像**（`.img`，`0xE9` 開頭；`.bin` 為其平坦版本）。
模擬器 `simulator.html` 內建 **Xtensa LX106 指令集解譯器**，會把這些映像**逐條機器碼執行**
（不是 JS 示範程式）——等同把映像燒進真晶片。

映像透過面板的「韌體上傳 / 燒錄」載入（拖放或選擇檔案 + 範例下拉選單）。

## 檔案

| 檔案 | 說明 |
|------|------|
| `bios.img` | 內建 BIOS：文字模式終端，含 PS/2 掃描碼解碼與指令列 |
| `bars.img` | 8 色條測試圖 + 移動方塊（驗證 VGA 逐腳輸出） |
| `src/bios.c` | BIOS 原始碼（C） |
| `src/bars.c` | 色條原始碼（C） |
| `src/font.c` | 8×16 點陣字型（ASCII 32–126） |
| `src/start.S` | 開機向量與 BSS 清除 |
| `src/linker.ld` | 連結腳本（IRAM 放碼、DRAM 放資料） |
| `src/elf2image.py` | ELF → ESP8266 `0xE9` 映像轉換（等同 esptool） |
| `src/build.sh` | 建置腳本 |

## 建置

需要 `xtensa-lx106-elf-gcc`（Espressif / earlephilhower 工具鏈）。

```sh
cd src && ./build.sh        # 產出 bios.img / bars.img
```

編譯旗標：`-Os -mlongcalls -mtext-section-literals -ffreestanding -nostdlib`。

## 硬體（依 `hardwaredesign.html`）

| 訊號 | GPIO |
|------|------|
| RED / GREEN / BLUE（3-bit DAC） | 13 / 14 / 15 |
| HSYNC / VSYNC | 5 / 4 |
| PS/2 CLK / DATA | 0 / 2 |

記憶體：DRAM `0x3FFE8000`、IRAM `0x40100000`。映像載入位址即第一段的 VMA。

## BIOS 韌體（`bios.c`）

- 以 GPIO 逐像素掃出 **320×240 / 8 色** VGA（40×15 文字格，每格 8×16）。
- 以 GPIO0 取樣 PS/2 CLK 下降緣、GPIO2 讀 DATA，於**畫面掃描中輪詢**組出 Set-2 位元組並解碼。
- 內建指令：`HELP`、`CLS`、`VER`、`ECHO s`、`PIN`、`MEM`。
- 支援 Shift / Caps Lock 大小寫、Backspace、Enter。

## 色條韌體（`bars.c`）

固定 8 條垂直色帶 + 黑框，以及一條每秒移動的白色方塊，用來肉眼確認 R/G/B 與 H/V 同步時序。
