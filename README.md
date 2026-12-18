# 基于 GNU Radio 的 OFDM 通信系统

> 复现 GNU Radio 官方 OFDM 收发链路，在此基础上融入 Linux 应用层技术栈（mmap / 多进程 IPC / 多线程 / Socket / MQTT），并对每一步做**可量化**的性能与正确性验证。
> 嵌入式 Linux 应用 / 设备接入方向的简历项目。

---

## 量化成果速览

> 每个数字都有实测数据 + 图表支撑，不是「学习了 XX」式的空泛描述。

| 方向 | 指标 |
|------|------|
| **BER 基线**（全项目一致性锚点） | **6.164e-05**（误比特 16 / 比特 259584，有效包 338） |
| BER-SNR 曲线（L5） | SNR 12.3 ~ 18.7 dB，BER 从 ~1e-6（上界）到 7.7e-4，单调下降 |
| 文件 IO：mmap vs read（L7） | 热缓存下 mmap 比 read 快 **6 ~ 8.5×**（64MB）；冷缓存磁盘读 read 快 2.45× |
| 5 种 IPC 对比（L8） | 共享内存吞吐最高 **646 MiB/s**；消息队列延迟最低 **27 µs/块**；5 种 IPC **全部零比特损失**（BER 与单进程基线逐位一致） |
| 多线程 + select/poll（L9） | 4 核达 **3.64× 加速比**后饱和；select 与 poll 高并发下差距 < 5%；6 种配置 BER 恒定 |
| TCP / 裸 UDP / 可靠 UDP（L10） | 裸 UDP 吞吐最高（并发 200 达 **6.1 万 req/s**）；TCP 重传保证 ≈0 丢失（注入 20% 丢包也仅 0.12%）；自研 rudp 恢复请求方向丢包；6 配置 BER 恒定 |
| MQTT 物联网上报（L11） | BER 实时上报公网 broker，手机订阅端到端延迟 avg **232 ms**，浏览器看板实时滚动 |
| 自适应调制 AMC（L12） | 平均吞吐 2.03 bps，相对固定 BPSK **+103%**；SNR < 12 dB 自动降 BPSK 保通（固定 QPSK 此时会失锁断链） |
| 工程化收口（L13） | CMake 统一构建，一条命令编译全部 C 子项目（零警告）；抽取公共库消除 l8/l9/l10 的源码重复拷贝 |
| epoll 高并发服务（L14） | select/poll/epoll 三种事件循环功能等价，4 核下高并发吞吐 4~8.5 万 req/s（18 个数据点全 errs=0）；epoll 水平触发实现 + 客户端指数退避断线重连 + SIGTERM 优雅退出；全程 BER 锚点 6.164e-05 恒定 |

---

## 实时看板

👉 **https://lazhasyj.github.io/gnuradio-ofdm-linux/**

GitHub Pages 永久托管，电脑 / 手机浏览器随时打开，不依赖本机运行。看板订阅公网 broker 的 `ofdm/ber/#`，实时显示 BER 对数轴滚动曲线 + 关键指标卡片。源码在仓库 `docs/`（自包含单文件，内联 mqtt.js + Chart.js，无外部 CDN 依赖）。

---

## 结果一览

| BER vs SNR（L5，简历核心图） | 5 种 IPC 性能 + 正确性（L8） |
|:---:|:---:|
| ![BER vs SNR](data/ber_vs_snr.png) | ![IPC compare](data/ipc_compare.png) |
| 多线程 + select/poll（L9） | TCP / 裸 UDP / 可靠 UDP（L10） |
| ![L9 compare](data/l9_compare.png) | ![L10 compare](data/l10_tcp_vs_udp.png) |
| 固定调制 vs AMC 自适应（L12） | select/poll/epoll 实测对比（L14） |
| ![AMC](data/ber_amc.png) | ![L14 IO compare](data/l14_io_compare.png) |

---

## 架构设计与工程亮点

> 面向面试的核心问答提炼，每个结论都有源码或实测支撑。

### 为什么选这个架构

