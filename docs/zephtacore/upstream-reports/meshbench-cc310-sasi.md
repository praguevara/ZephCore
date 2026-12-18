# MeshBench 0.5.0: the CC310 model cannot run Nordic's nrf_cc310 (SaSi) runtime

Draft for the MeshBench project. Not filed.

## Summary

Official Meshtastic for the nRF52840 encrypts channels with keys of 16 bytes or less, the default channel `AQ==`
included, on the CryptoCell-310 through Adafruit_nRFCrypto, which links Nordic's closed nrf_cc310 (SaSi) runtime.
Under MeshBench the library never initialises, so every AES call fails and the frames go out unencrypted as zeros:
the peer logs `Can't decode protobuf reason='zero tag'` and `Invalid protobufs ... (bad psk?)`.

## Evidence (Meshtastic 2.7.26.54e0d8d, RAK4631, macOS arm64)

1. `sysbus LogPeripheralAccess cryptocell true` on both nodes, default channel: the only accesses during a whole
   run were reads of 0x910 (`CRYPTO_BUSY`, 0) and repeated reads of 0x928 (0). No register was written, no DMA started,
   and `MESHBENCH_CC_TRACE` stayed empty.
2. `SaSi_LibInit` (0xA3EF8 in `firmware-rak4631-2.7.26.54e0d8d.elf`, debug-elfs zip SHA-256
   `a734410efaf063fb82dd0bcc8ba4fd3c7825a02e216b598d3685215132816629`):

   ```
   a3f18: ldr r2, =0x5002b928 ; ldr r2,[r2] ; lsrs r2,r2,#24 ; cmp r2,#0xf0 ; bne -> return 5
   a3f30: ldr r1, =0x5002ba24 ; ldr r1,[r1] ; cmp r1, 0x20e00000      ; bne -> return 6
   ```

   0xA24 is `HOST_SIGNATURE` in Arm's `dx_host.h` (cryptocell-312-runtime); 0x928 is not in the CC312 map.
3. Answering 0xF0000000 at 0x928 and 0x20E00000 at 0xA24 in a scratch copy of `CryptoCellSymmetric.cs`: `SaSi_LibInit`
   passed (writes to `HOST_ENDIAN` and `HOST_IMR` followed), then `getTrngSource` wrote `SRAM_ADDR` 0xF04 = 0 and
   `SRAM_DATA` 0xF00 = 0xFA12FA12 and polled `SRAM_DATA_READY` 0xF08 until the model logged
   `cc310 stalled: 100000 reads of 0xF08`. The RNG code also uses 0x100 to 0x140 and 0x1C4 to 0x1D8 (`RNG_IMR`,
   `RNG_ISR`, `RNG_ICR`, `TRNG_CONFIG`, `RND_SOURCE_ENABLE`, `SAMPLE_CNT1`, `TRNG_DEBUG_CONTROL`, `TRNG_SW_RESET`,
   `RNG_BUSY`, `RST_BITS_COUNTER`, the BIST counters). Only the top byte of 0x928 is known from the binary; 0 was used
   for the rest.

## Expected

The identification registers, the TRNG (entropy words, valid flag and interrupt status) and the CC internal SRAM port,
so that `SaSi_LibInit` and `CRYS_RndInit` complete. Whether the SaSi AES sequence then matches the existing AES model
was not reached; it should be checked byte for byte against AES-128-CTR with Meshtastic's nonce (packet id, then
sender node number, little-endian).

## Effect on ZephtaCore

The default-channel interoperability case is not simulated; it stays on the physical bench.
