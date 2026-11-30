# 自由格式（Free-Format）MP3 帧扫描与同步锁定诊断

> 范围：`minimp3.h`（帧定位/解码）与 `minimp3_ex.h`（detect/iterate/stream 封装）。
> 本文只做诊断与判据推导，不修改任何解码源码。所有结论均附带可复算的字节位置关系，
> 复现实验位于 `probe/`（见文末）。
> 关键代码引用使用 `文件:行号`。

---

## 0. 结论速览

1. 自由格式帧头的码率索引为 0（`HDR_IS_FREE_FORMAT`，`minimp3.h:64`），**帧头本身不携带帧长**。
   帧长只能通过在码流中找到"第 1、2、3 个相互匹配的同步头"之间的字节间距反推出来，
   并缓存到 `free_format_bytes`（`minimp3.h:1769`）。
2. 首次锁定至少需要覆盖 **三个同步头再加 1 个字节**。在无填充、帧基长为 `k` 时，
   最小可锁定缓冲长度精确等于 **`2k+5`**（实测两个向量均如此：k=391→787，k=864→1733）。
3. 锁定之后，后续帧按 `frame_bytes = free_format_bytes + padding` 推进，
   并由 `mp3dec_decode_frame` 开头的"快速路径"（`minimp3.h:1810-1817`）复用，不再全量重扫；
   一旦预测偏移处的头不再匹配，快速路径自我否决，回退到全量 `mp3d_find_frame` 重新锁定。
4. **单次扫描对调用方的保证是有严格边界的**：内部其实能区分"输入不足"与"已消耗非音频数据"，
   但 `mp3dec_decode_frame` 在失败路径把两者合并成同一个 `frame_bytes>0 / samples=0` 信号，
   导致流式接入方无法判断该"等待更多数据"还是"丢弃垃圾"。实测固定分块 ≤768 字节喂入一个
   68 帧的自由格式文件时，**整文件被当成垃圾静默丢弃，0 帧解码**；分块 ≥1024 字节时 68 帧全部解码。
5. "何时已有可解帧"有明确的字节条件：定位到帧（`frame_size>0`）与该帧可解是两件事；
   非自由格式在"单头 + 缓冲恰好等于整帧"时即可解，自由格式必须先完成三帧锁定。
6. 改进判据（第 6 节）在不改变任何成功解码与垃圾跳过结果的前提下，仅把"纯输入不足"
   从"可消耗"中剥离出来，返回 `frame_bytes==0`，从而让流式方可以安全地累积等待。

---

## 1. 代码路径与状态变量

| 角色 | 位置 | 说明 |
|---|---|---|
| 帧头有效性 | `hdr_valid` `minimp3.h:264-271` | 要求同步字、layer≠0、bitrate 索引≠15、采样率索引≠3 |
| 相邻头一致性 | `hdr_compare` `minimp3.h:273-279` | 屏蔽填充位/CRC 位/私有位/emphasis 低位，要求 layer、采样率、自由格式属性一致 |
| 帧长（不含填充槽） | `hdr_frame_bytes` `minimp3.h:316-324` | 码率索引 0 时算出 0，回退返回 `free_format_size` |
| 填充槽 | `hdr_padding` `minimp3.h:326-329` | Layer I 为 4 字节，其余 1 字节 |
| 多帧验证 | `mp3d_match_frame` `minimp3.h:1713-1731` | 按计算帧长连续走最多 `MAX_FRAME_SYNC_MATCHES=10` 个头 |
| 全量定位 | `mp3d_find_frame` `minimp3.h:1747-1784` | 自由格式三帧反推 + 调 `mp3d_match_frame` |
| 单帧解码入口 | `mp3dec_decode_frame` `minimp3.h:1802-1896` | 快速路径复用 / 回退全量重扫 / 实际解码 |
| 持久状态 | `mp3dec_t` `minimp3.h:22-27` | `header[4]`、`free_format_bytes`、reservoir 等 |

常量：`MAX_FREE_FORMAT_FRAME_SIZE = 2304`（`minimp3.h:49`），自由格式反推时的搜索上界。

---

## 2. 首次帧长锁定、后续复用与失步判定

### 2.1 为什么自由格式必须"看后面"

普通帧的帧长由码率索引直接计算（`hdr_frame_bytes`，`minimp3.h:318`）：

```
frame_bytes = frame_samples * bitrate_kbps * 125 / sample_rate_hz
```

