# 可视化制谱合并前检查

## 编辑器修复

- **Slide 路径滚动。** 从长链末尾切换到单段滑条时，路径条会停止横向滚动并回到起点。`visual_chart_workspace_spec` 在与主程序一致的 Qt Quick Basic 样式下检查滚动位置和增删段按钮的位置。
- **时长与翻译。** 清理「同分音」按钮遗留的控制器入口，Slide 新建和续接共头分支直接使用面板上的分数时长。框选区的复制、剪切、粘贴和删除按钮使用各自完整的翻译键。
- **粘贴与撤销。** 粘贴预览从同一份剪贴板数据检查并读取音符。剪贴板为空或格式不匹配时直接返回。确认整组粘贴后，一次 Ctrl+Z 可撤销整组写入。
- **工作区布局、主题与圆盘视觉。** 三栏与底部代码抽屉改用可拖拽 `SplitView`，三栏顶栏高度统一并实时显示当前小节、拍位与 BPM；制谱面板全面接入 `Theme.colors` 深浅色与自定义主题，卡片化压缩排版使 `1280×800` 下全属性免滚动可见；键轨漫游离开红线时提供「回到红线」悬浮按钮，圆盘覆盖层改用矢量五角星锚点、半透明光晕徽章与 33 触区雷达引导线，消除重叠圆环与字体缺字方框。

## 回归验证

在已配置 Qt、FFmpeg 并启用 `MIACODE_BUILD_DEV_TOOLS` 的 Windows Release 构建目录运行全量测试。

```sh
cmake --build <build-dir> --config Release --parallel 4
ctest --test-dir <build-dir> -C Release --output-on-failure
```

可视化规格覆盖源码映射、空拍拆分、BPM、音符与滑条、框选粘贴、过期快照及原子撤销。九项历史基线的根因与修法见 [PR #159](https://github.com/Team-MiaCode/MiaCode/pull/159)。
