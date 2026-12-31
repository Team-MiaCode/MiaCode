# 无理检测规则与行为规格

## 1. 范围

- 分析入口：
  - 运行时无理分析：`MuriAnalyzer::analyze`
  - 静态参考：`miacode::muri::buildStaticMuriReferences`
  - 面板可见项合并：`miacode::muri::buildVisibleMuriPanelEntries`

## 2. 输入与前置归一化

- 输入基于 `SimaiParser::parseForTimeline` 产出的 `TimelineNoteMarker`。
- `&first` 平移后的 marker 秒数用于运行时分析与静态参考，负秒数按原值参与判定。
- slide / wifi 的头星会参与无理分析：
  - 运行时会生成头星对应的 tap-like judge target，但它复用所属 slide / wifi 的真实语义，不额外参与多押手动作统计。
  - 静态参考会生成辅助的 head-star target，用于 `SlideHeadTap` / `TapOnSlide` 参考构建。
- 同时刻、同位置的 press 叠键在多押统计前会先折叠为一个手部 cluster。
  - 因此“包含叠键，但去掉叠键后只剩两手以内”的情况，不视为多押。
- 普通 hold 持续不超过 `3 / 180 = 16.7 ms` 时，无理分析的手部动作按 tap 处理。
  - 若其起点与同 lane 的 slide / wifi 轨迹启动相差小于 `1 / 180 s`，复用启动动作，不额外生成 press 或手部叠层。
  - 其他短 hold 仍占用一只手，按 tap 的抬手延迟参与多押；更长 hold 保留完整占用。
  - 归一化只作用于无理分析内部，保留原谱的 hold 类型、时长、音效和 marker key。

## 3. 诊断类型矩阵

| 类型 | 中文 UI 名称 | 运行时分析 | 静态参考 | 说明 |
|---|---|---|---|---|
| `SlideTooFast` | `内无` | 是 | 否 | slide / wifi 最终完成时机落在临界窗之外 |
| `SlideHeadTap` | `外无` | 是 | 是 | slide / wifi 头部提前判定后续 `tap` / `hold` / `star` |
| `TapOnSlide` | `撞尾` | 是 | 是 | slide / wifi 尾部或路径碰撞后续 `tap` / `hold` / `star` |
| `Overlap` | `叠键` | 是 | 是 | 同位置普通物件重叠 |
| `MultiTouch` | `多押` | 是 | 否 | 运行时手部动作超过两手 |

## 4. 共享时间常量

- 判定时基：`180 TPS`。用于把所有判定、窗口和延迟常量统一换算成 tick 与秒。
- 抬手延迟：`3 / 180 = 16.7 ms`。用于延长普通按下动作的占用时间。
- 额外 pad down 延迟：`9 / 180 = 50.0 ms`。用于模拟 slide 头等场景的额外按下触发时机。
- tap critical：`3 / 180 = 16.7 ms`。用于判定 tap 何时开始落出 critical window。
- tap available：`27 / 180 = 150.0 ms`。用于限制 tap 在运行时还能被判定的最晚可用窗口。
- touch critical / available：`27 / 180 = 150.0 ms`。用于 touch 的 critical 判定和可判定窗口边界。
- slide critical：`42 / 180 = 233.3 ms`。用于计算 slide 最终完成判定的核心临界窗基准。
- slide available：`24 h = 86400.0 s`。用于限定 slide / wifi 在运行时仍可等待完成的整体可用窗口；超出后直接视为 bad。
- slide leading：`15 / 180 = 83.3 ms`。用于给 slide 相关运行时动作保留前导时间语义。
- tap-on-slide 起始阈值：`1 / 180 = 5.6 ms`。用于确定撞头/撞尾区间的起点。
- touch-on-slide 阈值：`24 / 180 = 133.3 ms`。用于判定 touch 与 slide 之间的贴靠 / 碰撞时间边界。
- slide-too-fast 阈值：`1 / 180 = 5.6 ms`。用于判断 slide / wifi 完成时机是否已经快到超出允许误差。
- SlideHeadTap 无启动 tap 的警告阈值：`50.0 ms`。
- SlideHeadTap 晚窗口警告阈值：`150.0 ms`。

### 4.1 可调参数

以下两项在“无理检测”渲染模式菜单中调整，随预览设置持久化；预览叠层、时间轴标记、无理面板和导出快照使用同一组值。

- 手部半径：以 1080 px 参考判定区为单位，默认 `30 px`，范围 `0–60 px`（步长 3）；界面按默认值的百分比显示，即 `0%–200%`（步长 10%）。tap / hold / touch / slide 的运行时手部动作与预览手部轨迹共用该半径；wifi 的手部扇形固定为 `100 px`。
- 撞尾阈值：静态 `TapOnSlide` 参考检查的碰撞时间阈值，默认 `200 ms`，范围 `150–250 ms`（步长 5）。

