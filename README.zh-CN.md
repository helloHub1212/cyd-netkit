# CYD NetKit

[![build](https://github.com/helloHub1212/cyd-netkit/actions/workflows/build.yml/badge.svg)](https://github.com/helloHub1212/cyd-netkit/actions/workflows/build.yml)
[![license: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

English: [README.md](README.md)

给 **ESP32-2432S028R**（俗称 CYD，“便宜的黄板子”，2.8 寸触摸屏）写的随身 Wi-Fi 评估工具，
一块板子 + 一块 SD 卡就是全部，现场不需要电脑。

四个功能，一套触摸界面：

| # | 功能 | 需要 Wi-Fi 密码 | 作用 |
|---|------|----------------|------|
| 1 | **免密码踢线** | 不需要 | 对指定 BSSID 注入 802.11 deauth / disassoc 帧 |
| 2 | **网关毒化** | 需要 | 关联真实 AP 后持续 ARP 投毒，让客户端丢掉默认网关 |
| 3 | **抓包破解** | 不需要 | 被动抓 EAPOL 四次握手 / PMKID，写 hashcat `.hc22000` 到 SD 卡 |
| 4 | **中间人门户** | 需要 | 克隆热点 + DNS/HTTP 劫持 + 请求记录 + 网址重定向 |


---

## 一、硬件

| 项目 | 说明 |
|---|---|
| ESP32-2432S028R v3 | ST7789 240x320 屏、XPT2046 触摸、4 MB Flash、无 PSRAM |
| microSD 卡 | FAT32，抓包文件和预设列表都放卡里 |
| USB 线 | 按板子版本选 micro-USB 或 Type-C |

**版本很关键**：v1/v2 是 ILI9341 屏，v3 换成了 ST7789 并多了个 Type-C 口。
仓库里的 `src/Setup_ESP32_2432S028R_ST7789.h` 是给 v3 的；v1/v2 请把
`ST7789_DRIVER` 换成 `ILI9341_DRIVER`，并删掉 `TFT_RGB_ORDER` 与 `TFT_INVERSION_OFF`。

固件使用的引脚（板子固定走线，不可改）：

```
TFT   MISO 12  MOSI 13  SCLK 14  CS 15  DC 2  RST -1  BL 21
触摸  IRQ  36  MOSI 32  MISO 39  CLK 25  CS 33
SD    MISO 19  MOSI 23  SCK  18  CS  5
```

## 二、编译与烧录

### 2.1 装工具链

```bash
pip install platformio
```

必须用 **Arduino core 2.0.17 / ESP-IDF 4.4**（即 `platform = espressif32@6.9.0`）。
更新的 core 改了原始帧发送路径，管理帧注入会失效。

### 2.2 给 Wi-Fi 驱动打补丁（每台电脑一次）

乐鑫预编译的 `libnet80211.a` 会在帧进射频前把 deauth / disassoc 过滤掉。
补丁改 `ieee80211_output.o` 里两条指令，脚本会自动留 `.orig` 备份，可重复执行。

```bash
python tools/patch_net80211.py            # 打补丁
python tools/patch_net80211.py --restore  # 还原
pio run -e cyd -t clean                   # 强制重新链接
```

### 2.3 烧录

```bash
pio run -e cyd -t upload                  # 多个串口时加 --upload-port COMx
pio device monitor -b 115200              # 可选：串口控制台
```

首次上电会先跑自检页，然后进欢迎页，点屏幕任意位置进入。

## 三、使用方法

### 3.1 开机密码

出厂状态下没有密码：在欢迎页点一下 `进入系统` 就直接进菜单。点过之后固件会要求你
**设置**一个（至少 4 位，只接受 `A-Z a-z 0-9 -`）。此后每次开机都要在这一页输入正确密码，
菜单才会出现。

- 板子里不存明文：NVS 里只有随机 16 字节盐 + 32 字节摘要，摘要算法是
  `digest = SHA-256(salt ‖ digest ‖ password)` 迭代 2048 轮，就算把 flash 整个读出来也还原不出密码。
- 想改密码：在菜单页点 `修改开机密码`，先输旧密码，验证通过后再输新密码。
- 连续输错 5 次，键盘锁定 15 秒。
- 忘了密码：串口发 `Z reset` 会清掉已存的摘要，下次解锁时重新设置。`Z` 打印状态，
  `Z set <密码>` 直接写入，`Z check <密码>` 只校验不动界面。

### 3.2 扫描目标

`攻击 -> 选一个功能 -> 板子自动扫描`，列表里显示 SSID、信道、信号强度。
每次进入列表只扫一次，想刷新就退出去再进来。

### 3.3 免密码踢线

1. 点 `免密码踢线`
2. 点目标 AP，立刻开始发送
3. 运行页显示：已发帧数、发现的客户端数、当前信道
4. 点 `停止` 结束；客户端通常几秒内自动重连

效果只在你持续发送时存在，停下来就恢复，适合测自家设备。

### 3.4 网关毒化（需要密码）

1. 点 `网关毒化`
2. 点 AP，用屏幕键盘输密码（`大写` 切大写和符号，`-` 和 `_` 在键盘最后一行）
3. 点 `连接`。板子关联真实 AP、拿到网关地址，然后每约 180 ms 冒充网关回 ARP
4. 运行页显示：毒化帧、失败帧、信号强度

客户端 Wi-Fi 不会掉，但默认网关被劫走，所以局域网还能通、上网断掉。
可逆：停止后约 90 秒 ARP 缓存老化，网络自然恢复。

### 3.5 抓包

1. 插好 FAT32 卡
2. 点 `抓包破解`，点目标 AP，板子锁到该信道开始监听
3. 让客户端重连一次（手机上关开 Wi-Fi 即可），一次正常四次握手就够，**不需要踢线**
4. 运行页显示 EAPOL 帧数、完整握手数、PMKID 数
5. 取文件：

```bash
python tools/pull_capture.py COM6 capture.hc22000   # 省略串口会自动探测
```

也可以直接拔卡，拷贝 `/cyd/capture.hc22000`。

### 3.6 中间人门户

1. 在卡里建 `/cyd/sites.jsonl`，一行一个 JSON：

```json
{"name":"示例站点","url":"http://example.com/"}
```

2. 点 `中间人接管`，选一条预设，选 AP，输密码
3. 板子克隆同名热点，自己当网关和 DNS 服务器（客户端会拿到 192.168.4.x）
4. 所有 DNS 都解析到板子；HTTP 请求要么显示“已记录的请求列表”（关闭重定向），
   要么 302 到你选的网址（默认开启重定向）
5. Windows / Android / iOS 的联网探测请求也会被 302，浏览器会自动弹出页面

### 3.7 在电脑上破解抓到的包

```bash
hashcat -m 22000 -a 0 capture.hc22000 wordlist.txt
hashcat -m 22000 -a 0 capture.hc22000 rockyou.txt -r rules/best64.rule
hashcat -m 22000 capture.hc22000 --show
```

没装 hashcat 也可以先用 `python tools/crack_hc22000.py capture.hc22000 wordlist.txt`
校验文件格式并用纯 Python 跑小字典。

只有 WPA2-PSK 的握手能离线破解。纯 WPA3-SAE 的密钥不是从口令派生出来的，
抓到 SAE 交互也没法跑字典。

### 3.8 触摸校准

首次开机会强制跑一次四角校准，结果存进 NVS。以后如果点击位置偏了，三种方式重跑：

- 首页点 **触摸校准**；
- 串口控制台发 `B`；
- 或者按住 **BOOT** 键上电（会清掉已存的校准值）。

每个角取整次按压所有采样的平均值（前 40 ms 丢弃，至少 3 个采样才算数），
每次读数又是 5 帧 SPI 的中位数，所以单个噪声采样不会把角点带偏；按得太短会被
拒绝并要求重点同一个角。

## 四、SD 卡上的文件

```
/cyd/sites.jsonl        中间人重定向预设（名称 + 网址）
/cyd/capture.hc22000    hashcat 22000 格式，按会话追加
```

`sites.jsonl` 逐行解析，未知字段忽略，最多显示 12 条。

## 五、串口控制台

115200 波特率。触摸不准或者想写脚本自动测试时用它。
完整命令表见 [docs/serial-console.md](docs/serial-console.md)。

每个屏幕、每条串口命令、每个字体字形都由 `python tools/audit.py` 检查
（加 `--port COM4` 会在真机上跑只读的在线层）。逐项功能说明、验证方式以及
每项功能做不到什么，见 [docs/feature-matrix.md](docs/feature-matrix.md)。

```
i            信息（heap、当前页面、Wi-Fi 状态）
s            扫描 AP
d <序号>      对扫描列表第几号 AP 起 deauth
y <序号> <密码>  ARP 网关毒化
h <序号>      抓包
V <跳过行数>   通过串口导出抓包文件
n <序号> <密码> 中间人门户
z <网址>      设置重定向目标
T            开关重定向
x            全部停止
Z            开机密码（Z reset / Z set <密码> / Z check <密码>）
```

## 六、常见问题

| 现象 | 原因 / 处理 |
|---|---|
| 打补丁时提示找不到指令特征 | framework 版本不对，确认 `platform = espressif32@6.9.0`，`pio pkg update` 后重试 |
| deauth 在发帧但没设备掉线 | 目标启用了 PMF（WPA3-SAE 且强制管理帧保护），或目标在 5 GHz / 有线 |
| 密码页提示连不上 | 密码是用屏幕键盘敲的，点 `连接` 前先看明文输入框确认 |
| 抓包文件是空的 | 没插卡或卡不是 FAT32，运行页会显示 `no sd` |
| 中间人显示 `0 台已连接` | 这个数字统计的是连到**板子自己热点**的设备，不是连真实 AP 的设备 |
| 中间人页面不弹 | 客户端走 HTTPS/HSTS 或非 80 端口；门户只处理 DNS 和 HTTP |

## 七、限制

* **只有 2.4 GHz。** ESP32-WROOM-32 没有 5 GHz 射频，5 GHz-only 的客户端连不上
  中间人热点；但只要和路由器同一二层，仍可以用网关毒化把它断网。
* **没有 NAT。** 这个 core 的 lwIP 没编进 `ip_napt`，中间人门户只能在本地应答
  DNS/HTTP，不能真的把流量转发出去，客户端看到的是门户页面而不是能上网。
* **deauth 对 PMF 无效。** 802.11w 的管理帧保护就是为此设计的，本硬件无法绕过。
* **有线设备**不受 deauth 影响，只能用 ARP 毒化。

## 八、目录结构

```
src/main.cpp                          固件主体（界面 + 四个功能）
src/Setup_ESP32_2432S028R_ST7789.h    TFT_eSPI 配置
src/cjk_font.h, src/digit_font.h      生成的 1-bit 字模（OFL 字体）
tools/                                电脑端工具（打补丁、拉抓包、破解）
docs/                                 串口命令、字体说明、预设示例
```

## 九、参与开发

欢迎提 issue 和 PR，规则见 [CONTRIBUTING.md](CONTRIBUTING.md)。
**不要在 issue 里贴真实的 SSID、BSSID 或密码。**

## 十、安全

漏洞报告方式与威胁模型见 [SECURITY.md](SECURITY.md)。

## 十一、许可

MIT，见 [LICENSE](LICENSE)。第三方组件与 SIL OFL 字体数据见 [NOTICE.md](NOTICE.md)。

## 十二、合规

只能用于自己拥有或已获得书面授权的网络。对第三方网络发送 deauth 帧、投毒 ARP
或架设伪造热点，在绝大多数司法辖区都构成犯罪。作者不承担任何滥用后果。
