# PP-OCRv6 离线 OCR 工具包（C++ / ONNX Runtime + OpenCV）

纯 C++17 实现的离线 OCR 工具包：使用 **PP-OCRv6_small_det** 做文字检测、**PP-OCRv6_small_rec** 做文字识别，完整保留 **DET → 裁剪 → REC → 合并** 的流程，输入一张截图直接返回每项文字的**内容、四点坐标、置信度**。

- **完全离线**：运行期不访问任何在线 OCR API，不下载模型，不依赖 Python。
- **可被 C++ 一起打包**：核心逻辑编译为静态库 `libppocrv6_ocr.a`，直接链接进内部工程；命令行只是它的薄封装。
- **路径全可配置**：模型路径、字典路径、输入图片、输出路径都通过参数/环境变量指定。

## 流程

```
输入截图 (BGR)
   │
   ├─ 1. DET  PP-OCRv6_det_small.onnx
   │       resize(短边≥736，32 的倍数) → 归一化 → 推理 → 概率图
   │       → 阈值二值化 + 2x2 膨胀 → 轮廓 → minAreaRect → 外扩(unclip)
   │       → 映射回原图坐标 → 过滤 → 按行/列排序
   │
   ├─ 2. 裁剪  对每个四点框做透视变换裁剪（竖长文本自动旋转 90°）
   │
   ├─ 3. REC  PP-OCRv6_rec_small.onnx
   │       按宽高比排序分批 → 缩放到高 48、右侧补零 → 推理 → CTC 贪心解码
   │
   └─ 4. 合并  丢弃空文本 / 置信度 < text_score 的项
              输出 {text, score, box:[[x,y],[x,y],[x,y],[x,y]]}
```

> 没有把 DET 和 REC 拼成单个 ONNX，也没有让 REC 直接吃整张截图：REC 只接受 48px 高的单行文本条，整图输入的结果没有意义。这套两阶段流程就是 PaddleOCR / RapidOCR 的标准做法，未做替换。

## 目录结构

```
CMakeLists.txt
include/ppocrv6/ocr.h        # 对外 API（OcrEngine / OcrOptions / OcrItem）
src/det.*                    # DBNet 前后处理 + 推理
src/rec.*                    # 透视裁剪 + CTC 解码 + 推理
src/ocr.cpp                  # 流程编排、阈值过滤、JSON 序列化
src/main.cpp                 # 命令行入口
src/ocr_main.cpp             # 单文件版 ocr（守护进程 + 一次性模式 + 规则自动点击模式）
src/auto_click.h             # 自动点击规则接口（规则结构、匹配、shell 点击命令）
src/auto_click.cpp           # 轻量 JSON 解析、规则匹配、识别框中心点、sh -c 模拟点击
models/                      # 两个 ONNX 权重 + ppocrv6_dict.txt + MODEL_SOURCES.md
scripts/download_models.sh   # 下载并校验模型
scripts/fetch_onnxruntime.sh # 下载 ONNX Runtime C++ 预编译包
tests/sample_zh.png          # 测试截图
tests/test_ocr.cpp           # 回归测试
tests/test_auto_click.cpp    # 自动点击规则单元测试（无需模型）
```

## 依赖

| 依赖 | 版本 | 说明 |
| --- | --- | --- |
| C++ 编译器 | 支持 C++17 | g++ 9+ / clang 10+ / MSVC 2019+ |
| OpenCV | 4.x | 需要 `core imgproc imgcodecs` |
| ONNX Runtime C++ | 1.17+（已验证 1.32.0） | 需要头文件 + `libonnxruntime.so` |

模型文件已随仓库提供（共约 30 MB），来源、SHA-256 和自行转换步骤见 [`models/MODEL_SOURCES.md`](models/MODEL_SOURCES.md)。

## 构建

