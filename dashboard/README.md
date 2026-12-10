# 基站监控大屏（实验性 / 备用前端）

`index.html` 是一个**单文件静态大屏**，用于在浏览器里集中查看 LoRa 节点状态与 SOS 告警：
深色玻璃拟态界面、SOS 全屏红色闪烁告警、Web Audio 蜂鸣提示音、节点日志滚动。

## 和 `server/templates/index.html` 的区别

| | 本目录（MQTT 版） | `server/templates/index.html`（当前主用） |
| --- | --- | --- |
| 取数方式 | MQTT over WebSocket 订阅 | HTTP 轮询 `http://<server>:8000/api/data` |
| 数据来源 | 任意往 `jizhan/lora_data` 发消息的 MQTT 客户端 | `server.py` 从 4G DTU 收到的 CSV 帧 |
| 需要 Broker | 是 | 否 |
| 状态 | 早期方案，未接入当前服务端 | 与基站/DTU 联调通过 |

> 目前项目主链路是 **LoRa → 4G DTU → server.py → HTTP**，不经过 MQTT。
> 保留本页面是为了给「已有 MQTT 平台」的二次开发者留一个可直接复用的可视化前端。

## 使用

直接双击打开（或任意静态服务器托管）：

```bash
python -m http.server 8080 -d dashboard
# 浏览器打开 http://127.0.0.1:8080
```

默认连接公共测试 Broker `broker.emqx.io:8083`（WebSocket）、订阅主题 `jizhan/lora_data`。
生产环境请改文件底部脚本里的三个常量：

```js
const broker   = "broker.emqx.io";     // 换成自己的 Broker
const port     = 8083;                  // WebSocket 端口
const topic    = "jizhan/lora_data";    // 换成自己的主题
```

**注意**：公共免费 Broker 上的数据任何第三方都能收到，请勿在联调时发送真实人员姓名与位置。