自由格式码率索引为 0，上式结果为 0，于是 `hdr_frame_bytes` 回退返回入参 `free_format_size`
（`minimp3.h:323`）。在首次锁定前该入参也是 0，因此**第一个自由格式头无法独立给出帧长**，
只能在码流里向后找间距规律。

### 2.2 首次锁定的字节关系（`mp3d_find_frame`，`minimp3.h:1759-1771`）

设第一个候选头位于绝对偏移 `i`，其填充为 `p0 = hdr_padding(hdr_i)`。代码令 `k` 从 4 开始
逐字节试探（`minimp3.h:1759`），在 `mp3+i+k` 处寻找与第 1 个头匹配的第 2 个头：

```
fb     = k - p0                       // 反推出的"不含填充"帧基长（minimp3.h:1763）
nextfb = fb + hdr_padding(hdr_{i+k})  // 第 2 帧含其自身填充的跨度（minimp3.h:1764）
```

随后要求第 3 个头出现在 `i + k + nextfb`，并且也与第 1 个头匹配（`minimp3.h:1765`）。
三个头同时成立才接受：

```
frame_and_padding = k      // 第 1 帧实际占用（含其填充 p0）   minimp3.h:1767
frame_bytes       = fb     // 不含填充的基长                  minimp3.h:1768
*free_format_bytes = fb    // 缓存，供后续所有帧复用           minimp3.h:1769
```

**几何含义（无填充最简情形 p0=p1=0，此时 k=fb=nextfb）：**

```
偏移:  i            i+k              i+2k             i+2k+4
       |<- 头1(4) ->|<-- 帧1载荷 -- >|<- 头2(4) ->|...|<- 头3(4) ->|
        \________ k=fb _____________/\____ k=fb ___/
```

进入该分支的两个边界条件（`minimp3.h:1759` 与 `1765`）：

- 搜索循环条件 `i + 2*k < mp3_bytes - HDR_SIZE`，即要求 `i+2k+4 <= mp3_bytes`；
- 第 3 头校验要求 `i + k + nextfb + HDR_SIZE <= mp3_bytes` 不成立时 `continue`，
  即必须能在 `i+2k` 处读到完整 4 字节头。

因此**无填充时，要在 `i=0` 锁定，缓冲长度 `L` 必须满足 `L >= 2k + 4`（放下第 3 个头），
且搜索循环还要求能再向后看 1 个字节，实测临界为 `L = 2k+5`**。

实测（`probe/probe7`、`probe/probe2`）：

| 向量 | 反推 k（字节） | 临界长度实测 | 理论 `2k+5` |
|---|---|---|---|
| `l3-he_free.bit`（MPEG1 L3, 44.1k） | 391 | L=786 失败，**L=787 锁定** | 787 |
| `l2-nonstandard-free_format.bit`（MPEG2 L2, 32k） | 864 | L=1732 失败，**L=1733 锁定** | 1733 |

合成无填充流（k=300）同样在 `2k+5=605` 处首次锁定，`2k+4=604` 失败（`probe/probe2` 第 5 组）。

带填充时临界随第 2 帧填充平移：合成"帧 1 带 1 字节填充"序列，三个头位于 0 / 300 / 601，
第 3 头需要 4 字节，临界长度恰为 `605 = p2 + 4`（`probe/probe2` 第 6 组），与 `1765` 行的
`i+k+nextfb+HDR_SIZE` 完全对应。

### 2.3 填充字节如何影响文件消耗范围

- 帧的**对外消耗**统一是"基长 + 本帧填充槽"：`frame_and_padding = frame_bytes + hdr_padding`
  （`minimp3.h:1755`、`1812`）。Layer I 填充槽 4 字节，Layer II/III 为 1 字节（`minimp3.h:328`）。
- 填充位在 `hdr[2]` 的 bit1（`HDR_TEST_PADDING`，`minimp3.h:66`），**允许逐帧变化**。
  `hdr_compare` 用 `((h1[1]^h2[1]) & 0xFE)==0`（`minimp3.h:276`）等掩码比较，
  实测填充位、CRC 位、私有位、emphasis 低位翻转都仍判为匹配（`probe` 的 `[cmp]` 组）。
  因此一串"填充/不填充交替"的帧仍被视为同一条流，只是每帧跨度在 `k` 与 `k+1` 间交替。