```bash
# 1) 获取 ONNX Runtime C++（官方 release，二选一）
scripts/fetch_onnxruntime.sh 1.32.0 /opt/ort
#   或使用已有的 ORT 目录：export ONNXRUNTIME_ROOT=/path/to/ort

# 2) 如需重新下载模型（可选，仓库已带）
scripts/download_models.sh

# 3) 编译
cmake -S . -B build -DONNXRUNTIME_ROOT=/opt/ort -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure   # 回归测试，期望 ALL CHECKS PASSED
```

产物：`build/libppocrv6_ocr.a`、`build/ppocrv6_ocr`（CLI）、`build/ppocrv6_ocr_test`。

## 命令行用法

```bash
./build/ppocrv6_ocr --input tests/sample_zh.png --output result.json --pretty
```

只给一张图片即可，模型路径默认取 `models/`（或环境变量 `PPOCRV6_MODEL_DIR`）：

```bash
PPOCRV6_MODEL_DIR=/opt/models ./build/ppocrv6_ocr --input screenshot.png
```

输出（节选）：

```json
{
  "image": "tests/sample_zh.png",
  "width": 1280,
  "height": 760,
  "elapse_ms": 671.9,
  "count": 19,
  "results": [
    {"text": "离线OCR工具包·内部调用示例界面", "score": 0.99875, "box": [[21, 15], [334, 16], [333, 40], [21, 39]]},
    {"text": "2026年第三季度对账结果", "score": 0.99891, "box": [[19, 76], [282, 78], [282, 106], [19, 105]]},
    {"text": "合计金额：2,144.50元 支付方式：对公转账 流水号8820260930417", "score": 0.97561, "box": [[42, 358], [519, 358], [519, 378], [42, 378]]}
  ]
}
```

`box` 固定为 4 个点，顺序 **左上 → 右上 → 右下 → 左下**，坐标是原图像素。

全部参数：

| 参数 | 默认值 | 含义 |
| --- | --- | --- |
| `--input, -i` | 必填 | 输入截图（png/jpg/bmp/webp） |
| `--output, -o` | stdout | JSON 输出路径，`-` 表示标准输出 |
| `--det-model` | `models/PP-OCRv6_det_small.onnx` | 检测模型 |
| `--rec-model` | `models/PP-OCRv6_rec_small.onnx` | 识别模型 |
| `--dict` | `models/ppocrv6_dict.txt` | 字符字典 |
| `--limit-side-len` | `736` | DET 输入短边下限（缩放后取 32 的倍数） |
| `--det-thresh` | `0.3` | 概率图二值化阈值 |
| `--box-thresh` | `0.5` | 文本框平均概率阈值 |
| `--unclip-ratio` | `1.6` | 文本框外扩系数 |
| `--text-score` | `0.5` | 低于该置信度的识别结果被丢弃 |
| `--batch-num` | `6` | REC 批大小 |
| `--threads` | `0`（自动） | ONNX Runtime 线程数 |
| `--no-dilation` | 关 | 关闭 DET 掩码 2x2 膨胀 |
| `--pretty` | 关 | 美化 JSON 缩进 |

## 作为 C++ 库集成（内部打包）

```cpp
#include <opencv2/imgcodecs.hpp>
#include <ppocrv6/ocr.h>

ppocrv6::OcrOptions options;
options.det_model_path = "/opt/app/models/PP-OCRv6_det_small.onnx";
options.rec_model_path = "/opt/app/models/PP-OCRv6_rec_small.onnx";
options.dict_path      = "/opt/app/models/ppocrv6_dict.txt";
options.text_score     = 0.5;   // 其余后处理参数保持默认即可

ppocrv6::OcrEngine engine(options);               // 加载一次，长期复用
cv::Mat image = cv::imread("screenshot.png", cv::IMREAD_COLOR);

for (const auto& item : engine.run(image)) {
  // item.text   UTF-8 文本
  // item.score  置信度 (0~1)
  // item.box[0..3] 四点坐标，TL, TR, BR, BL
  std::cout << item.score << " " << item.text << "\n";
}
std::string json = ppocrv6::OcrEngine::toJson(engine.run(image), false);
```

内部工程只需两行 CMake：

