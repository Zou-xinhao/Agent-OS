# Agent-OS 演示

视频使用三核 QEMU，从与最终验收相同的源码提交重新构建并录制。画面为真实串口输出，中文说明按章节附在画面下方，播放速度按行调整。源码提交为 `efbec79954d2eadf18a66dced1a2add482c4794c`，视频长 67 秒（1280×720，H.264）。

录制批次每组各读 4,096 次，七组的中位数是映射直读 7,495、系统调用 634,686 个 `rdtime` 计数。完整解码通过，并抽帧核对了字幕、命令和计时输出。

## 画面顺序

1. 启动 xv6，画面顶端标出运行版本。
2. 用 `agenttests --named` 展示三个工具共六轮调用、摘要写入与读回。
3. 用 `agentsysadmin` 展示三轮自动巡检，依次观察心跳、同组通知和心跳，回收演示进程后核对历史记录。
4. 用 `memselftest` 验证配额、回收和保护页。触碰保护页的子进程会因预期的缺页退出，随后专项打印 `guard OK`。
5. 用 `mem_bench paired` 展示同一批 Context 记录的七组配对读回。片尾汇总本次录像的两列中位数。

[演示视频](agent-os-proj61.mp4) · [完整串口记录](serial.txt) · [校验文件](SHA256SUMS) · [完整测试报告](../docs/test-report.md)

## 重新录制

在已安装 RISC-V 工具链和 QEMU 的 Linux 环境使用 Pillow 和 imageio-ffmpeg。可从任意目录调用录制脚本，`--source` 传入要验证的干净源码目录。字体参数以 WSL 为例。

```sh
video_env=$(mktemp -d)
python3 -m pip install --target "$video_env" Pillow==13.0.0 imageio-ffmpeg==0.8.2
PYTHONPATH="$video_env" python3 tools/record-demo.py /tmp/agent-os-demo \
  --source "$PWD" \
  --font /mnt/c/Windows/Fonts/msyh.ttc \
  --mono /usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf
```

录制脚本会构建镜像，启动 QEMU 并等待每条命令完成，随后核对关键输出、保存串口记录、编码 MP4。性能计数因运行环境和宿主负载而有所波动。
