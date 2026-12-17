# feature-inventory（自动生成，请勿手工编辑）

- Generated at: 2026-12-10T15:43:38+08:00
- Project root: `msp/sample/flex_vision` (relative to the code repository root)
- Regenerate: `bash scripts/factgen.sh`

> 判读规则：
> - **implemented**：有定义且在场景/ main.c 里有调用点，可以复用。
> - **implemented-unused**：有定义但当前没有调用点，复用前先确认入口。
> - **declared-only**：只有头文件声明、没有实现，**不能当作现有能力**。
> - **struct-only**：只有结构体定义、没有 .c 使用，通常是预留设计。

## 1. media_front_ppl 声明的函数

| 状态 | 数量 |
|---|---:|
| implemented | 0 |
| implemented-unused | 0 |
| declared-only | 0 |

### 1.1 declared-only（头文件有、实现没有）

（无）

### 1.2 implemented-unused（有实现、无调用点）

（无）

### 1.3 implemented（可复用）

| 符号 | 实现文件 | 引用次数 |
|---|---|---:|

## 2. 只出现在头文件里的配置结构体

| 结构体 | 头文件 |
|---|---|
| `MEDIA_CMD_CTX_S` | media_cmd.h |
| `MEDIA_THREAD_CTX_S` | media_thread_base.h |

## 3. 运行时命令

```text
capjpeg dumpjpeg help quit status switch_hdr switch_res switch_rot
```

## 4. SDK 特性 API 索引（按客户意图关键词）

> `HAL 已封装` 只表示 sdk_hal/common 里出现过同名标识符；
> 是否满足当前场景的配置/流程，仍需读头文件和 sample 确认。

| 关键词 | 命中行数 | HAL 已封装行数 | 示例（header:line:identifier） |
|---|---:|---:|---|
| `trigger` | 0 | 0 | — |
| `flash` | 0 | 0 | — |
| `strobe` | 0 | 0 | — |
| `shutter` | 0 | 0 | — |
| `snapshot` | 0 | 0 | — |
| `capture` | 0 | 0 | — |
| `zoom` | 0 | 0 | — |
| `crop` | 0 | 0 | — |
| `blend` | 0 | 0 | — |
| `stitch` | 0 | 0 | — |
| `record` | 0 | 0 | — |
| `osd` | 0 | 0 | — |
| `ldc` | 0 | 0 | — |
| `rotate` | 0 | 0 | — |
| `pip` | 0 | 0 | — |

## 5. 使用建议

1. 需求涉及某个关键词时，先在本文件第 4 节找到头文件和标识符，再到 `msp/sample/` 找调用样例。
2. 第 1.1 节的符号一律不能当作“现有能力”；需要实现时按 `hal_add` 或 L3 扩展处理。
3. 第 2 节的结构体只能说明“设计里考虑过”，不代表流程已打通。

