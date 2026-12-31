# MaoFan OpenWrt 仓库协作与合并纪律

本文件为 `luci-theme-maofan` 仓库的强制执行规范，所有参与本仓库开发、审核与发版的 AI Agent 必须严格遵守。

## 一、社区 PR 合并与贡献者归属铁律（严禁违反）

任何时候只要采用、吸收或基于社区 PR 的代码/补丁进行合入，**绝对禁止**手动抄入大合并提交后直接 `Close` 原 PR 且丢失原作者信息。必须严格按以下优先级执行：

1. **优先标准合并（首选）**：
   - 若 PR 代码可直接合入，优先在 GitHub 或使用 `gh pr merge`（Merge / Squash / Rebase）合并，让 PR 正常显示为 `Merged`，完整保留原作者的 Git 历史与 GitHub Contributors 归属。
2. **需要本地二次修改、解决冲突或补充兼容保护时**：
   - **方法 A（推荐）**：先 `git cherry-pick <pr-commit>` 保留原作者的原始 `Author` 提交，再在其后追加我们的兼容/修复 commit；若最终是直接关闭 PR，必须确认原作者 commit 已在 `main` 历史中保留。
   - **方法 B（必须整合重写时）**：如果因架构冲突必须整合进新的提交，**必须在对应 commit message 末尾规范附带原作者的 `Co-authored-by:` trailer**（精确核对原作者 PR commit 中的 `Name <email>`），严禁遗漏：
     ```text
     Co-authored-by: Author Name <author@example.com>
     ```
3. **发版前必检项**：
   - 推送 Tag 发版前，核对本次吸收的每一个社区 PR 都在 `git log` 中保留了原作者 `Author` 或 `Co-authored-by:`，且在 Release Notes 中明确 `@username` 致谢。
   - 已公开发布并打 Tag 的历史严禁 `git push --force` 改写。