- **OFDM + GNU Radio**：OFDM 是 4G/5G/WiFi 物理层核心调制方式；GNU Radio 官方 OFDM 示例可作正确性参照（复现后 BER 能对齐），且生成的 flowgraph 能在 Linux 上真实运行并对接 socket / MQTT。不选 MATLAB（闭源、难工程化），不选纯手写 OFDM（工作量过大且无法验证正确性）。
- **逐层叠加 Linux 应用层技术栈**：用同一条 OFDM 数据流（BER 锚点 6.164e-05）贯穿所有 Level，每加一层（mmap → IPC → 多线程 → Socket → MQTT → epoll）都验证「BER 不变」——技术栈不是孤立 demo，而是一条用 BER 证明正确性的真实数据管道。
- **C11 而非 C++ / Go / Python**：嵌入式 Linux 岗 C 更对口，直接暴露 epoll / pthread / socket 系统调用，无 GC 性能可预测（L14 bench 吞吐 4~8.5 万 req/s）。
- **自研可靠 UDP**：为理解可靠传输本质（序号 / 确认 / 重传），能量化对比裸 UDP / TCP / rudp（注入 20% 丢包，TCP 仅 0.12% 丢失），用现成库讲不出这个对比。

### 核心调用链（L14 服务端）

单进程多线程模型：主线程跑 epoll 事件循环（accept + 读命令 + 回响应），`data_thread` 向线程池提交 `ber_task`，worker 算完 BER 更新全局统计 `g_stats` 后通过 **self-pipe** 唤醒主线程。所有 socket 写操作集中在主线程，避免多线程写同一 fd 的竞态；核心数据结构 `stats_t` 用 mutex 保护（worker 写、主线程读）。源码见 `l14_epoll/server.c`、`l14_epoll/protocol.c`、`common/thread_pool/`。

### 最难的 Bug

引入 logger 模块后服务端启动即段错误（exit 139，无任何日志输出）。用 gdb `bt` 定位栈顶 `__vfprintf_internal (s=0x0) ← log_write ← main`——`main` 在 `log_init()` 之前就调用了 `log_info`，`g_fp=NULL` 导致 `fprintf` 解引用空指针。修复两道防线：① 把 config 日志延迟到 `log_init` 之后打印；② `log_write` 加兜底 `if (!g_fp) g_fp = stderr`。教训：模块化重构时初始化顺序是隐性契约，对外 API 必须有「未初始化」降级兜底。

### 可改进方向（按预期收益排序）

1. **`compute_ber` 热路径缓存**：`common/ber/ber.c` 每次被调用都重读 tx 文件 + 重算步长 / 相位，而这些运行期不变——warmup 阶段缓存一次，预计吞吐数量级提升（当前是吞吐瓶颈）。
2. **异步日志**：`l14_epoll/logger.c` 当前每条日志都 `fflush` + 抢全局 mutex，高并发下串行化；改独立日志线程 + 无锁 ring buffer 批量写。
3. **`find_conn` 线性查找 → epoll `data.ptr`**：`l14_epoll/server.c` 连接就绪后 O(n) 扫连接表定位下标；`epoll_ctl` 注册时用 `ev.data.ptr` 存连接指针，就绪后 O(1) 直接拿到。

---

## 技术栈

- **信号处理**：GNU Radio 3.10（OFDM 收发链路 / ZMQ / 信道模型）
- **算法 / 可视化**：Python 3（numpy / scipy / matplotlib）、自研 BER 计算（Python + C 双实现，逐位对齐）
- **Linux 系统编程**：C11（fork / 5 种 IPC / pthread 线程池 / select·poll·epoll / socket TCP·UDP / 自研可靠 UDP rudp / 信号优雅退出 / 指数退避断线重连）
- **构建系统**：CMake（target-based，产物统一输出到 `build/bin`、`build/lib`）
- **物联网**：MQTT（paho-mqtt，QoS1 / 遗嘱 LWT / 心跳 / retain）、EMQX 公共 broker
- **网络仿真**：`tc qdisc netem` 注入丢包，做真实不可靠链路下的量化对比

---

## 项目结构

