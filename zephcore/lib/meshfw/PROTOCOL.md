# meshfw frames, version 1

Payload of a `RAW_CUSTOM` packet, zero-hop or direct-routed, at most **162** bytes, little-endian. The first byte is the type; anything else
is not ours. `ctr` changes with every frame sent, so that no repetition is byte-identical (stock MeshCore remembers 160 packets and drops
repeats). It carries no meaning. Frames with a wrong length, unknown flag bits or set padding bits are ignored.

Why 162: a stock companion exchanges frames of at most 172 bytes with its host (176 in current versions). `CMD_SEND_RAW_DATA` spends 2 bytes
and the path (8 bytes: 4 repeaters with 2-byte hashes), `PUSH_CODE_RAW_DATA` spends 4. So 172 - 2 - 8 = 162. One constant follows from it: a piece is **152**
bytes (19 tags of 8 bytes), `ZOTA_CHUNK`.

| Frame | Bytes |
|---|---|
| QUERY `D1` | 0 type, 1 ctr, 2 flags, 3 asker[4], 7 product[4], 11 from-hash[4], 15 version[4], 19 way back (1..9) = 20..28 |
| OFFER `D2` | 0 type, 1 ctr, 2 flags, 3 holder[4], 7 manifest (131..155) = 138..162 |
| WANT `D3`  | 0 type, 1 ctr, 2 flags, 3 package[4], 7 holder[4], 11 asker[4], 15 way back (1..9), then bitmap (1..120) |
| PIECE `D4` | 0 type, 1 ctr, 2 package[4], 6 place[2], 8 data (1..152) = 9..160 |
| HELLO `D5` | 0 type, 1 ctr, 2 flags, 3 node[4] = 7 |

* **Way back**: MeshCore's `path_len` byte, `(hash size - 1) << 6 | count`, then the hashes, 8 bytes at most, the repeater nearest to the holder first.
  The answer is sent over exactly this path. 0 = zero hop. It has to be inside the frame because repeaters remove themselves from the packet's path.
* **Node id**: 32 random bits, made once and kept in the state pages. Not the mesh identity, proves nothing.
* **product**: first 4 bytes of SHA-256 of the product string. **from-hash**: first 4 of SHA-256 of the running image.
* **package**: first 4 bytes of SHA-256 of the manifest body.
* **Piece order**: top tag pages, tag pages, patch chunks, each ascending. A *place* is the number in that order.
* **WANT bitmap**: bit n (byte n/8, bit n%8) set = place n is missing. Trailing zero bytes are left out.
* **flags**: bit 0 the sender runs an unconfirmed release. HELLO only: bit 1 "I am about to install, does anyone object?",
  bit 2 "my trial is over".

## Exchange

1. QUERY. A holder of exactly that version waits 1 to 8 s at random and sends an OFFER, unless it hears the same package offered.
2. The asker checks fields, then signature, then clears its store, and sends WANT to that holder.
3. The holder waits 10 s, collecting WANTs (bitwise or). If at least half of all pieces are wanted it sends its OFFER once more,
   for listeners that missed it (zero hop only). Then each wanted piece once, tag pages before chunks. A WANT heard during the round adds to it.
   WANTs with different ways back are served one after the other (two at most, the others ask again later).
4. A target that misses something after the round, or misses a tag page during it, sends WANT again. After every third WANT without a piece
   it also sends a QUERY and takes whichever holder answers. The waits grow; progress is kept.
5. A node with the same build stores what it overhears, on whatever hop. It never sends QUERY or WANT for it.
6. HELLO when a trial starts, every hour during it and three times when it ends, and before installing. An announced trial is forgotten
   after 3 hours without another. A node in a trial, or with a lower id and also about to
   install, answers HELLO. The installer waits 30 s for objections.
   Who hears the question remembers it for 20 min, because the asker cannot object while it swaps images.

## A holder without state (PC tool behind a stock companion)

It needs the package file and a 32-bit id. The shortest valid WANT has 17 bytes. QUERY for its product, from-hash and version: answer OFFER. WANT with its id: replace the list of
wanted places by the bitmap, wait 10 s, send tag pages, then chunks. A new WANT may simply replace the list. Nothing else is needed: the target asks for
whatever is missing, and looks for another holder when this one stays silent. Vary `ctr`. Between two frames wait at least
`(hops + 1) * (2 * airtime + 1 s)`, and `airtime * (hops + 1) / duty` on average.

## Limits

A routed frame counts `airtime x (repeaters + 1)`, and nothing is sent for `2 x that + 1 s per hop`. Routes are limited to 4 repeaters and patches of 20 KB unless `force`.
Every frame waits until the node neither sends nor receives nor has anything else queued; listening before talking (CAD) is left to the
radio, as for every packet. The air time of the last 60 minutes, this frame included, is at most `fw.duty` (5 %) of the shorter of 60
minutes and the up time. Pieces are spread evenly at that rate, with 0.3 to 0.9 s between them. A holder sends at most twenty times the
pieces of its package per 24 h of up time.

## What the frames do not prove

Nobody is authenticated except the signer of the manifest. Whoever is in range can ask a holder to transmit (bounded by the
limits), claim a trial (blocks installing for 3 h each time, or until `force`) and jam. A packet routed over other nodes looks the same as a zero-hop one at its last
hop; the core cannot tell. Nobody can make a node store or install anything a release key did not sign.
