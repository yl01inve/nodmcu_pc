# NodeMCU PC 韌體（真實 ESP8266 機器碼）

此目錄放的是**真正的 ESP8266 韌體映像**（`.img`，`0xE9` 開頭；`.bin` 為其平坦版本）。
網頁模擬器內建 **Xtensa LX106 指令集解譯器**，會把這些映像**逐條機器碼執行**
（不是 JS 示範程式）——等同把映像燒進真晶片。

映像透過面板的「韌體上傳 / 燒錄」載入（拖放或選擇檔案 + 範例下拉選單）。

## 檔案

| 檔案 | 說明 |
|------|------|
| `ddfighter.img` | **DDFIGHTER 1 格鬥遊戲**（內建預設）：真實 CPU 執行的格鬥遊戲 |
| `bios.img` | BIOS：文字模式終端，含 PS/2 掃描碼解碼與指令列 |
| `bars.img` | 8 色條測試圖 + 移動方塊（驗證 VGA 逐腳輸出） |
| `ddfighter_fs.img` | **DDFIGHTER 1 全螢幕 640×480**（需 160 MHz 超頻；像素/掃描線各倍寬） |
| `dogshow.img` | **30 張狗圖輪播 640×480**（需 160 MHz 超頻；來源圖見 `dogs/`） |
| `serial.img` | **序列埠終端機 115200 8N1**：UART0 輸出/回音並鏡射到 VGA 文字主控台 |
| `bsd.img` | **2.11BSD mini-UNIX VGA/序列主控台（完整最小 Unix）**：真 `fork/exec/wait`（複製 process、程式映像由 `/bin` 以 `exec` 載入）、階層式檔案系統（目錄、`/`、`.`、`..`、路徑）、**裝置即檔案** `/dev/tty`·`/dev/null`、真 pipe + `dup2`（short read、EPIPE、SIGPIPE）、`open/close/read/write/lseek/dup/dup2/pipe/exit`、`getpid/getppid`、**信號**（`signal/kill/sigreturn`、VM handler、阻塞 syscall `EINTR`、SIGKILL 不可捕獲）與**行程群組**（`setpgid/getpgrp`、pipeline 同群組、`^C` 送整組 SIGINT）、**init（pid 1）收養孤兒**、exec 映像驗證（ENOEXEC）、**VM 行程可真 fork/exec/wait/pipe/dup/dup2/lseek/unlink/mkdir/rmdir/link/rename/chmod/seteuid/getuid**（fork 複製 data/PC/值堆疊，shell 支援絕對/相對路徑與 `/bin` PATH）；`errno` 逐行程；**檔案中介資料與權限**：`stat/fstat`、`chmod/chown/umask`、**`seteuid`/`su`/`setuid`**（可實際降權驗證）、路徑搜索/建立/刪除/改名/連結/exec 全部檢查 r/w/x（root 可繞過）、`cp`/`mv`/`ed` 走 `open/read/write`、`mv` 用 rename 保留 inode、**硬連結** `link`+`nlink`、`mknod` 造裝置、`chdir/getcwd`（`cd`/`pwd` 為 kernel 呼叫）、**PS/2 鍵盤（Set-2 掃描碼，於 VGA 掃描線 ISR 輪詢取樣）＋ UART 輸入**。規範見 `src/UNIX_DEF.md`，bytecode 程式映像見 `src/UNIX_VM.md` |
| `src/ddfighter.c` | 格鬥遊戲原始碼（C，framebuffer + FRC1 計時器 ISR 掃出） |
| `src/ddfighter_fs.c` | 全螢幕格鬥遊戲（160 MHz，逐行 ISR 掃出 640×480） |
| `src/dogshow.c` | 狗圖輪播原始碼（160 MHz；解 8 色 3bpp 圖進 framebuffer） |
| `src/serial.c` | 序列終端機原始碼（UART0 + 40×15 文字主控台，輪詢收送） |
| `src/bsd.c` | 2.11BSD mini-UNIX（完整最小 Unix：fork/exec/wait、階層 FS、`/dev/tty`、pipe、dup2、signal/kill/pgrp/EINTR、init 收養孤兒、VM fork/exec/wait/pipe/dup、stat/fstat、chmod/chown/umask、seteuid/setuid/su、link、mknod、rename/mv、cp/ed via open/read/write、chdir/getcwd、getppid；PS/2 鍵盤 + UART I/O） |
| `src/UNIX_DEF.md` | **規範（spec）**：最小 Unix 的官方嚴格定義（MUST/MAY、「可以小不可缺」） |
| `src/UNIX_VM.md` | bytecode 程式映像格式（`exec` 由檔案載入的「程式」；SYS 0–35，含 stat/chdir/getpid/errno/signal/kill/fork/exec/wait/pipe/dup/dup2/lseek/unlink/mkdir/rmdir/link/chmod/seteuid/getuid/geteuid） |
| `src/asm_progs.py` | 把 `/bin/echo,cat,ls,pwd` 組譯成 bytecode → `vmprogs.h`（內含參考 VM 自我測試） |
| `src/convert_dogs.py` | `dogs/*.png` → `dog_data.h`（縮放 320×240、8 色量化、3bpp 打包） |
| `src/dog_data.h.gz` | 30 張圖打包資料（864 KB，gzip；build.sh 會自動解壓） |
| `src/ddf_data.h` | 遊戲資料（CHR-ROM、名稱表、招式表；由原始資料產生） |
| `src/bios.c` | BIOS 原始碼（C） |
| `src/bars.c` | 色條原始碼（C） |
| `src/vga256.c` | VGA 時序測試圖形（espvgax2 時序，256×192 色條） |
| `src/vga.c` / `src/vga.h` | 共用 VGA 輸出模組（framebuffer + 逐行產生器） |
| `src/font.c` | 8×16 點陣字型（ASCII 32–126） |
| `src/start.S` | 開機向量、BSS 清除、中斷向量表與 ISR 進入/返回 |
| `src/linker.ld` | 連結腳本（IRAM 放碼、DRAM 放資料） |
| `src/elf2image.py` | ELF → ESP8266 `0xE9` 映像轉換（等同 esptool） |
| `src/build.sh` | 建置腳本 |