- 实测 `l3-he_free.bit` 真实头位置为 `0(pad=0) 391(pad=1) 783(pad=1) 1175(pad=1) …`
  （`probe/probe7`）：第 1 帧占 391，其后每帧占 392，基长 `free_format_bytes` 始终是 391。
  68 帧累计 `391 + 67×392 = 26645`，恰为文件大小，全流零剩余（`probe` 的 `[stream]` 组）。
- 反推时用的是**第 1 帧自己的填充** `p0` 来还原基长（`fb = k - p0`），
  再用第 2 帧自己的填充算 `nextfb`，所以即便相邻帧填充不同，第 3 头的预测位置仍然正确。

### 2.4 相似同步头（look-alike）的作用与风险

音频载荷里会偶然出现形如 `0xFFFx` 的字节序列。`l3-he_free.bit` 内 `hdr_valid` 命中 348 次，
但只有 68 个是真帧头，其余 348−68 个是载荷里的假同步字（如偏移 43 的 `ff fe 11 8d`）。

两道防线：

1. `hdr_compare` 只放过 layer/采样率/自由格式属性一致的头，载荷里随机头的这些字段几乎必然不同；
2. 即便单个候选头通过，`mp3d_match_frame`（`minimp3.h:1713`）还要按计算帧长连续走，
   每一步都要在预测偏移看到匹配头，最多校验 10 个（`MAX_FRAME_SYNC_MATCHES`），任一处不符即整体否决。

风险边界（实测，`probe/probe2` 第 1 组）：当扫描起点本身落在一个假头上、且其后的数据恰好也
按该假头"自洽"时，假头可能被当成新同步（输出 `accepted as new sync`）。这正是 README 要求
"输入缓冲尽量容纳约 10 个连续帧（~16KB）"的原因——缓冲越大，偶然自洽的概率越低。
另一个退化情形：合成"每 4 字节一个相同自由格式头"的串，`mp3d_find_frame` 会锁定 k=4
（`probe` 的 `[synth]` 组 case C），因为结构上完全自洽；这类输入在真实音频中不会持续出现，
但说明匹配机制验证的是"结构自洽"而非"音频语义合法"。

### 2.5 锁定后的复用与失步判定

快速路径（`minimp3.h:1810-1817`）仅当同时满足：

- 上一帧已建立 `dec->header[0]==0xFF`；
- 新缓冲第 1 个头与缓存头 `hdr_compare` 匹配；

才直接用缓存的 `free_format_bytes` 算 `frame_size`，并做一次自我校验（`minimp3.h:1813`）：

```
若 frame_size != mp3_bytes 且
   (frame_size+4 > mp3_bytes 或 偏移 frame_size 处的头不匹配)
则 frame_size = 0  → 否决快速路径
```

否决后 `minimp3.h:1820` 先 `memset(dec,0,…)` 清空状态，再走全量 `mp3d_find_frame` 重新锁定。
实测（`probe/probe2` 第 3 组）：

- 用"匹配头 + 2048 字节零"构造缓冲：快速路径在预测偏移看不到匹配头，自我否决，回退全量重扫，
  返回 `frame_bytes=2048, samples=0`，**没有**错误地按 391 字节解码；
- 真实连续缓冲则快速路径命中，第二帧直接返回 392 字节、1152 样本。

失步恢复实测（`probe/probe2` 第 4 组）：人为抹掉第 4 帧同步字后，解码器借助缓冲中后续仍自洽的
头继续推进，`frame_offset` 重新落在后续真头上，不发生卡死；这依赖缓冲里还有足够多的后续头可供重扫。

---

## 3. 单次扫描到底能向流式接入方保证什么

### 3.1 `mp3d_find_frame` 内部其实有三态

记返回偏移 `off`、`*ptr_frame_bytes = fs`、缓冲长度 `N`：

| 情形 | 返回特征 | 字节含义 | 实测 |
|---|---|---|---|
| A. 锁定成功 | `fs>0` | `off` 为帧头偏移，`fs` 为该帧含填充的消耗长度 | L≥787 时 off=0,fs=391 |
| B. 纯输入不足 | `fs=0 且 off==N` | 走到缓冲末尾都未证伪/证实，**没有任何字节被判定为可跳过** | L=200/512/700/786 时 off 都等于 L |
| C. 跳过前缀垃圾后仍不足 | `fs=0 且 off<N` | `[0,off)` 已被当作非音频消耗，剩余仍不足 | 23 字节垃圾+600 字节前缀：off=23 |

