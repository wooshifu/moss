# Process regression lessons

## Check process groups after their leaders leave and across exec

2026-12-30, MOSS-020. The handler at `16593140` was absent from dispatch. Publishing it exposed
unchecked group IDs and missing session and exec restrictions. Earlier tests used zero-argument
`setpgrp` and stable leaders. They missed both a parent moving an executed child and a former leader
creating a session while other members still used its PID as their group ID.

Run `uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json
--workload syscall_contracts --workload users.signals --workload users.libc` on a current build.
[Group admission](../test/validation/core_syscall.cpp) checks rejected calls preserve membership.
[Group lifetime](../userspace/validation/signals.c) keeps a stopped member while reaping its leader.
[The libc probe](../userspace/libc_validation.c) synchronizes both exec outcomes before the parent
attempts the same change. See [the first failures and reruns](../../moss-todo.md#3132-ordinary-process-groups-and-sessions-2026-12-30).

On the same date, [the managed probe](../userspace/moss_process.c) caught a separate gap in the Process
Service. The ordinary path cannot validate the managed protocol. Run
`uv run scripts/check_production_boot.py --manifest build/arm64-debug/moss-artifacts.json` to check
both sides of managed exec. See [the production run](../../moss-todo.md#3133-managed-group-admission-after-exec-2026-12-30).

## Keep the stack guard clear during growth and later VMA changes

2026-12-30, MOSS-002. At `16593140`, a fault on an unmapped page below a nonresident `PROT_NONE` mapping
could extend the stack across that mapping. Looking up only the fault address missed the intervening VMA.
The old handler also lowered the stack base before resolving the fault, so even a denied instruction fetch
could leave the stack enlarged.

Checking only the growth transaction left the gap available to a later `mmap` or heap extension.
An exact [munmap](../kernel/src/memory_mapping.cpp) could also remove the stack and its guard.
The original growth test checked that the gap was empty once, without trying to fill it afterwards.

[ADR-0043](../../docs/adr/0043-preserve-stack-guard-gaps.md) keeps one page free below adjacent stack
fragments. [VMA admission and resize](src/process-types.cppm) check both insertion orders because
[fork](../kernel/src/syscall_table.cpp) replays typed VMAs in list order. [Stack growth](src/process.cpp)
checks the entire extension and the new gap under the VM and list locks. It publishes the lower bound
only after demand paging succeeds. Exact removal and range unmap both reject stack VMAs.

[mm.transactions/map_preserves_existing](../test/validation/memory_transactions.cpp) checks denied growth
across a nonresident mapping, successful growth with one page free, later mapping attempts and exact
unmap at the size limit. Rejection must preserve the stack bounds, leaf and frame reference.
[mm.permissions/vma_boundaries](../test/validation/memory_pages.cpp) places a stack within heap reach
to exercise resize rollback and checks adjacent stack fragments and Memory Object admission.

With a current ARM64 Debug validation image, run the kernel cases and [users.vm](../userspace/validation/vm.c)
from the repository root.

```sh
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json \
  --workload mm.transactions --workload mm.permissions --workload users.vm
```