## 5. 运行时分析规则

### 5.1 SlideTooFast

- slide / wifi 的最终完成秒数会与其 critical window 比较。
- 若完成时机落在 critical window 之外，则报 `SlideTooFast`。
- `SlideTooFast` 只来自运行时分析，不生成静态参考。
- 只有当 slide / wifi 的最终完成判定区确实由其他 `slide` / `tap` / `touch` 的 pad-down 完成时，才应报 `SlideTooFast`。
- 若超长 slide 在后半段已经没有有意义的外部 pad-down，剩余只会由自身轨迹自然收束，则视为正常通过，不报 `SlideTooFast`，也不应额外显示 slide `Good` 判定特效。
- 若能追溯到“最后一个提前判定原因”，详情文本优先写成“被哪个物件提前判定”；否则写成“自身落在临界窗之外”。
- 同一判定队列内，同一 tick 的区域 UP 不能既完成当前段，又激活后续另一段；真实 ON 状态仍可正常用于连续推进。
- UP 使用记录按 slide、wifi 的各 lane 分别维护，不跨物件抢占输入，也不影响 wifi 的 C 区松开判定。不同区域同帧松开的跳区容错保留。

### 5.2 SlideHeadTap

- 当普通物件因 slide / wifi 头部、额外 pad down 或头星触发而被提前判定时，报 `SlideHeadTap`。
- 运行时路径与静态参考都会覆盖 `slide` 和 `wifi`。
- 当前静态参考会对以下受影响目标生成参考：
  - `tap`
  - `hold`
  - `head star`
- `touch` / `touch-hold` 当前不在静态 slide 碰撞参考范围内。

### 5.3 TapOnSlide

- 当普通物件因 slide / wifi 路径进入时机，或落在 critical 附近的撞尾窗口内而可能发生碰撞时，报 `TapOnSlide`。
- 超慢 slide / wifi：若普通物件落在 `critical + threshold` 之后、且仍在 `end + (threshold - 150ms)` 占用窗口内，则报 `Overlap`（同 pad 占用），不再报 `TapOnSlide`。
- 运行时路径基于真实提前判定结果。
- 静态参考基于：
  - slide 各 segment 的 `pad enter time`
  - slide / wifi 的 critical second
  - 可配置的静态碰撞阈值
- 当前静态参考会对以下受影响目标生成参考：
  - `tap`
  - `hold`
  - `head star`
- `touch` / `touch-hold` 当前不在静态 slide 碰撞参考范围内。

### 5.4 Overlap

- 运行时 `Overlap` 来自普通物件最终以“同位置叠键”方式判定失败。
- 晚到且无显式 cause 时，运行时会回查当前 pad 占用源（含仍占用终点区的 slide / wifi），写入详情。
- 晚到占用源为 slide / wifi 时，终点区超慢占用由静态 `Overlap` 呈现。
- 静态 `Overlap` 来自：
  - 非 slide 物件之间的同 pad 重叠参考：
    - tap / touch 对 tap / touch：同 pad 且时差不超过 `6 / 180 = 33.3 ms`
    - tap / touch 对 hold / touch-hold：落在对方按住区间前后各 `33.3 ms` 的扩展区间内
    - hold / touch-hold 对 hold / touch-hold：两个扩展区间相交
  - slide / wifi 终点区超慢占用：`critical + threshold < note ≤ end + (threshold - 150ms)`，受影响目标为同终点 pad 的 `tap` / `hold` / `head star`
- slide 头真撞尾的配对不会被再次当作晚到 overlap 补报。

### 5.5 MultiTouch

- 多押只来自运行时分析。
- 分析基于运行时手部动作和 touch point cluster。
- cluster 总手数大于 `2` 时，报 `MultiTouch`。
- 同类 slide 触点距离小于 `20 px`（1080 px 参考尺寸）且方向差小于 `3°` 时合并。
- 普通 slide 结尾嵌入另一条仍在进行的 slide / 连锁轨迹时，若结束前半个判定 tick 的位置与方向满足上述条件，按一笔画处理，结尾不额外添加抬手延迟。
  - 容纳轨迹必须已离开首 area，且尚未到达最终 critical 时刻。
  - 这也覆盖短 slide 与长连锁前半重合、连锁在接点折返的情况。
- 同中心、同半径的 press 叠键会先合并进同一个 cluster。
- 头星 judge target 不计入多押手动作。
- 因此：
  - `123` 仍然是多押
  - `118` 先折叠掉 `11` 的叠键后只剩两手，不再报多押

### 5.6 详情文本

- `SlideHeadTap` 详情写出受影响目标：
  - `slide 1>5 start will early-judge tap 8, gap 40.0 ms.`
  - `slide 1>5 jump-start will early-judge hold 8, gap 170.5 ms.`
  - `slide 1>5 jump-start will early-judge star 1, gap 170.5 ms.`
