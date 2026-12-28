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
