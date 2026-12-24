# JPGPACK / JPGRESTORE

把任意文件装进一个**真正可识别的 JPEG 图片**里，上传阿里云盘分享；接收方下载后再还原成原文件。

- `jpgpack.exe`：源文件 → `.jpg` 容器
- `jpgrestore.exe`：`.jpg` 容器 → 原始文件

适合网盘只允许分享 `jpg`、`png`、`mpg` 等媒体格式的场景。程序**不调用阿里云盘 API**，不负责上传；它只负责生成或还原文件。请遵守阿里云盘服务条款，仅分享你有权分享的内容。

> 这不是加密，也不是压缩。原始数据原样放在 JPEG 结束标记之后，能拿到文件的人都可以用 `jpgrestore` 还原。需要保密时先把文件加密（例如 7-Zip AES）再打包。

![JPGPACK 封面预览](docs/cover-preview.jpg)

---

## 1. 快速开始

Windows 10/11 x64 可直接使用 `bin\` 下的静态编译版本，不需要安装编译器或运行库。

### 打包

```powershell
# 默认输出：video.mkv.jpg（默认带 SHA-256）
.\bin\jpgpack.exe "D:\data\video.mkv"

# 指定输出文件名
.\bin\jpgpack.exe "D:\data\video.mkv" -o "D:\data\分享.jpg"

# 输出已存在时覆盖
.\bin\jpgpack.exe "D:\data\video.mkv" -o "D:\data\分享.jpg" --force

# 批量：递归打包整个目录，每个文件在它旁边生成 <原文件名>.jpg
.\bin\jpgpack.exe "D:\data\videos"

# 批量：一次传多个文件，输出到指定目录（目录不存在会自动创建，保持子目录结构）
.\bin\jpgpack.exe -o "D:\packed" "D:\a.mkv" "D:\b.zip" "D:\more"

# 刚好两个文件也要批量打包时，用 -o 指定输出目录
.\bin\jpgpack.exe -o "D:\packed" "D:\a.mkv" "D:\b.mkv"
```

上传 `分享.jpg` 到阿里云盘即可。文件同时是合法 JPEG：打开预览会看到一张“JPGPACK”封面图，而原文件的字节保存在封面之后。

### 还原

```powershell
# 在项目根目录执行；不指定输出时，按容器中保存的原文件名写到“当前目录”
.\bin\jpgrestore.exe "D:\download\分享.jpg"

# 指定输出路径（自动检查 SHA-256）
.\bin\jpgrestore.exe "D:\download\分享.jpg" -o "D:\receive\video.mkv"

# 目标已存在时覆盖；只有完整校验成功后才会替换目标
.\bin\jpgrestore.exe "D:\download\分享.jpg" -o "D:\receive\video.mkv" --force

# 如果要先进入接收目录，请使用工具的实际路径
Push-Location D:\receive
& "C:\tools\jpgpack\bin\jpgrestore.exe" "D:\download\分享.jpg"
Pop-Location

# 批量：还原目录内所有 .jpg/.jpeg 容器，保持子目录结构
.\bin\jpgrestore.exe -o "D:\receive" "D:\download"

# 批量：一次传多个容器
.\bin\jpgrestore.exe -o "D:\receive" "D:\download\a.jpg" "D:\download\b.jpg"
```

> 批量模式下如果不指定 `-o`，`jpgrestore` 会把文件按容器中保存的原名写到**当前目录**（目录参数会保留相对子目录结构）。批量输入默认按 CPU 核心数并行处理，所有文件共用**一行整体进度**；`-j <n>` 可以指定并行数，`-j 1` 为串行。某个文件失败不会中断其余文件，失败项会集中列在末尾，最终退出码为 `1`。

接收方需要同一个 `jpgrestore.exe`。请下载**原始文件**，不要用图片编辑器打开后另存，也不要让云服务“压缩/优化图片”，否则 JPEG 结束标记之后的数据可能被丢弃。

---

## 2. 为什么能在阿里云盘作为 JPG 分享

打包结果以一张完整、合法的 JPEG 开头：

```
FF D8 ... JPEG 图像数据 ... FF D9 | 原始文件字节 | 原文件名(UTF-8) | 96 字节页脚
                                   ^
                                   JPEG 的 EOI 结束标记
