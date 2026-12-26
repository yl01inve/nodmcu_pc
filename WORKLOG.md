# NodeMCU PC 工作記錄（WORKLOG）

- 日期：2026-12-26
- 狀態：**WIP 草稿**（尚未完成 UI、SD 韌體與硬體文件更新）
- 分支：`wip/sd-card-isolated`
- 方向：採用 **「選配式隔離 SD 擴充版」**（選項 1）；`SEL=0` 時行為與原 v2.0 相同，`SEL=1` 才切到 SD

## 1. 目標與定案方向

在不破壞既有 VGA＋PS/2＋UART 穩定性的前提下，加入可選的 SD 卡擴充：

- 不插卡／`SEL=0`：SD 匯流排隔離，VGA 與開機行為同原設計。
- `SEL=1`：韌體主動切換匯流排至 SD，操作期間 VGA 畫面為黑（有效 RGB=0）。
- 不直接讓 SD 與 VGA 共用腳位而未隔離，避免開機 strap 與訊號搶線。

## 2. 已定案硬體架構（待寫入 hardwaredesign.html）

- 共用腳位：
  - GPIO13 = SD MOSI / VGA RED
  - GPIO14 = SD SCK / VGA GREEN
  - GPIO15 = SD CS_n / VGA BLUE
  - GPIO16 = SEL（10k 下拉，預設 0 = VGA）
  - GPIO12 = SD MISO/DO（經緩衝）
- **74LVC244A（octal、兩組 4-bit bank）**：
  - Bank A（3 路）：GPIO13/14/15 → VGA RGB（270Ω 到 DE-15）
  - Bank B（3 路）：GPIO13/14/15 → SD MOSI/SCK/CS
  - Bank B 第 4 路：SD_DO → GPIO12
  - `OE1_n = SEL`（SEL=0 啟用 VGA bank）
  - `OE2_n = ~SEL`（經 74LVC1G04 反相；SEL=1 啟用 SD bank），OE2_n 10k 上拉
- 開機安全：
  - GPIO12 必須在開機時為 LOW（MTDI boot strap）→ 10k 下拉到 GND
  - SD_DO（buffer 輸入側）10k 上拉到 3.3V，避免 SEL=1 時 MISO 浮動
  - ESP 側 GPIO13/14/15/16 加 10k 下拉
  - SD 側 CS/MOSI/DO 上拉、SCK 下拉
- 電源：SD VDD 就近 22µF + 100nF 去耦；可選 500mA PTC／鐵氧磁珠；74LVC244A、74LVC1G04 各配 100nF
- 軟體切換約束：
  - 切 SEL=1 前先停 VGA ISR（FRC1_CTRL=0、停中斷、清 pending）、GPIO5/4 拉高、CS 先拉高、設好 MOSI/SCK，再啟用 GPIO16
  - 切回 SEL=0 前先 CS 拉高，再恢復 VGA ISR 與畫面
  - 有效 VGA RGB 需經 bus-switch 判斷；SEL=1 時為黑

## 3. 本次已完成（SD 模型與模擬器整合草稿）

### 3.1 SD 卡模型（JS + C）
- `sim/sdcard.js`：UMD SDCard 模型，UMD/Node 可用
- `sim/sdmon.c`、`sim/sdmon.h`：與 JS 對應的 C 版模型
- 規格：
  - 4 MiB SDSC（CCS=0、byte-addressed）、`C_SIZE=2047`、`C_SIZE_MULT=0`、`READ_BL_LEN=9`、partial/misalign 支援
  - Compute CID/CSD（含 CRC7/CRC16）
  - SPI mode 0 bit-level：74 power-up clocks、NCR/R1/R7/R3/R2、data token、CRC7/CRC16、CMD12
  - 命令：CMD0/8/9/10/12/13/16/17/18/24/25/32/33/38/55/58/59、ACMD6/41
  - 4 MiB 預設空白 FAT16 superfloppy（含 BPB、FAT1/FAT2、root volume label）
  - insert/eject、format、load/export image、stats、16 筆 command log、CRC error／illegal／contention 狀態
- 已完成測試：
  - Node 模型：CMD0→CMD8→ACMD41（14 次輪詢 ready，OCR 0x80FF8000）→CMD58→CID/CSD；寫入/讀取/CRC on/off；multi-block read/write + CMD12；erase；非法命令
  - 原生 C harness：相同命令序列、CID/CSD、block 8191 讀寫、CRC/multi/stop/log/stats 與 JS 結果一致

### 3.2 模擬器整合
- `sim/esp8266.js`：
  - 建立 `sd = new SDCard()`，加入 bus switch / GPIO12 MISO / contention / 有效 RGB
  - PS/2 輸入 bit0/2 與 GPIO12 共存，保留 `gpio_in_ext`
  - 新增 `sdInfo/sdLogs/sdSize/sdSetPresent/sdFormat/sdPowerCycle/sdLoadImage/sdExportImage`
- `sim/sim.c`：
  - 引入 `sdmon.c`，GPIO 寫入同步 bus、電源周期保留記憶體與 present
  - 有效 VGA RGB 與 `vgamon_advance`
  - 新增 `sim_sd_*`、`sim_gpio_en`、`sim_gpio_in` 匯出
- `sim/wasm-esp.js`：
  - 與純 JS 相同 SD API（讀 WASM 記憶體內的狀態、log、4 MiB image）
- `sim/build-wasm.sh`：加入 `sdmon.c`
- `sim/sim.wasm`：已重建（37,886 bytes）

## 4. 待辦（尚未開始／未提交）

1. 硬體設計文件 `hardwaredesign.html` 更新為 v3.0（接線表、BOM、隔離說明、佈局與電源）
2. UI：
   - 新增共用 `sim/sd-ui.js`
   - `sim.html`、`simulator.html` 加入 SD 控制/狀態/command log 面板與 GPIO12/16 顯示
   - `simulator.html` 先載入 `sim/sdcard.js`
3. 韌體：
   - 新增 `firmware/src/sdcard.c`、產生 `firmware/sdcard.img`
   - UART0 115200 + 40×15 VGA console + SD bit-bang/CRC/self-test
   - 更新 `firmware/src/build.sh`、DRAM/BSS 檢查
4. 文件：`README.md`、`firmware/README.md`、`index.html` 與版本標示
5. 完整驗證：兩頁 live Playwright、韌體實跑、回歸測試；完成後再 push/live 檢查 Pages

## 5. 風險與限制

- 目前只是 WIP 草稿：不可宣稱 SD 擴充已完成；UI、韌體、文件與完整 live 驗證尚未完成。
- GPIO12 是 boot strap（MTDI），任何設計都必須確保開機為 LOW，禁止直接加上拉。
- 若 `SEL=1` 且 GPIO12 被 ESP 設為輸出，會與 SD_DO 緩衝輸出 contention；模型會標記，韌體不得這樣用。
- VGA RGB 經 bank A 緩衝，SEL=1 時必須視為黑；strict VGA monitor 與 UI 都需使用有效 RGB。
- 不要把 SD 程式塞入 `bsd.img`（BSS 已接近 94208 上限）；SD 示範使用獨立 `sdcard.img`。
