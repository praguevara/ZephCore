# ztc ADR 0035 — BBS release policy

Local posts occupy fixed-size records. See ztc ADR 0037 for the volume-based cap. At 90% volume usage or when a board
reaches its record cap, reuse its oldest unpinned record. Reuse deleted
records first. Refuse an append under pressure if no such record exists.
Keep the atomic file replacement and never reclaim other boards, mail or
media to accommodate a write. Rotation bounds growth but does not compact
a file or guarantee enough free space for its replacement. Shared boards
retain their independent 32-post convergence rule (ztc ADR 0034).

Release builds omit media to recover static memory. Keep the optional
implementation and its host tests. Do not mount a BBS on the settings
filesystem. A port needs a dedicated partition outside both OTA slots,
a migration plan and measured RAM, stack and power-loss tests.

Public announcements are off by default. When enabled, count locally
submitted posts only, including local submissions to a shared board.
Never include titles, author names, bodies, mail or imported posts.
Group notifications for five minutes or 24 hours from the first post.
A change in mode or access, restart or BBS shutdown discards the
in-memory batch. Do not send on a private BBS. Use the existing MeshCore
Public key and the repeater's normal scoped flood and airtime scheduling.
A lost announcement is not retried.