```

- 体积只有约 21 KB 的封面 JPEG 本身可以用 Pillow、Windows 照片、浏览器等正常解码。
- 原始数据紧跟在 EOI 之后；JPEG 解码器读完 EOI 就会停止，因此图片预览正常。
- 文件扩展名默认就是 `.jpg`，内容也以 JPEG 的 `FF D8` 开头，常见的图片识别逻辑会把它当作 JPG。
- 页脚保存原文件大小、数据偏移、原文件名和 SHA-256，`jpgrestore` 无需扫描整个文件，直接跳到数据位置。

如果某个服务不只是“识别格式”，而是会**解码后重新编码图片**或截断 EOI 之后的数据，那么原文件数据就会丢失。这是本方案的前提：上传和下载必须保持文件字节不变。建议先用小文件验证目标服务的行为，再分享大文件。

---

## 3. 大文件支持（> 20 GB）

设计上没有 4 GB 或 20 GB 的限制：

- **流式复制**：固定使用 4 MiB 缓冲区，任何大小的文件都只占几 MiB 内存；不会把整个文件读入内存。
- **64 位偏移/长度**：Windows 使用 `GetFileSizeEx`、`SetFilePointerEx`、`ReadFile` / `WriteFile`；Linux/macOS 使用 `_FILE_OFFSET_BITS=64`。可处理超过 4 GiB 的文件；上限取决于平台/文件系统（常见 NTFS/exFAT 远高于 20 GB）。
- **SHA-256 流式计算**：大文件边读边算，不需要二次扫描，不需要把哈希数据放进内存。
- **原子输出**：先写到同一目录的临时文件，成功后原子改名。磁盘满、校验失败或进程中途失败时，目标文件不会被半成品覆盖。
- **大文件进度**：交互式终端下默认显示速度/进度；重定向到日志时可用 `--progress` 强制显示。
- **不预分配整文件**：不需要连续大块内存；建议使用 NTFS/exFAT，并预留至少“原始文件 + 打包文件”的磁盘空间。

### 实际测试

`tests/roundtrip_test.py` 包含可选的大文件测试：

```powershell
# 会创建 21 GiB 源文件，打包、还原并比较 SHA-256；需要约 3 倍容量的空间
python tests\roundtrip_test.py --work-dir tests\testtmp --huge-gib 21 --huge-dir B:\huge-test
```

测试过程是零填充的 21 GiB 源文件 → `jpgpack` → `jpgrestore` → 比较大小与 SHA-256。**本次交付已在 Windows 上完成 21 GiB 的完整往返测试**（测试结果见文末）。

> 注意：FAT32 单文件上限是 4 GiB，即使程序支持 64 位偏移也不能在 FAT32 上写出更大的 `.jpg`。请使用 NTFS/exFAT 等文件系统，并确认网盘账号的剩余容量、单文件上传限制和分享规则。

### 磁盘空间与中断

- 打包临时文件与最终文件在同一目录；打包完成后临时文件改名为最终文件。
- 还原时目标文件不会被提前截断。校验失败时，临时文件会被删除，原目标不受影响。
- 工具不实现断点续传；中途终止后重新运行即可（临时文件通常会被清理，极少数强制终止可能残留 `.jpgpack-tmp-*`，可手动删除）。

---

## 4. 命令行选项

### jpgpack

```
jpgpack [options] <source> [output.jpg]
jpgpack [options] -o <output.jpg> <source>
jpgpack [options] -o <output-dir> <source>...
jpgpack [options] <source>...
```

`<source>` 可以是文件或目录。目录会递归扫描，里面的每个文件单独打包；也支持一次传多个文件参数。批量时（多个输入或目录输入）：

- 不指定 `-o`：每个输出写到源文件旁边，文件名为 `<原文件名>.jpg`。
- 指定 `-o <目录>`：输出到该目录（不存在会自动创建），目录输入会保持相对子目录结构。
- 目录扫描会跳过已经是 JPGPACK 容器的文件，避免重复打包上次生成的 `.jpg`；显式传入的文件不受此影响。
- 批量文件默认并行处理（默认并行数 = CPU 核心数，最多 32），并共用一行整体进度；`-j 1` 可改为串行。每个工作线程使用约 4 MiB 复制缓冲区，`-j N` 大约额外占用 `4 MiB × N` 内存。
- 某个文件失败不会中断其余文件；失败项集中在末尾输出，最终退出码为 `1`。
- 恰好两个**普通文件**且没有 `-o` 时，为兼容旧用法，第二个参数仍视为输出路径；要用批量方式打包两个文件，请加 `-o <目录>`。

| 选项 | 说明 |
|---|---|
| `-o`, `--output <path>` | 输出路径；批量模式下为输出目录（默认 `<source>.jpg`） |
| `-f`, `--force` | 覆盖已存在的输出文件 |
| `-j`, `--jobs <n>` | 并行处理的文件数（默认 CPU 核心数，`1` 为串行） |
| `--no-hash` | 不嵌入 SHA-256（更快，但无法做完整性校验） |
| `--progress` | 即使标准错误不是终端也显示进度 |
| `--no-progress` | 不显示进度 |
| `-q`, `--quiet` | 不显示进度和成功摘要（错误和警告仍输出到标准错误） |
| `-h`, `--help` | 帮助 |
| `-V`, `--version` | 版本 |

如果输出路径不是 `.jpg` / `.jpeg` 结尾会给出警告；用于阿里云盘时请保持 `.jpg` 后缀。

### jpgrestore

```
jpgrestore [options] <packed.jpg> [output]
jpgrestore [options] -o <output> <packed.jpg>
jpgrestore [options] -o <output-dir> <packed.jpg>...
jpgrestore [options] <packed.jpg>...
```

`<packed.jpg>` 可以是单个文件或目录。目录会递归查找 `.jpg` / `.jpeg` 并逐个还原；也可以一次传多个容器。批量时：

- 不指定 `-o`：使用容器里保存的原文件名写到当前目录；目录输入会保留相对子目录结构。
- 指定 `-o <目录>`：写到该目录（不存在会自动创建），并保持输入目录的相对子目录结构。
- 批量输入默认并行处理并共用一行整体进度；`-j <n>` 指定并行数，`-j 1` 为串行。
- 某个容器损坏或失败不会中断其余文件；失败项集中在末尾输出，全部处理完后退出码为 `1`。
- 恰好两个**普通文件**且没有 `-o` 时，为兼容旧用法，第二个参数仍视为输出路径；要用批量方式还原两个容器，请加 `-o <目录>`。

| 选项 | 说明 |
|---|---|
| `-o`, `--output <path>` | 输出路径；批量模式下为输出目录；省略时使用容器里保存的原文件名，写到当前目录 |
| `-f`, `--force` | 允许覆盖已存在的目标；只有完整还原并校验通过后才替换 |
| `-j`, `--jobs <n>` | 并行处理的文件数（默认 CPU 核心数，`1` 为串行） |
| `--no-verify` | 跳过 SHA-256 校验，用于抢救已损坏的数据；会给出警告 |
| `--progress` | 强制显示进度 |
| `--no-progress` | 不显示进度 |
| `-q`, `--quiet` | 不显示进度和成功摘要 |
| `-h`, `--help` | 帮助 |
| `-V`, `--version` | 版本 |

退出码：`0` 成功；`1` 运行错误（校验失败、磁盘错误等）；`2` 命令行用法错误。

---

## 5. 完整性、安全与文件名

- 默认打包时计算源文件 SHA-256，存入容器页脚；还原时重新计算。**校验失败不会写出目标文件**（已存在的目标也不会被覆盖）。
- 页脚另含 CRC-32，用于快速发现页脚本身的损坏。
- 还原前检查 `JPEG SOI`、封面末尾的 `EOI`、页脚 magic、版本、长度关系和文件大小；截断、拼接或改坏的文件会被拒绝。
- 原文件名只保存**文件名本身**（不保存完整目录），UTF-8 编码，最大 32 KiB。
- 还原默认文件名会做安全校验：包含路径分隔符、控制字符、`..` 或 Windows 设备名（如 `CON`、`NUL`、`COM1`）的名称会被拒绝，并退回到 `<容器文件名>.restored`，不会发生目录穿越。
- 还原显式指定 `-o` 时，由用户自行决定输出路径。
- 文件不是加密容器；SHA-256 用于发现损坏，不是身份认证或防篡改签名。
- 不保存 NTFS 属性、ACL、修改时间等元数据，还原后只有文件内容和文件名。

---

## 6. 容器格式（版本 1）

便于审计或自行实现接收端。

```
[封面 JPEG: 以 FF D8 开头，以紧邻数据区的 FF D9 结束]
[原始文件: payload_size 字节，原样复制]
[原文件名: name_len 字节，UTF-8]
[页脚: 96 字节]
```

### 页脚布局（小端序）

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 16 | magic：`"ALIJPACK\r\n\x1A\n"` 后跟 4 个 `0x00` |
| 16 | 2 | 版本号，当前为 1 |
| 18 | 2 | 标志位：bit 0 = 页脚包含 SHA-256 |
| 20 | 4 | 文件名长度（字节） |
| 24 | 8 | payload 长度 |
| 32 | 8 | payload 在文件中的绝对偏移 |
| 40 | 32 | SHA-256（无哈希时全 0） |
| 72 | 4 | 页脚前 72 字节的 CRC-32（IEEE） |
| 76 | 20 | 保留，必须为 0 |

文件必须严格满足：

```
payload_offset + payload_size + name_len + 96 == file_size
```

当前封面 JPEG 为 21,325 字节；页脚固定 96 字节；总开销约 21 KB + 文件名长度。封面图在 `src/jpeg_stub.hpp` 中由 `tools/generate_placeholder.py` 生成，可通过该脚本重新生成。

---

## 7. 编译

### 已有 Windows 二进制

`bin\jpgpack.exe` 和 `bin\jpgrestore.exe` 为 MinGW-w64 静态编译的 x64 版本（不依赖 MinGW 运行库）。直接运行即可。

### Windows + MinGW-w64

把 `g++.exe` 所在目录加入 `PATH`（或设置环境变量 `CXX` 指向编译器），然后：

```bat
build.bat
```

脚本会生成 `bin\jpgpack.exe` 和 `bin\jpgrestore.exe`。当前验证版本：GCC 16.2.0（x86_64-w64-mingw32，UCRT）。

### CMake（MSVC / MinGW / Linux / macOS）

```powershell
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