```cmake
add_subdirectory(third_party/ppocrv6-offline-ocr)   # 或把 include/ 与 libppocrv6_ocr.a 拷进去
target_link_libraries(your_app PRIVATE ppocrv6::ocr) # 自动带上 OpenCV 与 ONNX Runtime
```

打包注意：

- `libppocrv6_ocr.a` 是静态库；ONNX Runtime 官方预编译包提供的是 **共享库** `libonnxruntime.so`，需要随包一起分发（CMake 已写入 `RPATH`）。若要求单一可执行文件，请用 `--build_shared_lib OFF --parallel` 自行编译 ORT 静态库，再把 `-DONNXRUNTIME_ROOT` 指向它。
- 模型文件不编进二进制，作为外部资源随包分发即可；路径可配置，方便热更新。
- `OcrEngine` 加载一次模型后复用，单次 `run()` 无需重新初始化；一个实例不要跨线程并发调用，多线程请每线程一个实例。

## Android 交叉编译与集成

Android 端同样只依赖 OpenCV + ONNX Runtime，NDK 直接交叉编译，不引入 Java/JNI 代码；`libppocrv6_ocr.a` 可被 APK 的 native 工程直接链接。

```bash
# 1) Android NDK（r26+，默认路径 /opt/android-ndk）
export ANDROID_NDK_ROOT=/opt/android-ndk

# 2) 指定 ABI 的 OpenCV 静态库（core/imgproc/imgcodecs，NDK 编译，脚本会下载 4.10.0 源码）
scripts/build_opencv_android.sh arm64-v8a

# 3) ONNX Runtime Android 版（Maven Central 官方 AAR，含 headers/ 与 jni/<abi>/libonnxruntime.so）
scripts/fetch_ort_android.sh arm64-v8a 1.32.0

# 4) 交叉编译本工具包
scripts/build_android.sh arm64-v8a
# 产物：build-android-arm64-v8a/libppocrv6_ocr.a、build-android-arm64-v8a/ppocrv6_ocr
```

- ABI：`arm64-v8a`（默认）/ `armeabi-v7a`，最低 API 24（Android 7.0）。
- 共享库 / CLI 链接时带 `-Wl,-z,max-page-size=16384`，满足 Android 15+ 的 16 KB 页对齐要求。
- 集成到 APK：把 `libonnxruntime.so` 与 NDK 的 `libc++_shared.so` 放进 `jniLibs/<abi>/`，CMake 里链接 `libppocrv6_ocr.a`（或 `-DPPOCRV6_BUILD_SHARED=ON` 得到的 `libppocrv6_ocr.so`），`minSdk 24`，`abiFilters "arm64-v8a"`。
- 在设备/模拟器上跑 CLI：

```bash
# 发布包解压后整包推送（内部结构：bin/、lib/、models/、tests/）
adb push ppocrv6-ocr-android-arm64-v8a-v1.0.0 /data/local/tmp/ppocrv6
adb shell "cd /data/local/tmp/ppocrv6 && LD_LIBRARY_PATH=lib ./bin/ppocrv6_ocr --input tests/sample_zh.png"
```

说明：Android 的链接器不读 `DT_RPATH`，运行时用 `LD_LIBRARY_PATH=lib` 指定库目录；模型查找顺序为 `PPOCRV6_MODEL_DIR` → 当前目录 `models/` → 可执行文件同级 `models/` → 可执行文件上级 `models/`（对应发布包的 `bin/` + `models/` 布局）。

### 单文件可执行程序 `ocr`（Android arm64-v8a）

一个**不依赖任何额外文件**的可执行程序：ONNX Runtime（静态编译）、OpenCV、C++ 运行库、PP-OCRv6_small 的 DET/REC 两个 ONNX 权重和字符字典全部被链接/内嵌进同一个 ELF。运行时只需要系统自带的 `libc.so / libm.so / libdl.so / liblog.so`，不需要 `libonnxruntime.so`、`libc++_shared.so` 和 `models/` 目录。