关键：**B 与 C 在 `mp3d_find_frame` 层面是可区分的**（比较 `off` 与 `N` 即可），
因为只有当某个候选头被后续不匹配头"证伪"时扫描器才会前移并消耗字节；
单纯因为缓冲太短而走到末尾，返回的 `off` 必然等于 `N`（`minimp3.h:1750` 的循环上界
`i < mp3_bytes - HDR_SIZE` 与 `1783` 的 `return mp3_bytes`）。

### 3.2 但 `mp3dec_decode_frame` 把 B 与 C 合并成了同一个信号

失败路径（`minimp3.h:1822-1826`）：

```c
if (!frame_size || i + frame_size > mp3_bytes) {
    info->frame_bytes = i;   // i 来自 mp3d_find_frame
    return 0;
}
```

当纯不足（情形 B）时 `i==mp3_bytes`，于是返回 `frame_bytes = mp3_bytes, samples = 0`。
这与"整段都是垃圾"（情形 C 的一种）在 API 上**完全无法区分**。实测对照（`probe/probe6`）：

- 真实自由格式文件的前 600 字节（本可在补足到 787 后锁定）：`samples=0, frame_bytes=600`；
- 同样 600 字节纯垃圾：`samples=0, frame_bytes=600`。

二者返回值逐字节相同。按 README 的契约"`samples=0 且 frame_bytes>0` = 已跳过 ID3/无效数据"，
一个朴素的流式调用方会把前一种**本应保留的可锁定前缀也丢弃**。

### 3.3 流式危害的可复算闭环（`probe/probe5`）

对 26645 字节、68 帧的 `l3-he_free.bit`，模拟"固定分块喂入、每轮按 `frame_bytes` 丢弃"：

| 分块大小 | 解码帧数 | 静默丢弃字节 | 结果 |
|---|---|---|---|
| 256 | 0 | 26645（整文件） | 全部误丢 |
| 512 | 0 | 26645（整文件） | 全部误丢 |
| 768 | 0 | 26645（整文件） | 全部误丢（768 < 临界 787） |
| 1024 | **68** | 0 | 正常 |
| 4096 / 16384 | 68 | 0 | 正常 |

分界恰好落在临界锁定长度 787 附近：分块始终凑不齐三个头，每轮都以"整段垃圾"被消耗，
且 `mp3dec_init` 式的状态清空使 `free_format_bytes` 永远无法累积，形成稳定的误丢死循环。
这解释了 README 为何建议缓冲 ≥16KB，也暴露了 API 缺少"请继续喂数据"的显式语义。

### 3.4 何时已有"可解帧"

需要把"定位到帧"与"帧可解码"分开：

- **非自由格式**：帧长由头直接算出。若帧位于 `i=0` 且缓冲恰好等于整帧
  （`!i && frame_and_padding==mp3_bytes`，`minimp3.h:1774`），即使后面没有第二个头也接受。
  实测 128kbps/44.1k（帧长 417）：L=416 时 `fs=0`，**L=417 时 `fs=417` 且一次解码出 1152 样本**
  （`probe/probe2` 第 7 组、`probe3`）。这对应 README 的"已切分的单帧（非自由格式）"特例。
- **自由格式**：单帧无法自证长度。实测单个 391 字节自由格式帧（无论缓冲是否恰好等于 391）
  都返回 `samples=0`，且 `free_format_bytes` 保持 0（`probe3`）。**必须等到三帧锁定（L≥2k+5）之后，
  第 1 帧才成为可解帧**；锁定当次解码即返回 1152 样本（`probe` 的 `[trunc]` 组，L=800 起）。
- 定位到帧不等于载荷合法：实测把第 2 帧 side info 区写坏后，定位与 `frame_bytes` 仍正常，
  该帧解码返回 0 样本但照常消耗整帧，下一帧恢复 1152 样本（`probe` 的 `[badpl]` 组）。
  即同步层只管字节边界，音频合法性由 `L3_read_side_info` 等在解码阶段判定
  （失败时 `minimp3.h:1852-1856`、`1887-1891` 返回 0）。

---

## 4. 封装层（detect / iterate / stream）的连锁行为

### 4.1 detect

`mp3dec_detect_cb`（`minimp3_ex.h:290-327`）在最近一次提交里已把 `free_format_bytes` 初始化为 0
（issue #161），随后调用 `mp3d_find_frame`，仅以 `frame_size` 是否非零判定（`:323-325`）。
因此 detect 只回答"缓冲里是否存在一条结构自洽的流"，不向调用方暴露临界长度信息；
对短于 `2k+5` 的自由格式前缀会判 `MP3D_E_USER`（未识别），这属于"输入不足"而非"确定不是 MP3"。

