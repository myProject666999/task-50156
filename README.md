# textclean

高性能、零第三方运行时依赖的网页文本清洗组件。输入 `bytes` / `bytearray` /
`memoryview`（含非连续），输出清洗后的 `bytes`。

## 清洗语义（与 CPython 3.12 标准库逐字节一致）

等价于：

```python
unicodedata.normalize(
    "NFC",
    filter(data.decode("utf-8", errors="replace")),
).encode("utf-8")
```

其中 `filter`：

- 仅保留控制字符中的制表符 `\t`、换行 `\n`、回车 `\r`，删除其余 C0/C1 控制字符；
- 删除 U+200B、U+200C、U+200D（零宽空格/连字符）与 U+FEFF（BOM）；
- 非法 UTF-8 按 WHATWG/CPython 的 maximal-subpart 规则替换为 U+FFFD，
  非法字节产生 U+FFFD 的数量与位置与 `bytes.decode(..., errors="replace")` 完全一致；
- NFC 规范化使用与 CPython 3.12 自带 unicodedata 相同的 Unicode 15.0.0 数据，
  含全部规范分解/组合与 Hangul 算法。

运行时不依赖 ICU 或任何第三方库；NFC 数据表在构建期由 CPython 3.12 离线生成、
编译进原生扩展。

## 入口

```python
import textclean

textclean.clean(data)                              # 单条 -> bytes
textclean.clean_batch(items, workers=8)            # 批量 -> list[bytes]
ch = textclean.Chunker()                           # 分块（可 1 字节一块）
for piece in pieces:
    ch.feed(piece)
ch.finish()
cleaner = textclean.Cleaner(workers=4)             # 可多线程共享
textclean.clean_file(in_path, out_path, workers=8) # 原子文件清洗
```

- 单条/批量/分块三个入口结果逐字节一致；
- `Chunker` 支持任意切分，包括落在多字节字符或组合序列中间；
- `clean_file` 采用临时文件 + fsync + 原子 rename，崩溃时输出路径要么不存在、
  要么是完整正确结果；并行度 1..16 与重复运行的输出逐字节相同。

## 构建

需要 CPython >= 3.12 的开发头文件与 C11 编译器（gcc/clang）。

```bash
# 1) （可选，仅当 build_data/nfc_tables.c 需要随 Unicode 版本重新生成时）
python tools/gen_tables.py        # 用 CPython 3.12 重新生成数据表

# 2) 构建原生扩展
python setup.py build_ext --inplace
```

## 正确性验证

- `tools/reference.py`：纯 Python 参考实现（直接调用 3.12 标准库）。
- `tools/gen_vectors.py`：离线生成海量测试向量（全码点单字符、码点两两组合、
  随机与构造的非法字节、Hangul、百万级组合记号等）。
- `tests/c_engine_test.c`：对 2673 万条向量做整条校验，并对 1.57 亿次分块
  切分校验，全部与参考实现逐字节一致。
- `tests/test_textclean.py` / `tests/test_file_concurrency.py`：Python 入口、
  并发隔离、文件原子性与确定性。

## 性能

见 `bench/bench.py`（吞吐、p99 延迟、并行加速、内存峰值、规模稳定性）与
`tests/quick_bench.c`、`tests/reorder_bench.c`（原生引擎微基准）。
