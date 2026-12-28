# Vermeer 构建和离线诊断脚本

[设备入口](../../../../build.mk) · [模块与镜像](../README.zh-CN.md) · [原生工具](native/README.md) · [休眠诊断](../kiwi-fast-pm.zh-CN.md)

从仓库根目录运行。构建规则通过本目录的稳定路径调用脚本。单元测试与入口同目录，`make -f build.mk check-vermeer` 运行测试和板级检查。

| 任务 | 入口 |
| --- | --- |
| 合并配置、核对生效值与 ACK 基线 | [config.py](config.py)、[check_tree.py](check_tree.py) |
| 构建覆盖层、比对模块 | [overlay.py](overlay.py)、[verify_modules.py](verify_modules.py) |
| 准备 Recovery 包 | [anykernel.py](anykernel.py)、[原生修补器](native/patch_boot.c) |
| 关闭板级配置抽样编译 | [check_board_off.sh](check_board_off.sh) |

## 离线分析一次休眠采集

```bash
scripts=vendor/xiaomi/vermeer/scripts
python3 "$scripts/suspend_residency.py" < kernel.log
python3 "$scripts/decode_kiwi_votes.py" < kernel.log
python3 "$scripts/decode_kiwi_pm.py" trace
python3 "$scripts/decode_kiwi_rtc.py" trace
```

两份输入须来自同一次启动。前两条读取内核日志，后两条读取使用 mono 时钟的 ftrace 文本。先检查丢失事件和不完整窗口，再对齐 IRQ、固件原因和闹钟。计数为零或缺少报文分类时保留未知结论。原始采集留在仓库外，分享前移除设备标识、账号和凭据。

### 重复刷新与固件表变化

用同一轮启动的内核日志运行 `python3 vermeer_edges.py < window`，同时保留 `suspend_votes.py` 的三阶段槽位对照。保留 K70、Kiwi 和 PM 挂起边界行。每次报告最多保留八次刷新，lost 为覆盖数，gap 是相邻可见序号之差减一。done 为零表示没有对应的退出计数器读数。to_exit_ticks 只约束刷新与机器睡眠返回的时间范围，无法单独证明硬件执行。

records_mask 每位对应从 0x48 起的一个 32 位字，rows_mask 每位对应 0xc0 起的一行。两者比较 late 与 early，vote_mask 比较 early 阶段同一次 QMP 调用前后，变化为零也可能是投票值未变。PCIe 以 ticket 关联本地门控采样。RX 按线程和 pending_ns 配对，只在等待覆盖最近一次入队时拆分到运行、出队的间隔。它包含队列和调度开销，不能替代调度器跟踪。

`vermeer_wakes.py` 按 cookie、设置者及到期时间关联挂起闹钟和 timerfd，输出触摸锁存到按键上报间隔。`qcril_locks.py --before base.telephony after.telephony after.power` 需要有重叠的同次启动快照。超时标记只表示同时仍有未见应答的请求。`msf_locks.py` 的 qq_socket_port_match 仅描述 500 毫秒内单一 QQ 候选与 WLAN 唤醒端口相符。

### v33 的主机采集与证据范围

- 每次读取 qcom_stats/ddr 后立即从内核日志保留最后一条 K70FreqSync。把基线同步、挂起窗口和结束同步按顺序交给 `python3 vermeer_rsc.py` 的标准输入，按 start 去重。只比较同次启动的成功同步。行变化掩码对应同步前后，累计差值比较两次同步后读数。全零无法区分统计未发布与没有驻留。RSC 原始状态和命令状态依次对应最后一次刷新、机器睡眠退出和恢复报告。结合 `vermeer_edges.py` 的 source、cpu 和 lost 检查 CPU PM 与 genpd 回调。
- 在启动后尽早将同一次启动的 OEM Hook 服务 `logcat -b all -d -v time` 输出经管道传给 `python3 qcril_identity.py`，只保存输出的编号和时间。不要保存原始消息体。使用 `qcril_locks.py --metadata ids --before base.telephony after.telephony after.power` 分析有重叠的快照。同序号前后 100 毫秒内的显式消息字段、OEM 请求编号和 QOEMHOOK 头部编号分别报告。同一字段冲突标为 ambiguous，缺失标为 unknown。rearm_candidate 表示按最后一次持锁申请计算的候选期限变化，服务内部是否真的重置仍需直接日志证明。
- KiwiRXCheck 保存检查积压时的最后等待和运行时间。KiwiRXBatch 使用同一线程上批结束至出队时的累计调度计数差，rq_ns 依赖调度统计启用，exec_ns 依赖调度器记账时点。批次内可能有多个包，无法直接当作单包调度延迟。用同一 ticket 的 LPASS 返回时间与下一门控时间比较。QQ 的 qq_uid_to_release_ms 要求端口匹配、单一网络 UID 证据及可见持锁时长，表示 WLAN 事件到释放的时间。