## 建置

需要 `xtensa-lx106-elf-gcc`（Espressif / earlephilhower 工具鏈）。

```sh
cd src && ./build.sh        # 產出 bios.img / bars.img / ddfighter.img / ddfighter_fs.img / dogshow.img / serial.img / bsd.img / vga256.img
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

- **framebuffer + 計時器 ISR 掃出**：前景主迴圈把整個畫面算進 320×240 framebuffer，
  再由 **FRC1 計時器中斷（level-1 ISR）** 每 2560 cycles（=31.25 kHz 掃描線、525 行、59.5 Hz）
  把該行掃出 GPIO，因此輸出**有效 VGA 時序**，前景可持續執行遊戲邏輯。
- 背景為靜態，於切換場景時**解碼一次**成 2bpp 打包緩衝，之後每格只查表展開（見 `src/OPTIMIZATION.md`）。
- 遊戲資料（8192 B CHR-ROM、6 張 1024 B 名稱表、招式/角色/素材表）置於 **flash（`.irom0`）**；
  framebuffer 與打包背景置於 DRAM。
- 狀態機：標題 / 選角 / 開場 / 對戰 / KO / 賽末；招式、AI、受擊判定、投射物、特效、
  HP / 氣條 / 回合數一應俱全。
- PS/2 輸入：方向鍵＝移動、`Z`＝A、`X`＝B、`Enter`＝START、`Shift`＝SELECT；
  第二位玩家為 `W/A/S/D`＋`U/O/P/H`。（1P vs CPU 為預設模式。）
- PS/2 於**每條掃描線（輸出 ISR 內）與前景迴圈**中輪詢以避免漏緣。
- 效能：80 MHz 下對戰約 56 fps（掃出固定 59.5 Hz）；詳見 `src/OPTIMIZATION.md`。

> 公平使用聲明：Double Dragon 為 Technos Japan 之商標；本移植之 sprite 僅為非商業致敬。