```
gnuradio_ofdm/
├── CMakeLists.txt          # 顶层构建入口（一条命令编译全部 C 子项目）
├── official/               # 官方原始 flowgraph（不动）
├── modified/               # 魔改 flowgraph（rx_ofdm / rx_ofdm_amc 等）
├── common/                 # 公共库：ber / thread_pool（消除 l8/l9/l10 重复拷贝）
├── mmap_bench/             # L7：read vs mmap 吞吐率对比
├── l8_ipc/                 # L8：fork 双进程 + 5 种 IPC + BER 正确性验证
├── l9_thread/              # L9：多线程控制端 + select/poll
├── l10_socket/             # L10：TCP/UDP 双协议 + 自研可靠 UDP (rudp)
├── mqtt_l11/               # L11：MQTT 上云发布端
├── l14_epoll/              # L14：epoll 高并发数据服务（server/client + bench/plot）
├── docs/                   # GitHub Pages 源（实时看板 index.html + .nojekyll）
├── data/                   # 量化产出（*.csv / *.png）+ 基线数据
│   └── archive/            # 历史备份收纳
├── plot_setup.py           # 公共绘图初始化（Agg 后端 + CJK 字体注册）
└── 顶层脚本                # ber_calc*.py / plot_*.py / zmq_rx_ber.py / sweep_*.sh
```

---

## 快速开始

### 1. 环境依赖（Ubuntu 24.04）

```bash
sudo apt install gnuradio cmake build-essential \
    python3-numpy python3-matplotlib python3-scipy
```

MQTT（可选，L11）：

```bash
# 系统 Python 标记为 externally-managed，需加 --user（或 PIP_BREAK_SYSTEM_PACKAGES=1）
python3 -m pip install --user paho-mqtt
```

### 2. 构建全部 C 子项目

```bash
cmake -S . -B build
cmake --build build -j"$(nproc)"    # 可执行 → build/bin，静态库 → build/lib
```

### 3. 示例：复现 L8 的 5 种 IPC 对比图

```bash
cd l8_ipc
python3 run_compare.py        # 每种 IPC 跑 10 次取中位数，写 ../data/ipc_compare.csv
cd ..
python3 plot_ipc.py           # 生成 data/ipc_compare.png
```

### 4. 示例：画 BER-SNR 曲线（L5 数据已在 data/）

```bash
python3 plot_ber.py           # 读 data/ber_vs_snr.csv → data/ber_vs_snr.png
```

---

## 各 Level 进度

### ✅ 已完成（阶段 1 + 阶段 2 + L14）

| Level | 内容 | 核心产出 |
|:---:|------|------|
| 0–3 | OFDM 基础 / 回环仿真 / 收发分离 / 信道模型落盘 | 跑通官方示例，理解全链路 |
| 4 | BER 基础测量 | 外部脚本按包对齐算 BER，锁定 6.164e-05 基线 |
| 5 | BER vs SNR 曲线 | `data/ber_vs_snr.png`（简历核心图） |
| 6 | ZMQ 数据流出 | flowgraph → ZMQ PUB → 外部程序独立算 BER |
| 7 | 文件 IO + mmap | 热缓存 mmap 6~8.5× 加速 |
| 8 | 多进程 + 5 种 IPC | 吞吐/延迟对比 + 零比特损失验证 |
| 9 | 多线程控制端 + select/poll | 3.64× 加速比 + 事件循环对比 |
| 10 | Socket C/S + 可靠 UDP | TCP/UDP/rudp 量化对比 + 丢包恢复 |
| 11 | MQTT 物联网上报 | 手机实时看板 |
| 12 | 自适应调制 AMC | 三调制 BER-SNR 对比 + AMC 吞吐收益 |
| 13 | CMake 工程化收口 | 统一构建 + 公共库去重 |
| 14 | epoll 高并发数据服务 | select/poll/epoll 对比 + 断线重连 + 信号优雅退出 + 工程化（logger/config/protocol） |

### 🔜 计划中（第三梯队，有余力再做）

- 驱动方向：简单字符设备驱动 demo
- L15：跨平台到 I.MX6ULL（交叉编译 + 守护进程 + 看门狗）
- L16：从零搭建 OFDM 接收机
- L17：机器学习调制识别 / 真实 SDR 硬件

---

## BER 基线锚点

全项目正确性回归的统一基准：

- **BER = 6.164e-05**（误比特 16 / 比特 259584，有效包 338，步长 100 相位 0）
- 基线数据：`data/ber_rx_l8.dat` / `data/ber_tx_l8.dat`（已强制纳入 git）
- 判定：任何 Level 改动后，`STATUS` 返回的 BER 若回到 `6.164e-05`，说明功能未被破坏。L8/L9/L10/L13/L14 的正确性验证全部以此为锚点，逐位一致。