### 4.2 iterate 的自由格式陷阱（既有问题，非本次回归）

`mp3dec_iterate_buf`（`minimp3_ex.h:557-595`）每轮用**局部** `free_format_bytes=0`（`:570`）
重新 `mp3d_find_frame`，但回调拿到的 `frame` 与 `frame_size` 是已切分好的单帧。
若回调（如官方测试 `frames_iterate_cb`，`minimp3_test.c:164`）直接用
`mp3dec_decode_frame(dec, frame, frame_size, …)` 把**孤立单帧**喂回解码器：

- 自由格式单帧长度恰好等于 `frame_size`，命中 `minimp3.h:1774` 的"整缓冲=一帧"分支，
  但因 `free_format_bytes=0` 仍解不出，返回 `samples=0`；
- 实测（`probe/probe4`）孤立帧方式 66 个回调全部 `smp=0`；改为传**完整剩余缓冲**
  （`buf_size`）后，每个回调都能 `smp=1152` 正常解码。

这是测试驱动用法与自由格式"需要前瞻三帧"特性的冲突；仓库自带预编译 `build/minimp3-test`
在 mode 3/4/5 上对两个自由格式向量同样失败、对普通向量全部通过，证明为**长期既有现象**。
iterate 本身输出的帧边界（offset/frame_size/free_format_bytes）是正确的，问题只在"把切好的
单帧重新当独立码流解码"这一用法。

### 4.3 stream（ex）封装为什么不受影响

`mp3dec_ex_open_buf` 在打开阶段就用 `mp3dec_iterate_buf` 扫全流、建好帧索引
（`mp3dec_load_index`，`minimp3_ex.h:677-735`），并把首个自由格式帧长保存到
`dec->free_format_bytes`（`:688`）。实测 `l3-he_free.bit`：索引 66 帧、`ffb=391`，
随后 `mp3dec_ex_read_frame` 68 次读取出 156672 样本，`last_error=0`（`probe/probe4`）。
即 ex 层用"先全量扫描换取状态前置"绕开了单帧解码的前瞻不足。测试 mode 6 的样本数告警是
参考 PCM 与该 HE 向量的延迟/填充记账差异，与同步锁定无关。

---

## 5. 失效模式与边界清单

| 场景 | 实测行为 | 代码依据 |
|---|---|---|
| 缓冲仅 2 个自由格式头 | 不锁定，`fs=0` | `1759/1765` 需要第 3 头 |
| 第 3 头恰好落在缓冲末（长度=2k+4） | 仍不锁定，需 2k+5 | `1759` 循环再看 1 字节 |
| 单个自由格式帧填满缓冲 | 不解码，`ffb` 保持 0 | `1774` 分支 + `323` 回退 |
| 单个非自由格式帧填满缓冲 | 正常解码 | `1774` 特例 |
| 纯垃圾 /  lone 0xFF | `off==N, fs=0` | `1783` |
| 垃圾前缀 + 真流 | 跳过垃圾后锁定，off=垃圾长 | `1750` 逐字节前移 |
| 载荷内假同步字 | 被 `hdr_compare`/多帧走查否决 | `273-279`、`1713-1731` |
| 每 4 字节重复同头的退化串 | 锁定 k=4（结构自洽） | `1759-1769` |
| 预测偏移头不匹配 | 快速路径否决→全量重扫 | `1813-1821` |
| side info 损坏 | 同步/消耗正常，该帧 0 样本 | `1852-1856` |
| 小分块流式（<2k+5） | 整段被当垃圾误丢 | `1824` 合并信号（见 3.3） |

---

## 6. 保持已有解码行为的改进判据

目标：**不改变**任何成功解码结果、不改变真正垃圾的跳过结果，仅把 3.2 中被合并的
"纯输入不足（情形 B）"重新显式化，让流式方能安全等待更多数据。

### 6.1 判据（基于现有返回量，无需新增扫描）

在 `mp3dec_decode_frame` 的失败分支，利用 `mp3d_find_frame` 已能区分的三态：