**默认行为（无参数）= 守护进程**：启动后连接 Android 桥接 APK 创建的抽象命名空间 socket `@ocr_bridge`，发送 `HELLO ocr/1` 后常驻后台等待指令。**启动时不截图、不推理**；只有收到 APK 发来的 `CAPTURE` 指令时才执行 `screencap -p` 截图并运行 DET → 裁剪 → REC → 合并，把结果写回 APK（同时尽力写入 `/sdcard/ocr_result.json`）。APK 服务未启动或中途断开时每秒重连；收到 SIGINT/SIGTERM 退出。正常时不向标准输出打印任何内容（没有 `--help` 文本），诊断信息只写 stderr。

其他模式：

- `ocr --once [output.json]`：不连接 socket，直接截图 + 识别 + 写文件（默认 `/sdcard/ocr_result.json`）。
- `ocr <图片路径> [output.json]`：不连接 socket，识别指定图片并写文件（默认 `/sdcard/ocr_result.json`）。
- `ocr --socket <name>`：覆盖抽象命名空间名称（默认 `ocr_bridge`，用于测试）。
- `ocr --no-autostart`：连接不上 APK 时不尝试用 `am` 拉起桥接服务（默认会自动拉起）。
- `ocr --rules <rules.json> [--source-image <图片>]`：不连接 APK，按规则 JSON 自动循环截图→识别→匹配→点击（见下节）。

### 规则自动点击（`--rules`，v1.4.0 新增）

只改 OCR 主程序即可使用，APK 无需改动：把一个规则 JSON 文件放到设备上，以 `--rules` 启动 `ocr`。
每轮执行 `screencap`（或 `--source-image` 指定的图片）→ OCR → 按规则匹配 → 命中后取识别框四个角点的中心（宽高中心，四舍五入）→ 通过 `sh -c` 执行点击命令（默认 `input tap <x> <y>`）。

```json
{
  "settings": {
    "interval_ms": 500,
    "max_tap": 10
  },
  "rules": [
    {
      "name": "点功能特权",
      "text": "功能特权",
      "match": "exact",
      "min_score": 0.9,
      "wait_ms": 800
    }
  ]
}
```

| 字段 | 默认值 | 说明 |
| --- | --- | --- |
| `settings.interval_ms` | `500` | 未命中任何规则时，两次截图之间的等待毫秒数 |
| `settings.max_tap` | `10` | 成功点击次数上限，达到后退出（退出码 0）；`0` 表示不限制 |
| `settings.tap_command` | `"input tap {x} {y}"` | 点击命令模板，`{x}`/`{y}` 替换为中心点坐标，经 `sh -c` 执行；可换成自己的脚本，如 `"sh /data/local/tmp/click.sh {x} {y}"` |
| `rules[].name` | `""` | 规则名，仅用于日志 |
| `rules[].text` | 必填 | 要匹配的文本（非空） |
| `rules[].match` | `"exact"` | 匹配方式：`exact` 完全相等、`contains` 包含、`prefix` 前缀、`regex` ECMAScript 正则（`regex_search`） |
| `rules[].min_score` | `0.0` | 识别置信度下限（0~1），低于该值的文本项不参与匹配 |
| `rules[].wait_ms` | 同 `interval_ms` | 点击成功后，下一次截图前的等待毫秒数 |

匹配规则：

- 按 `rules` 的书写顺序逐条尝试，**第一条有命中的规则**生效；同一条规则命中的多个文本项中取置信度最高的一项（分数相同取靠前者）。
- 命中后本轮只点击一次；点击成功后计数加一，等待该规则的 `wait_ms` 再进入下一轮；未命中则等待 `settings.interval_ms`。
- 每轮识别结果仍会尽力写入 `/sdcard/ocr_result.json`（与守护模式格式相同）；点击、失败、启停信息写入 stderr。
- 连续 5 次截图/推理失败，或点击命令连续 5 次执行失败时退出，退出码 1；收到 SIGINT/SIGTERM 正常退出（退出码 0）。
- `--source-image <图片>` 用固定图片代替 `screencap` 反复识别，便于在 host/qemu 上验证规则与匹配逻辑。

