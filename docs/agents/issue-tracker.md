# 任务跟踪器

规范和任务保存在 `tqrj/tdPatch` 的 GitHub Issues。使用 `gh` 操作，并明确指定仓库，避免把任务写到 TDLib 上游。

- 创建规范或任务时，使用 `gh issue create --repo tqrj/tdPatch`。多行正文通过 `--body-file` 传入。
- 读取任务用 `gh issue view`，查询任务用 `gh issue list`，更新标签用 `gh issue edit`。
- 关联父子任务和阻塞关系时，使用 GitHub 原生子议题和依赖关系。
- 关闭任务前，先在 Issue 中记录处理结果。
- `/wayfinder` 将地图保存为带 `wayfinder:map` 标签的 Issue，并把各任务关联为子议题。

**PRs as a request surface: no.**
