---
status: accepted
date: 2026-12-30
---

# Observe committed exec through domain inspection

Use the [ordinary exec commit point](0056-control-ordinary-process-groups-in-the-kernel.md)
for the managed parent restriction as well. A fresh domain starts with a clear flag. Successful
exec sets the flag for the rest of the domain's lifetime. Failed exec leaves it unchanged.
Slot 189, `SYS_DOMAIN_EXECUTED`, reads this flag with `DOMAIN_INSPECT`. Existing status and
monitoring structures keep their original layouts. The query exposes no address or command data.

The Process Service already holds the inspected domain handle. For a parent changing a child's
group, sample the flag after validating both records. Serialize the decision with the other
managed requests in the service loop. A concurrent exec that commits after this observation
allows the group change to precede it. Preserve reply rollback and reject failed inspection.
Report an executed child as `EACCES` and keep `EPERM` for session and group restrictions.
Self-directed changes remain independent of exec history.
