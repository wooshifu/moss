# 内核验证回归经验

## 页表反例不能假定低地址未映射

2026-11-25，`6badaf2e`。x64 启动仍使用低地址恒等映射，对固定低地址做负向 unmap 可能拆掉活跃内核映射。
其他架构的结果不能证明该地址在 x64 也空闲。[mapping_edges](validation/core_page_table.cpp) 改用预留的未映射范围。

普通短 CTest 不含 `page_table`。构建 `x64-debug` 后，在仓库根显式运行整个套件，核对 `mapping_edges`：

```sh
uv run scripts/kernel_validation.py run --manifest build/x64-debug/moss-artifacts.json --workload page_table
```