- `TapOnSlide` 详情同样会明确写出受影响目标：
- `slide 8>4 trajectory may collide with tap 8, gap 187.5 ms.`
- `slide 8>4 trajectory may collide with hold 8, gap 187.5 ms.`
- `slide 8>4 trajectory may collide with star 1, gap 187.5 ms.`
- `Warning` 文案使用“可能”类措辞，`Muri` 文案使用确定措辞。
- `star N` 专门用于显示头星目标，不应退化成普通 `tap` 文案。
- 带保护的简单目标当前统一显示为 `protected ...`，并保留配置 token：
  - `protected tap 8x`
  - `protected hold 4xh`
  - `protected star 1x`

## 6. 告警级别规则

### 6.1 固定为无理

- `SlideTooFast`
- `Overlap`

### 6.2 SlideHeadTap 的 Warning 条件

满足以下任一条件时，`SlideHeadTap` 为 `Warning`：
- 受影响目标包含保护（当前实现详情会显示为 `protected tap 8x` / `protected hold 4xh` / `protected star 1x` 这类形式）

- `0 < gap <= 50.0 ms`，且该 slide head 没有启动时 tap
- `gap >= 150.0 ms`

否则为 `Muri`。

该规则要求运行时诊断、静态参考与可见面板条目保持一致。

### 6.3 TapOnSlide 的 Warning 条件

- `gap > 150.0 ms`
- `gap <= staticTapOnSlideThresholdSeconds`
- 或受影响目标包含保护（当前实现详情会显示为 `protected tap 8x` / `protected hold 4xh` / `protected star 1x` 这类形式）

默认静态阈值：

- 默认值：`200 ms`
- 可调范围：`150 ms .. 250 ms`
- 运行时分析会把传入值 clamp 到这个范围

### 6.4 MultiTouch 的 Warning 条件

- 本次多押涉及 touch 类动作
- 非 touch 的 hand count 不超过 `2`

满足时为 `Warning`，否则为 `Muri`。

## 7. 锚点、行列号与跳转

### 7.1 运行时诊断

- `MuriDiagnostic.second` 表示真正发生判定的秒数。
- `MuriDiagnostic.anchorSecond` 表示面板显示、排序和时间定位应使用的锚点秒数。
- 当诊断涉及多个物件时，锚点取“首个涉事物件”：
  - 优先按秒数更早者
  - 若秒数相同，则按文档顺序更早的 `line / col`
- 面板显示的 `line / col` 取自锚点。

### 7.2 静态参考

- `MuriStaticReference` 本身保留 `affected` 和 `cause` 两端。
- 面板显示时，锚点取 `affected` / `cause` 中更早的那个。
- `occurrenceSecond` 仍保留 `affected.second`，用于和实际参考来源对齐。

### 7.3 点击跳转

- 点击无理面板条目时，编辑器跳到条目保存的 `line / col`。
- 预览 / timeline 仍可以使用 `anchorSecond` 做 seek。

### 7.4 典型例子

对于：

```simai
(240){16}
8>3[4:1],,,,,
8,
E
```

- 运行时 `SlideHeadTap` 的真正发生秒数是 slide 头提前判定后续 tap 的时刻。
- 面板显示和点击跳转使用 `slide 8>3` 所在行列。

## 8. 面板可见项合并规则

- 同时启动、路径相同的 Wifi 只因长短轨先后结束而改变参与条数时，面板保留首次多押提示。交换长短轨顺序不改变提示条数，点击仍定位到首次触发的源码位置。
- 混有其他滑轨时，普通 Slide 和不同路线的 Wifi 分别计算。同一条 Slide 续接下一段不会多报一次。
- 另有按键参与时，按实际参与的按键组合分开提示。例如同轨三条 Wifi 期间先按 3 再按 4，面板显示 Wifi 本身、与 3 多押、与 4 多押共三条。同一键按两次也分开提示，持续按住一个 Hold 时不因短轨结束而重复提示。不同起拍分开计算，运行时保留各次判定。
- 面板先放运行时诊断，再补静态参考。
- 当运行时和静态参考命中同一种 `MuriKind` 且同一个锚点 `LxCy` 时，运行时优先，静态参考不再重复显示。
- 面板排序键：
  - 先按 `entry.second`（锚点秒数）
  - 再按 `line`
  - 再按 `col`
  - 最后按 `kind`

## 9. 叠键去重规则

- 运行时 `Overlap`：
  - 同一发生秒数最多保留 `1` 条诊断
- 静态 `Overlap`：
  - 同一 `affected.second` 最多保留 `1` 条参考
- 面板可见项：
  - 同一锚点秒数最多保留 `1` 条 `Overlap`
  - 该规则同时作用于运行时与静态参考的合并后结果