```bash
adb push ocr /data/local/tmp/ocr
adb push ocr_rules.json /data/local/tmp/ocr_rules.json
adb shell su -c 'chmod 755 /data/local/tmp/ocr'
adb shell su -c 'nohup /data/local/tmp/ocr --rules /data/local/tmp/ocr_rules.json >/data/local/tmp/ocr_autoclick.log 2>&1 &'
# 日志示例：ocr: tap 1/10 rule="点功能特权" text="功能特权" score=0.991 center=(640,360) cmd="input tap 640 360"
```

**APK 被系统杀掉后的自动拉起**：守护进程连不上 `@ocr_bridge` 时，默认最多每 5 秒执行一次
```
/system/bin/am start-foreground-service -a com.ocr.bridge.action.START -n com.ocr.bridge/.BridgeService --user 0
```
（`am` 由 root 端 fork/exec，输出丢弃，`ANDROID_ROOT/ANDROID_DATA` 自动补齐；Android 7 没有该子命令时回退 `am startservice` 同参数）。APK 的 `BridgeService` 是 `exported` 的**无界面前台服务**，只负责承载监听 socket，不启动任何 Activity、也不绑定主界面，因此不会把应用界面拉到前台。服务重新监听后守护进程的重连循环会自动接上。若系统限制后台启动服务，可手动打开一次应用，或使用 `--no-autostart` 完全关闭该行为。

**与 APK 的协议**（UTF-8 文本行，`\n` 结尾，一行一条消息）：

| 方向 | 消息 | 说明 |
| --- | --- | --- |
| ocr 端 → APK | `HELLO ocr/1` | 连接建立后的握手，APK 据此标记“OCR 就绪” |
| APK → ocr 端 | `PING` | 心跳探测 |
| ocr 端 → APK | `PONG` | 心跳响应 |
| APK → ocr 端 | `CAPTURE` | 截图并识别；结果同时尽力写入 `/sdcard/ocr_result.json` |
| APK → ocr 端 | `CAPTURE <图片路径>` | 识别指定图片（调试/测试用，不截图） |
| ocr 端 → APK | `OK <单行 JSON>` | 识别成功，JSON 字段与文件格式一致（`image/width/height/elapse_ms/count/results`） |
| ocr 端 → APK | `ERR <单行错误信息>` | 识别失败、图片无法打开、未知指令等 |