MSVC 会自动使用 `wmain` 和 Unicode 命令行；MinGW 通过 `-municode -static` 链接。

### Linux / macOS

```bash
bash build.sh
```

默认使用 `g++`（可用 `CXX=clang++` 覆盖）。需要用 `wmain` 的 Windows 入口只在 Windows 编译。

---

## 8. 测试

```powershell
python tests\roundtrip_test.py --work-dir tests\testtmp
```

可选依赖 Pillow 只用于确认封面可被真实 JPEG 解码器打开；没有 Pillow 时跳过该检查。

测试覆盖：

- 空文件、二进制文件、UTF-8 中文文件名往返
- SHA-256 标准测试向量（空串、`"abc"`）
- 默认还原文件名（当前目录）
- 损坏 payload / 页脚的拒绝、`--force` 不破坏已有目标、`--no-verify` 行为
- `--no-hash` 模式
- 已存在输出保护、源文件与输出相同保护、普通 JPEG 误识别、恶意文件名目录穿越防护
- 批量模式：目录递归打包/还原、输出目录与子目录结构镜像、多文件参数、重复运行时跳过已生成的容器、并行处理、共用一行进度、单个坏文件不中断批量

大文件可选测试：

```powershell
python tests\roundtrip_test.py --work-dir tests\testtmp --huge-gib 21 --huge-dir B:\huge-test
```