这意味着：

- `111` 最终只显示一条叠键
- 即便同时存在运行时叠键和静态叠键参考，面板也只保留第一条可见项

## 10. 当前自动样例

`muri_spec` 当前固定覆盖以下最小样例：

- `6qq3[4:4]/4<2[4:4]*<2<4b[4:8]` 的重合段结束不产生额外多押。
- `4^1[8:1]/3^6[8:1]` 启动时的 `4h[384:1]/3h[384:1]` 复用 slide 手部动作；1 帧边界、长 hold 与独立短 hold 保留正确手数。
- 《海神》`5-8[8:1]` 与 `5V74[32:7]` 的一次 B6 UP 不能重复处理分隔的 `B6/A6` 与 B6；手部半径 0、15、30、60 px 均不因该重复使用误报内屏。
- B6 真正重新进入 ON 后允许处理后续 B6；不同 slide 可独立使用同一输入，不同区域同帧松开的容错保留。
- 三首原谱、参考实现与 1.0.0 / 1.2.0 的对照详见 [2026-10-20 调研记录](MURI_REFERENCE_AUDIT_2026_10_20.md)。

- 锚点回到首个涉事物件：

```simai
(240){16}
8>3[4:1],,,,,
8,
E
```

- 同头星 slide 不再误报多押，同时保留合法的 `SlideHeadTap` / `TapOnSlide`：

```simai
(240){16}
8>4[4:1]/1>5[4:1],,,,,
1-5[8:1],
E
```

- 头星撞尾参考恢复：

```simai
(193){8},1/5-8[8:1],,5/2-7[8:1],,2/6-3[8:1],,1/6,
{8}2,3-6[8:1],,3/7-2[8:1],,7/4-1[8:1],,4/8-5[8:1],
E
```

- `Prophesy One UTG` 风格的晚窗口 `SlideHeadTap`，约 `170.5 ms` 时应降为 `Warning`
- 同时刻多个叠键只留第一条：

```simai
(240){16}
111,
E
```

- 去掉叠键后不再构成多押：

```simai
(240){16}
118,
E
```

- 真实多押仍然保留：

```simai
(240){16}
123,
E
```

## 11. 共享时间常量串联例子

一个 Slide，形状为 `1>4`，时间信息如下：

- `marker.second = 0 ms`：slide 头出现时刻
- `slideTraceSecond = 250 ms`：轨迹真正开始跑的时刻
- `endSecond = 500 ms`：正常完成时刻

完整判定过程时间轴示例如下：

- `-83.3 ms (slide leading)`

`availableSecond = marker.second - 83.3 ms`，slide 从此时进入可判定状态并继承已有 pad-down。`83.3 ms` 包含抬手延迟 `16.6 ms`，实际判定边界约为 `-100 ms`。

- `0 ms (marker.second)`

slide 头出现。

- `250 ms (slideTraceSecond)`

slide 启动。同时代码会发一次真实的 slide-head pad-down。

- `275 ms` 或 `300 ms (extra pad down)`

这里会在 `slideTraceSecond + min(首 area 进入时刻, 50ms)` 再补一次更晚的头部 pad-down 机会，让更靠后的后续 note 也可能被 slide 头提前吃到。
可能影响的无理类型：`SlideHeadTap`

- 中间各个 area 起点

slide / wifi 每进一个新 area，simple-note 模拟都会收到一次那个 area 的 pad-down。

- `467 ms`（本例“被提前判掉”的时机）

如果最后一个 area 在这里就满足，slide 会在这一 tick 被判完成。此时真正发力的是 slide critical：系统拿这个完成时刻去和 `criticalSecond ± criticalDeltaSecond` 比。基础容忍是 `233.3 ms + 末 area 时长的四分之一`；实现里另有一个独立的 `+50 ms shift` 容错分支。
可能影响的无理类型：`SlideTooFast`

- `500 ms (endSecond)`

正常结束参考线。此后继续等待完成判定，截止于 `endSecond + 24 h`。
可能影响的无理类型：`SlideTooFast`

- `endSecond + 24 h (slide available)`

等待截止点，超时判定为 bad。

`slide critical` 另有 `+50 ms shift` 分支，使用前移 `50 ms` 的基础窗口检查过早完成的 slide。该分支仅用于 slide：

```text
delta = judgeSecond - criticalSecond
if abs(delta) <= criticalDeltaSecond:
    pass
elif abs(delta + 50ms) <= 233.3ms:
    pass
else:
    bad
```

## Mine-note suppression

Mine markers are dodge notes and do not participate in Muri detection by default.
Both runtime analysis and static-reference analysis exclude markers where
`isMine || trackMine`. A mine can be neither the cause nor the affected side of
a Muri result, so the merged panel must receive no entry produced by a mine.