APK 侧实现与 root 端启动说明见配套仓库
[`ppocrv6-ocr-bridge`](https://github.com/xioo0317/ppocrv6-ocr-bridge)（APK 不内嵌 `ocr`，`ocr` 单独推送运行）。

```bash
# root 端启动守护进程（APK 先启动桥接服务）
adb push ocr /data/local/tmp/ocr
adb shell chmod 755 /data/local/tmp/ocr
adb shell su -c 'nohup /data/local/tmp/ocr >/dev/null 2>&1 &'
# 之后在 APK 中点击“截图并识别”，由 APK 发送 CAPTURE 指令触发截图与推理
```

构建步骤（一次性）：

```bash
scripts/build_opencv_android.sh arm64-v8a                 # OpenCV 静态库（已有可跳过）
scripts/build_ort_android_static.sh 1.32.0                # 从源码编译 ORT 静态库并收集 103 个 .a
scripts/build_ocr_android.sh arm64-v8a                    # 交叉编译并链接成单个 ocr
# 产物：build-ocr-android-arm64-v8a/ocr（已 strip，约 58 MB，16 KB 页对齐）
```

输出 JSON 示例（字段与 CLI 一致）：

```json
{
  "image": "screencap",
  "width": 1280, "height": 760, "elapse_ms": 431.2, "count": 19,
  "results": [
    {"text": "离线OCR工具包·内部调用示例界面", "score": 0.99875, "box": [[21,15],[334,16],[333,40],[21,39]]}
  ]
}
```

说明：全部静态链接后单文件体积约 58 MB（模型 30 MB 内嵌其中）；静态 ORT 需要保留 contrib 算子（`FusedConv` 的 `GetFusedActivationAttr` 被 fp16 卷积内核引用）。`src/ocr_main.cpp` 中的截图/推理/写文件流程可直接复用；本轮不涉及 ImGui。

## CI 与自动发布（正式版）

仓库内置两条 GitHub Actions 工作流，全部使用官方 runner，不依赖任何私有密钥：

| 工作流 | 触发条件 | 内容 |
| --- | --- | --- |
| `.github/workflows/ci.yml` | push `main`、PR、手动 | Linux：编译 + `ctest` + CLI 冒烟（校验 19 项文字/坐标/置信度）；Android：`arm64-v8a` / `armeabi-v7a` 交叉编译静态库、共享库、CLI，打包并检查 ELF 架构与 16 KB 页对齐 |
| `.github/workflows/release.yml` | push `vX.Y.Z` tag 或手动填写已存在 tag | 构建 Linux x86_64（静态 OpenCV，随包仅依赖 `libonnxruntime.so`）+ Android 双 ABI，跑测试并校验打包产物可独立运行 → 生成 `SHA256SUMS.txt` → 创建/更新 GitHub Release（**正式版**：非草稿、非预发布、设为 Latest） |

### 发布一个正式版

```bash
# 1) 将 CMakeLists.txt 的 project(VERSION) 改为新版本号并提交
git commit -am "Release v1.2.3" && git push origin main

# 2) 打 tag 并推送，即自动开始构建与发布
git tag v1.2.3
git push origin v1.2.3
```

- 只接受 `vMAJOR.MINOR.PATCH` 形式（`-rc`、`-beta` 等预发布 tag 会被直接拒绝，避免误发正式版）；
- 发布完成后见 https://github.com/xioo0317/ppocrv6-offline-ocr/releases ，资产包含：
  `ppocrv6-ocr-linux-x86_64-vX.Y.Z.tar.gz`、`ppocrv6-ocr-android-arm64-v8a-vX.Y.Z.tar.gz`、
  `ppocrv6-ocr-android-armeabi-v7a-vX.Y.Z.tar.gz`，以及各自的 `.sha256` 和汇总的 `SHA256SUMS.txt`；
  单文件 `ocr`（`ocr-android-arm64-v8a-vX.Y.Z`）由 `scripts/build_ocr_android.sh arm64-v8a` 另行构建后随 Release 上传；
- 也可在 Actions → Release → Run workflow 中填写已有的 tag 手动重跑/重发（会更新同一 Release 的资产）；
- 所有构建产物均经过测试后才发布：Linux 包解压到临时目录、切换工作目录且不设置 `LD_LIBRARY_PATH` 直接运行 CLI，校验 19 项输出；Android 包检查 `DT_NEEDED` 与 `0x4000` 页对齐。

### 本地复现发布包

```bash
# Linux：静态 OpenCV -> 静态库/CLI/测试 + 共享库 -> 打包
scripts/build_opencv_linux.sh /opt/opencv-linux-static
scripts/fetch_onnxruntime.sh 1.32.0 /opt/ort
scripts/build_linux.sh
PPOCRV6_LINUX_SHARED=1 scripts/build_linux.sh
scripts/package_linux.sh 1.2.3 release
# 产物：release/ppocrv6-ocr-linux-x86_64-v1.2.3.tar.gz（+ .sha256）

# Android：静态库/CLI、共享库 -> 打包（先准备 NDK、OpenCV、ORT，见上一节）
PPOCRV6_ANDROID_SHARED=1 scripts/build_android.sh arm64-v8a
scripts/package_android.sh arm64-v8a 1.2.3 release
# 产物：release/ppocrv6-ocr-android-arm64-v8a-v1.2.3.tar.gz（+ .sha256）
```

CI 会缓存 OpenCV 源码包与静态构建结果（key 含脚本哈希与 ABI），首次构建约 5–8 分钟，之后 Android/Linux 任务通常 1–2 分钟内完成。

## 验证

测试环境：5 核 CPU、1280×760 中文截图（`tests/sample_zh.png`，含标题、正文、表格、金额、页脚共 19 行文字）。

- **功能**：`tests/test_ocr.cpp` 校验 19 项文字全部返回、首行内容、"合计金额"/"Confidential" 存在、坐标不越界、置信度在 0~1、空白图返回 0 项、JSON 含 `text/score/box`。
- **性能**：单次 `run()` 约 **0.44 s**，CLI 端到端（含模型加载）约 **0.65 s**，与 RapidOCR 3.10.1 同配置的 0.41~0.45 s 持平。
- **单文件版 `ocr`（Android arm64-v8a）**：在 qemu-user（bionic linker64 + Android 7.0 系统库）下运行文件模式 `ocr tests/sample_zh.png /tmp/out.json`，19 项文字与桌面版参考输出**完全一致**，分数差 0、坐标差 0；ELF 仅 NEEDED `liblog/libdl/libm/libc`，16 KB 对齐，无任何额外 .so 或模型文件。守护进程模式在 qemu 下验证了 `HELLO ocr/1` → `PING/PONG` → `CAPTURE <图片>` 返回 `OK <单行 JSON>`、未知指令/图片不存在返回 `ERR`、对端断开后自动重连、空闲时收到 SIGTERM 退出。
- **规则自动点击（v1.4.0）**：host 单元测试 `test_auto_click.cpp` 覆盖规则 JSON 解析（含中文文本）、`exact/contains/prefix/regex`、`min_score` 阈值、规则顺序与最高分优先、四点中心计算（含倾斜框）、`{x}/{y}` 替换、非法配置拒绝与 `sh -c` 执行及退出码；qemu 下用 360×120 测试图（文本“2026”，置信度 1.000）以 `--source-image` 运行 `--rules`，命中“2026”并按中心点 `(217,56)` 执行 `sh -c` 点击命令、`max_tap=1` 后退出码 0。
- **与 RapidOCR 3.10.1（同权重、同后处理参数）逐项对照**：
  - 19/19 条文本完全一致；
  - 坐标最大偏差 1 px；
  - 多数置信度完全相同，个别因 1 px 裁剪差异相差 <0.01，最大 0.058（"金额(元)" 这类小字号短文本）。

### 与 RapidOCR 实现的差异（有意为之）

| 项 | RapidOCR | 本实现 | 说明 |
| --- | --- | --- | --- |
| DET 外扩 unclip | pyclipper（整数坐标取整） | 浮点精确外扩：`d = area·ratio/perimeter`，矩形四边各外扩 `d` | 数学等价，仅少了 pyclipper 低 1 位取整，框差 ≤1 px |
| DET 框分数 | 排序后 score 未跟随重排 | score 始终与框绑定 | RapidOCR 此处 score 是错位的；本实现修正 |
| 全局预处理 | 默认把图缩到 30~2000 px | 不做缩放 | 截图直接进 DET，DET 内部按短边 736 处理 |
| 方向分类 cls | 可选第三模型 | 不启用 | 按要求只用 DET + REC 两个权重；倒置 180° 文本不处理 |

## 已知限制

- 只做 DET + REC：**倒置 180° 的文本行不会自动翻转**（需要额外的方向分类模型）。
- 文字框按行分组阈值固定为 10 px（沿用 PaddleOCR 经验值），超大字号/超小字号下阅读顺序可能需微调。
- 检测阶段对 `min(高, 宽) < 736` 的图会放大到短边 736，极大截图不会被缩小；超大分辨率输入会带来线性增长的内存与耗时，必要时由调用方先缩放。
- 竖排、旋转文本依赖裁剪后的 90° 旋转与模型自身能力，未做专门的后处理。

## License

代码与模型文件按 Apache-2.0 分发，见 [`LICENSE`](LICENSE) 与 [`models/MODEL_SOURCES.md`](models/MODEL_SOURCES.md)。
