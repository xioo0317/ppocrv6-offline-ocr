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
models/                      # 两个 ONNX 权重 + ppocrv6_dict.txt + MODEL_SOURCES.md
scripts/download_models.sh   # 下载并校验模型
scripts/fetch_onnxruntime.sh # 下载 ONNX Runtime C++ 预编译包
tests/sample_zh.png          # 测试截图
tests/test_ocr.cpp           # 回归测试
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

### 单文件可执行程序 `maia`（Android arm64-v8a）

一个**不依赖任何额外文件**的可执行程序：ONNX Runtime（静态编译）、OpenCV、C++ 运行库、PP-OCRv6_small 的 DET/REC 两个 ONNX 权重和字符字典全部被链接/内嵌进同一个 ELF。运行时只需要系统自带的 `libc.so / libm.so / libdl.so / liblog.so`，不需要 `libonnxruntime.so`、`libc++_shared.so` 和 `models/` 目录。

**默认行为（无参数）**：程序启动后用 `/system/bin/screencap -p` 截取当前屏幕（采集层直接截图一张），跑完整的 DET → 裁剪 → REC → 合并流程，然后把 JSON 结果写入 **`/sdcard/ocr_result.json`**；正常时不向标准输出打印任何内容（也没有 `--help` 帮助文本），失败时向 stderr 打印一行并以非 0 退出。

```bash
adb push maia /data/local/tmp/maia
adb shell chmod +x /data/local/tmp/maia
adb shell /data/local/tmp/maia
adb shell cat /sdcard/ocr_result.json
```

为便于调试，也支持两个可选的位置参数（不打印帮助）：`maia [截图路径] [输出路径]`，例如 `maia /sdcard/shot.png /sdcard/out.json`。

构建步骤（一次性）：

```bash
scripts/build_opencv_android.sh arm64-v8a                 # OpenCV 静态库（已有可跳过）
scripts/build_ort_android_static.sh 1.32.0                # 从源码编译 ORT 静态库并收集 103 个 .a
scripts/build_maia_android.sh arm64-v8a                   # 交叉编译并链接成单个 maia
# 产物：build-maia-android-arm64-v8a/maia（已 strip，约 58 MB，16 KB 页对齐）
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

说明：后续若通过 root 绘制 ImGui 调试，可直接复用 `src/maia_main.cpp` 里的截图/推理/写文件流程，本次未加 ImGui 相关代码。全部静态链接后单文件体积约 58 MB（模型 30 MB 内嵌其中）；静态 ORT 需要保留 contrib 算子（`FusedConv` 的 `GetFusedActivationAttr` 被 fp16 卷积内核引用）。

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
- **单文件版 `maia`（Android arm64-v8a）**：在 qemu-user（bionic linker64 + Android 7.0 系统库）下运行 `maia tests/sample_zh.png /tmp/out.json`，19 项文字与桌面版参考输出**完全一致**，分数差 0、坐标差 0；ELF 仅 NEEDED `liblog/libdl/libm/libc`，16 KB 对齐，无任何额外 .so 或模型文件。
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
