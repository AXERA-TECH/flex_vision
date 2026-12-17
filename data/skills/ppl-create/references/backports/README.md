# backports — L3/L4 受控回灌的 patch 存放处

把每个回灌申请的最小 patch 放在这里，命名 `<id>_<file>.patch`，并在
`ppl_design.md` 的 `backport_requests` 与 `references/readonly-allowlist.txt` 登记。

要求：

1. patch 只包含解决当前需求的最小改动，不做顺手重构；
2. 附上影响面（哪些场景/模块会受影响）和验证命令；
3. 能通过 `git apply --check`；
4. 回灌单独提交，不和场景代码混在一个 commit 里。
