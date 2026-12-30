---
status: accepted
date: 2026-12-30
---

# Resize the final shared ramfs page in place

Relax the live resize restriction in [ADR-0058](0058-fault-on-whole-pages-past-end-of-file.md)
when the old and new lengths have the same nonzero page count. All page identities, mapping
permissions and whole-page EOF boundaries remain valid. VFS changes the final page in place under
the existing namespace lock. No page table or TLB operation is needed.

Shrinking clears the removed tail. Growing clears newly visible bytes even if a mapped writer
previously dirtied them. An extending write may also leave a hole in that last page. Copy the
successful prefix before clearing the gap so a failed first byte changes nothing. Publish only
the copied extent and preserve the open description's position on failure. A same-size truncate
remains a no-op. Direct concurrent mapped stores require application synchronization.

While a shared view exists, keep returning `EBUSY` for requests that would change the page count.
Adding or removing pages needs coordinated updates to every view, including forked and split VMAs.
