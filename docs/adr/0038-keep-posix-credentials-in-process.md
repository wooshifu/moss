---
status: accepted
date: 2026-12-30
---

# Keep POSIX credentials in Process

The shared enum mislabeled the scheduler queries occupying slots 22 through 24. Preserve those binary
operations and correct the enum to match the deployed table. Allocate fresh slots 181 through 184 to
`setuid`, `setgid`, `seteuid` and `setegid`. Rebuild consumers of the old, unused credential labels.
Check every enum value against its dispatch slot in the host tests.

The kernel Process owns real, effective and saved user and group IDs under
[ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md). Readers take a consistent snapshot per operation.
Fork and native spawn copy the caller's credentials. Successful ordinary exec saves the effective IDs.
Root can replace all three IDs of one kind. An effective-only change preserves the real and saved IDs.
Unprivileged changes are limited to the real and saved identities. Reject the reserved all-ones ID and
values outside 32 bits before conversion.

The ordinary path uses real credentials for access checks and effective credentials for file operations.
POSIX signals require a matching user identity, root, or the same-session continue exception.
Native domain authority remains subject to [ADR-0009](0009-use-capability-handles-for-cross-domain-authority.md).
Supplementary groups and set-ID executables need separate support.
