---
status: accepted
date: 2026-12-30
---

# Share poll waits with atomic signal masks

Extend [ordinary descriptor readiness](0060-wait-for-ordinary-descriptor-readiness.md) with
`SYS_PPOLL` in slot 190. Reuse the poll record and count. The third argument is a signed
relative duration in nanoseconds with -1 for an unlimited wait. The fourth is an optional
pointer to the native 64-bit signal mask. Check the mask and descriptor array in one image.
The fifth argument is zero for normal poll semantics or `MOSS_PPOLL_SELECT` for descriptor sets.
In that mode, map hangup to read and error to read/write before applying the requested mask.
Keep invalid descriptors visible. Filtering inside the wait prevents an exception-only caller
from returning early on EOF or having to reinstall a temporary mask after an unrelated event.

Install the temporary mask on the calling thread before testing readiness and pending signals.
Keep SIGKILL and SIGSTOP unblocked. Restore the original mask on readiness, timeout or error.
If a signal interrupted the wait, select the handler under the temporary mask at the common
user-return checkpoint. Save the original mask in the signal frame so sigreturn restores it.
If no handler takes the frame, the checkpoint restores the original mask itself.

The mlibc adapter converts timespec and sigset_t. Use the same wait for select and pselect
by translating the requested descriptor sets to poll records in mlibc. The kernel retains
the only registration, timeout and signal-delivery path. Leave the native select slot reserved.