```
令 i = mp3d_find_frame(...) 的偏移，frame_size 为其输出帧长，N = mp3_bytes。

(1) frame_size > 0 且 i + frame_size <= N：
       → 已定位可解帧，维持现状（含自由格式三帧锁定后的正常解码）。

(2) frame_size == 0 且 i == N（纯不足，情形 B）：
       → 返回 info->frame_bytes = 0、samples = 0，且不清空 dec 状态。
         语义="没有可跳过的字节，请继续喂数据"。
         这与 README 既有的 "frame_bytes==0 ⇒ Insufficient data" 契约完全一致。

(3) frame_size == 0 且 i < N（情形 C，确有前缀被证伪）：
       → 维持现状 info->frame_bytes = i、samples = 0，消耗 [0,i) 垃圾。

(4) 特例 !i && frame_and_padding == N（单头恰好填满整帧，minimp3.h:1774）：
       → 维持现状，保证非自由格式单帧切分流（README 明示支持）行为不变；
         自由格式单帧在此本就 samples=0，不受影响。
```

### 6.2 为什么不改变既有解码行为

- 成功路径（1）、单帧特例（4）、真垃圾路径（3）的返回值与字节消耗**逐字节不变**；
  全量 82 个 load 模式一致性向量（PSNR 与参考一致，max_diff≤1）的结果不会变化。
- 唯一变化的是情形 (2)：今天返回 `frame_bytes=N`（诱导调用方丢弃可锁定前缀），
  改进后返回 `frame_bytes=0`（调用方保留并累积）。这正是 README 已经承诺但当前
  在自由格式短前缀下未兑现的"数据不足"语义。
- 状态保留很关键：不要在情形 (2) 执行 `memset(dec,0,…)`，使后续数据到达时
  `free_format_bytes` 与候选上下文得以延续；当前 `1820` 的无条件清空是短分块永远无法
  累积出三帧锁定的直接原因之一。

### 6.3 判定"纯不足"的稳健性补充

`i==N` 仅在扫描器因缓冲边界终止时成立（`1750` 循环上界 + `1783` 返回 `mp3_bytes`），
不含任何"已证伪候选"，因此把它当作"等待更多数据"是安全的：这些字节尚未被任何匹配失败
判定为非音频。为进一步收紧，可在 `mp3d_find_frame` 内额外记录"是否出现过至少一个
`hdr_valid` 候选"，仅当**出现过候选但因缓冲结束而未完成三帧/多帧验证**时才归类为 (2)；
连一个候选头都没有的纯噪声仍可按调用方策略选择等待或丢弃，从而兼容尾部垃圾场景。

### 6.4 对调用方的等价建议（不改库也可规避）

在库未改动前，流式接入方可自行应用同一判据：当 `samples==0` 且本次缓冲中存在 `hdr_valid`
同步字、但长度尚不足以覆盖 `2k+5`（自由格式）或一个完整非自由格式帧时，**不要按
`frame_bytes` 丢弃**，而是保留尾部、继续读取累积；这与 `mp3dec_ex_*` 内部
`MINIMP3_BUF_SIZE=16KB` 缓冲（`minimp3_ex.h:27`）的设计意图一致。

---

## 7. 复现方式

所有探针在独立目录 `probe/` 内，只读分析 `vectors/`，不修改源码：

```sh
gcc -std=c99 -Wall -Wextra -g -O0 probe/probe.c  -o probe/probe   # 总览：定位/流式/截断/垃圾/合成
gcc -std=c99 -Wall -Wextra -g -O0 probe/probe2.c -o probe/probe2  # 边界/快速路径/失步/假头
gcc -std=c99 -Wall -Wextra -g -O0 probe/probe3.c -o probe/probe3  # 单帧特例
gcc -std=c99 -Wall -Wextra -g -O0 probe/probe4.c -o probe/probe4  # iterate 孤立帧 vs 全缓冲；ex 索引
gcc -std=c99 -Wall -Wextra -g -O0 probe/probe5.c -o probe/probe5  # 固定分块流式危害闭环
gcc -std=c99 -Wall -Wextra -g -O0 probe/probe6.c -o probe/probe6  # 不足 vs 垃圾 的 API 不可区分性
gcc -std=c99 -Wall -Wextra -g -O0 probe/probe7.c -o probe/probe7  # 两向量 2k+5 临界与真实头间距
./probe/probe  vectors/l3-he_free.bit
./probe/probe7 vectors/l3-he_free.bit vectors/l2-nonstandard-free_format.bit
```

基线：`gcc -std=c99 -O2 -DMINIMP3_TEST minimp3_test.c -lm` 后，82 个 load 模式向量全部通过；
iterate/stream 模式对两个自由格式向量的失败在仓库预编译 `build/minimp3-test` 上同样复现，
属既有现象，根因见 4.2。