---

## 9. 局限与注意事项

1. **网盘可能重写图片**。如果服务对图片做转码、压缩或剥离尾部数据，容器会失效。必须先下载原文件验证。
2. **单文件大小限制**。FAT32 单文件 4 GiB 上限；部分网盘对单个文件、图片或分享链接有额外限制，即使文件系统允许。
3. **不压缩**。打包文件约等于原文件大小 + 21 KB；大文件不会变小。
4. **不是加密**。数据以明文形式存在，只是附加在 JPEG 之后。
5. **目录是逐个文件处理的，不会自动归档**。传目录或多文件时每个文件各自生成一个 `.jpg`，接收方还原后仍是分散的文件。打包时输出在源文件旁，目录结构天然保留；批量还原时按容器所在目录的相对路径镜像（指定 `-o` 则镜像到该输出目录），空目录不会保留。需要单文件分发时，请先用 ZIP/7z 归档再对归档打包。
6. **不保存时间戳**。原文件修改时间等元数据不会恢复。
7. **不要把容器当普通图片编辑**。任何图片编辑器的“打开 → 另存”都会丢弃 EOI 之后的 payload。
8. **跨平台域名安全**。在 POSIX 上打包的含 `:`、`*` 等 Windows 非法字符的文件名，在 Windows 上默认还原会回退到安全文件名；可用 `-o` 指定任意本地名称。

---

## 10. 本次交付测试结果

- 普通往返测试：全部通过（空文件、二进制、中文文件名、默认文件名、损坏检测、无哈希、安全防护）。
- 大文件测试：**21 GiB 完整打包并还原，SHA-256 一致**（Windows x64）。
- 封面图片：480 × 270，Pillow 可正常 `verify()` 与解码；容器仍以 `FF D8` 开头。
- SHA-256 实现：空文件与 `"abc"` 的标准测试向量均匹配。

可用以下命令再次确认：

```powershell
.\bin\jpgpack.exe --version
.\bin\jpgrestore.exe --version
```
