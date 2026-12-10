# textclean — 高性能网页文本清洗组件

## 目标

给上层业务系统直接引用的清洗组件，运行时只依赖 CPython 3.12+ 运行时本身，
不依赖 ICU 等任何第三方库。

## 清洗语义（与参考环境 CPython 3.12 标准库逐字节一致）

输入：`bytes` / `bytearray` / 非连续 `memoryview`。输出：`bytes`。

处理流水线（参考实现见 `tools/reference.py`）：

1. **UTF-8 宽松解码**：`data.decode("utf-8", errors="replace")`。
   非法字节按 WHATWG/Unicode maximal subpart 规则替换为 U+FFFD
   （CPython 内置解码器行为，非法的前导/连续字节各自产生一个 U+FFFD；
   代理区编码、过长编码、超出 U+10FFFF 的编码均为非法）。
2. **过滤**：删除
   - 除 `\t`(U+0009)、`\n`(U+000A)、`\r`(U+000D) 外的所有 Cc 控制字符
     （含 U+0000）；
   - U+200B、U+200C、U+200D（ZWSP/ZWNJ/ZWJ）；
   - U+FEFF（BOM）。
   保留 `\t \n \r`。
3. **NFC 规范化**：`unicodedata.normalize("NFC", s)`，Unicode 15.0.0
   （CPython 3.12 自带 unicodedata 版本）。
4. **UTF-8 编码**输出，保证合法 UTF-8、NFC 形式。

过滤在 NFC 之前（被删字符不参与组合），与参考实现完全一致。

## 入口

- `clean(data) -> bytes`：单条。
- `clean_batch(iterable, workers=0) -> list[bytes]`：整批；每条结果与单条一致。
- `Chunker`：分块入口，同一条文本任意分块（可小到 1 字节、可落在多字节
  字符/组合序列中间）依次喂入，`finish()` 返回的结果与整条一致。
- `Cleaner(workers=...)`：可被多线程共享的对象。
- `clean_file(in_path, out_path, workers=...)`：文件入口，临时文件 +
  fsync + 原子 rename；异常退出时输出路径要么不存在要么是完整正确结果；
  并行度 1..16 输出逐字节相同，重复运行输出相同。

## 性能指标（验收）

- 中英文混合网页正文，单线程 ≥ 300 MB/s；
- 纯需重排序的组合字符恶意文本，单线程 ≥ 100 MB/s；
- 8 线程批量 1 万条，相对单线程加速比 ≥ 6；
- 1 GB 单条，内存峰值 ≤ 3 倍输入；10MB/100MB/1GB 每字节耗时相差 ≤ 1.3×；
- 几十字符短文本逐条调用，p99 端到端 ≤ 3 µs；
- 分块入口吞吐 ≥ 整条入口的一半。
