# NodeMCU PC 韌體（真實 ESP8266 機器碼）

此目錄放的是**真正的 ESP8266 韌體映像**（`.img`，`0xE9` 開頭；`.bin` 為其平坦版本）。
模擬器 `simulator.html` 內建 **Xtensa LX106 指令集解譯器**，會把這些映像**逐條機器碼執行**
（不是 JS 示範程式）——等同把映像燒進真晶片。

映像透過面板的「韌體上傳 / 燒錄」載入（拖放或選擇檔案 + 範例下拉選單）。

## 檔案

| 檔案 | 說明 |
|------|------|
| `ddfighter.img` | **DDFIGHTER 1 格鬥遊戲**（內建預設）：真實 CPU 執行的格鬥遊戲 |
| `bios.img` | BIOS：文字模式終端，含 PS/2 掃描碼解碼與指令列 |
| `bars.img` | 8 色條測試圖 + 移動方塊（驗證 VGA 逐腳輸出） |
| `src/ddfighter.c` | 格鬥遊戲原始碼（C，掃線繪製） |
| `src/ddf_data.h` | 遊戲資料（CHR-ROM、名稱表、招式表；由原始資料產生） |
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
cd src && ./build.sh        # 產出 bios.img / bars.img / ddfighter.img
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

## 格鬥遊戲（`ddfighter.c`）

**DDFIGHTER 1** 格鬥遊戲的原生移植（遊戲邏輯與美術移植自 YuLiangSun 的 DDFIGHTER1，GPL-3.0）。
這是**真實 ESP8266 機器碼**，透過 CPU 執行，而非 JS 示範程式。

- **無 framebuffer**：每一條掃描線即時由 CHR-ROM 圖磚、名稱表、血條與角色 metasprite 合成
  （320×240 中的世界為 256 寬、置中），再逐像素送 GPIO。
- 遊戲資料（8192 B CHR-ROM、6 張 1024 B 名稱表、招式/角色/素材表）置於 DRAM 的 `.rodata` 段。
- 狀態機：標題 / 選角 / 開場 / 對戰 / KO / 賽末；招式、AI、受擊判定、投射物、特效、
  HP / 氣條 / 回合數一應俱全。
- PS/2 輸入：方向鍵＝移動、`Z`＝A、`X`＝B、`Enter`＝START、`Shift`＝SELECT；
  第二位玩家為 `W/A/S/D`＋`U/O/P/H`。（1P vs CPU 為預設模式。）
- 由於渲染散佈於掃描期間，PS/2 於**每一掃描線與每個輸出像素**中密集輪詢以避免漏緣。

> 公平使用聲明：Double Dragon 為 Technos Japan 之商標；本移植之 sprite 僅為非商業致敬。

