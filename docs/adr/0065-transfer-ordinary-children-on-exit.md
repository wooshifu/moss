---
status: accepted
date: 2026-12-30
---

# Transfer ordinary children on exit

Keep ordinary parentage with the kernel process table under
[ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md).
Serialize adoption by PID 1 with the child's exit publication and
[group membership](0056-control-ordinary-process-groups-in-the-kernel.md).
Move each existing child entry without allocating. Keep the child's group,
session and domain scope intact.

If the child exits first, the old parent can consume its status until adoption.
At adoption, apply PID 1's current SIGCHLD disposition to an unconsumed zombie.
If adoption happens first, the child exits directly to PID 1. In either order,
explicit ignore and SA_NOCLDWAIT leave no waitable status. Otherwise PID 1 can
reap the child once. Wake waiters after publishing the result and dropping
the job control lock. An existing stop or continue event can become waitable
through adoption alone. Notify the new parent using the normal job status
path, including its SA_NOCLDSTOP policy. Once a process publishes its status,
reaping must leave that status intact for retained domain observers.

Parentless native domains retain their capability-based exit path.
Managed identities remain the responsibility of the Process Service.
