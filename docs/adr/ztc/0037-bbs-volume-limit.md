# ztc ADR 0037 — Bound local post files by the mounted volume

The variable record format in ztc ADR 0038 supersedes the fixed record counts below.

A local post update atomically replaces a complete board file, so a second
copy must fit while the original still exists. Keep the existing record format
and share free blocks between boards. Never reserve a full file up front.

Use the smaller of the configured index length and the number of records that
fit in 10% of the mounted volume after subtracting two allocation blocks and
one file header. This budgets for the temporary copy and filesystem overhead.
It cannot guarantee success under fragmentation or concurrent storage use.
A failed geometry query refuses the write without evicting posts. At 90% usage
or the file limit, reuse a deleted slot or replace the oldest unpinned record
in the target board. Other boards, mail, shared records and pinned messages
are never evicted to satisfy a local post. This refines ztc ADR 0035.

Keep one reusable index of slot, valid/pinned flags and sequence. Its backend
reads the whole board sequentially on first access, then serves page requests
without re-opening the file for every record. Local changes invalidate it.
The index occupies 8 bytes per slot, 512 bytes on Lite and 16 KiB on full
builds. External BSS holds it when available. The read buffer stays internal.
Truncated boards or counts larger than the compiled index stop the store.
A previous firmware with a smaller bound can hide or overwrite posts beyond
its limit. Back up the volume before a downgrade.
