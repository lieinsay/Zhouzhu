# 州渚系统管理台

双击仓库根目录的 [州渚系统管理台.cmd](../../州渚系统管理台.cmd)。已有管理台时会直接打开 [本机首页](http://127.0.0.1:4191/)。首次启动只打开管理台，按需启动具体系统。

| 系统 | 命令行 ID | 默认端口 | Rider 构建目标 |
| --- | --- | --- | --- |
| 自然世界生成器 | `nature` | 4195 | `zhouzhu_gen_cli` |
| 液态水系统（纯容器） | `water` | 4193 | `zhouzhu_container_water_lab_worker` |
| 世界数据管理 | `world-data` | 4207 | `zhouzhu_world_data_cli` |

管理台使用 Python 标准库，生成器沿用 Node.js。开发机已用 Python 3.12 和 Node.js 24 验证。缺少构建产物时按 [Rider 构建说明](../../docs/BUILD-RIDER.md) 构建对应目标。水台沿用已有脚本的 worker 搜索顺序。

## 日常使用

- **启动并进入** 会等身份接口就绪再打开新标签页。右侧三角按钮仅启动，方块按钮停止，圆箭头重启，文档按钮显示详情和最近一次托管日志。
- **全部启动** 会启动可用的未启动系统。点「全部系统」旁的调节按钮，勾选需要的系统并保存组合。选中组合后，列表和批量操作只针对组合，顶部计数仍统计全部系统。组合保存在当前浏览器。
- **外部运行** 表示登记端口上已有同一身份的服务。可直接进入，管理台不会接管或结束它。若端口上是其他服务，管理台会报告冲突。只检查登记端口，手动另选端口或世界数据台自动换端口时，请同步修改对应登记文件的 `port` 后点「刷新」。
- **关闭网页** 保留后台进程。右上角「退出管理台」会尝试停止所有托管系统，范围不受当前组合影响。停止或重启前请先保存实验，已报告的运行中任务会阻止对应系统退出。批量操作逐项返回结果，部分失败不会回滚其他系统。
- **资源与日志** 统计 Windows 托管服务主进程的 CPU 占比与工作集，计算子进程另计。任务数来自服务公开的运行中任务清单，世界数据台没有该清单。未采集的值显示为「—」。操作记录保留本次管理台最近 120 条操作。进程输出位于 `build/system-hub/<ID>.log`，下次启动同一系统时覆盖，页面展示末尾 16 KiB。

系统管理台只管理本机工具。启动不提交生成任务、不推进存档，也不会将这些系统自动连接到同一世界。各系统保留原有独立入口和默认数据目录。

## 接入新系统

1. 在 [services](services/) 下增加一个 UTF-8 JSON 文件。文件名去掉扩展名即系统 ID，以小写字母开头，可含小写英文字母、数字和连字符。一个系统一份文件。
2. 在仓库根目录运行 `python -X utf8 tools/system-hub/hub.py check` 检查配置、入口和构建产物。
3. 点「系统列表」旁的「刷新」或执行 `reload`。新增系统即可使用。若需要修改或移除正在托管的系统，请先单独停止该系统。刷新校验失败会保留上一份配置。

下面以假设的气候工具 `services/climate.json` 为例。将路径、端口和身份字段换成自己的服务约定。

```json
{
  "name": "气候与天气",
  "description": "查看风场与降雨输入",
  "port": 4215,
  "command": ["python", "tools/climate/server.py", "--port", "{port}"],
  "probe": ["/api", "service", "zhouzhu.climate.v1"]
}
```

| 约定 | 含义 |
| --- | --- |
| `command` | 字符串数组，每项对应一个参数。工作目录为仓库根。首项可用 `python`、`node` 或仓库内的 `.exe` 相对路径。启动时替换 `{port}`，不经过 shell。 |
| `probe` | 依次为只读 GET 路径、顶层 JSON 字段名和预期字符串。例如上例的 `/api` 返回 `{"service":"zhouzhu.climate.v1"}`。服务应绑定 `127.0.0.1`，在 `/` 提供操作页面，身份接口应能快速响应。 |
| `binaries`、`target` | 可选。前者列出可用的后端程序相对路径，命中任一项即可。后者用于缺失提示。 |
| `jobs` | 可选的只读任务清单路径。接受数组或带 `jobs` 数组的对象，计入 `status=running` 且非只读的任务以及另列的 `activity` 数组。 |
| 退出 | 入口进程持续提供服务，不自行脱离。标准输入留给管理台。管道关闭时 Python 走 `KeyboardInterrupt`，Node.js 走 `SIGINT`，原生 EXE 需响应标准输入 EOF。各服务负责回收自己的工作进程。等待超时会保留进程并报错。 |

登记文件和入口脚本按本机代码管理，接入前应核对来源。网页与 HTTP 接口只能操作已登记的 ID。

## 命令行和无头检查

从仓库根执行。管理台默认端口被占时，可在子命令前加 `--port 4214` 指定其他空闲端口，后续命令沿用同一端口。

```powershell
python -X utf8 tools/system-hub/hub.py open
python -X utf8 tools/system-hub/hub.py status
python -X utf8 tools/system-hub/hub.py start nature water
python -X utf8 tools/system-hub/hub.py restart water
python -X utf8 tools/system-hub/hub.py logs water
python -X utf8 tools/system-hub/hub.py stop --all
python -X utf8 tools/system-hub/hub.py reload
python -X utf8 tools/system-hub/hub.py quit
```

`open` 和 `start` 可自动启动管理台，只有 `open` 打开浏览器。用 `serve` 可在前台运行。网页和命令行共用 `GET /api`、`GET /api/logs/<ID>` 与 `POST /api/control`。控制请求使用 JSON，例如 `{"action":"start","ids":["water","nature"]}`。批量操作检查各项的 `ok` 和 `message`，退出或刷新时使用空数组。

`python -X utf8 tools/system-hub/test_hub.py` 在临时端口和新建工作区中验证三个真实服务、浏览器请求来源限制、冲突、外部复用、配置刷新、任务保护和进程退出。
