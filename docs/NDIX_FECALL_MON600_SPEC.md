# NDIX ND-500 `fecall` / MON 600 Interface Specification

The ND-100 front-end (fe) call interface, which NDIX uses as MON 600 (octal, = 0x180 = 384 decimal) for its
disk, console and start-up I/O. nd500x carries it out in `src/cpu/nd500_fecall.c`.

Kernel source: `$NDIX/kernel/MASTER/`. All facts source-cited.

## 0. Type sizes / struct packing (pcc-nd500 macdefs.h)

`SZCHAR 8, SZSHORT 16, SZINT/SZLONG/SZPOINT 32; ALL alignment = 8 bits (1 byte)` →
**byte-packed, zero padding**. `short`=2, `long`/`int`/pointer/`naddr_t`=4, `char`=1.
`naddr_t = int` = 4 bytes (`h/types.h:46`).

## 1. FE_INIT — struct _init_rpk (response, 320 bytes), `machine/if.h:66-80`

| Field | Type | Off | Notes |
|-------|------|-----|-------|
| completion | short | 0  | 0 = success (nonzero → kernel death()) |
| howto | long | 2 | boot flags |
| rootdev | long | 6 | cast to dev_t(16b) @machdep.c:818; **0 = di0a** |
| condev | short | 10 | console minor dev |
| spst | long | 12 | ND-100 WORD addr (kernel htob's ×2) |
| scont | long | 16 | word addr |
| sndix | long | 20 | word addr |
| stext | naddr_t | 24 | word addr |
| sdata | naddr_t | 28 | word addr |
| sstack | naddr_t | 32 | word addr |
| sfree | naddr_t | 36 | word addr |
| sbuffer | naddr_t | 40 | word addr (NOT transcribed by feinit) |
| sphys | naddr_t | 44 | word addr |
| private | long | 48 | **raw ND-500 BYTES, NOT htob'd**; must be NONZERO |
| cputype | short | 52 | |
| s3_vers | short | 54 | |
| sharedseg | long | 56 | word addr |
| contigno | short | 60 | |
| pageno | short | 62 | |
| booted | char[256] | 64 | boot file name |

Command `_init_cpk` (22B, `if.h:58-64`): ux_vers short@0, cxb0 long@2, trcxb long@6, trdata long@10, intvec ptr@14, trapvec ptr@18.
FE_INIT call: device=0x00000000, request=`QF_SYNC<<16|FE_INIT`=**0x00010001** (machdep.c:120-121). Uses `_feinit_fecall` which SKIPS packet-addr conversion.

Transcription `machdep.c:816-831`: every memory field htob'd (×2) to bytes; `private` stored raw.
- `firstaddr = (sfree_bytes - private)/NBPG` (machdep.c:205), NBPG=2048 → `private ≈ scont_bytes` (kernel contiguous byte base) for a valid low pageframe index.
- `private` MUST be nonzero: `dton` returns 0 when private==0 (locore.c:1475), zeroing all DMA addrs.
- In the DMA round-trip `private` CANCELS (kernel adds it, emulator subtracts it), so any consistent nonzero value works as long as the emulator uses the SAME value it reported.

## 2. Addressing (ND-500 phys byte ↔ ND-100 word)

`htob(x)=x<<1`, `btoh(x)=x>>1` (param.h:52-53). `dton(x)` (locore.c:1471): `private==0 ? 0 : (phyladr(x)+private)/2` = ND-100 WORD addr.
Packet/DMA addresses passed to MON 600 are ND-100 word addresses.
**Emulator invert:** `nd500_phys_byte = word*2 - private`. Physical-mapped kernel VA adds Physbase 0x10000000.
Confirmed by `trap.c:1232`: `errpkt = id_resp_pkt*2 - private + 0x10000000`.

## 3. FE_READ (async) — `io/di.c:415-419`

cpk `_read_cpk_disk` (12B, if.h:217-221): **nbytes long@0, physaddr naddr_t@4, devaddr long@8**.
rpk `_read_rpk_xxxx` (8B, if.h:236-240): **completion short@0, status short@2, nbytes long@4**.
- `physaddr = dton(bp->b_un.b_addr)` (ND-100 word addr of DMA buffer).
- `devaddr = daddr * (DEV_BSIZE/ssize)`; daddr in 1KB blocks; devaddr in `ssize`-byte sectors.
- DEV_BSIZE=1024 (h/param.h:144). ssize = per-disk sector size from FE_OPEN.
- **Disk byte offset in image** = `devaddr * ssize` = `daddr * 1024`.
- **DMA target ND-500 phys byte** = `physaddr*2 - private`.

## 4. ASYNC completion

FE_READ/FE_WRIT/FE_DCTL are **async**: `distart` issues the fecall and returns without sleeping;
caller `bread → biowait` sleeps until `B_DONE` (ufs_bio.c:452). `B_DONE` set only by `biodone/iodone`,
called only from `diintr()` (di.c:625), reached only via an ND-100 INTERRUPT:
`_intvec (locore.c:768) → dispatch(idp) (trap.c:602) → (*fr_intr)(sub)=diintr → iodone → B_DONE → wakeup`.

**A synchronous packet-fill+return is NOT enough for disk I/O.** The emulator must, for async FE_READ:
1. DMA data into ND-500 physical memory.
2. Fill rpk: completion=0, status=0, nbytes=count (rpk addr also ND-100 word → invert).
3. **Deliver an interrupt**: present `struct int_descr` (icb.h:16-25) on the IPL queue (`iplp->ip_next`)
   with `id_gen_dev=DISK(1)`, `id_sub_dev=sub`, `id_ipl=IPL_DK(4)`, `id_resp_pkt`=rpk word addr,
   then cause `_intvec`/`dispatch` to run → `diintr` completes the buffer.

**SYNC calls need NO interrupt** (fill rpk + return): FE_INIT, FE_IDEV, FE_OPEN, FE_CLOS, FE_RCON, FE_WCON.

## 5. Request types (`if.h:17-35`), device=`gen<<16|sub`, request=`qual<<16|req`

| Req | Val | Sync | cpk | rpk | login? |
|-----|-----|------|-----|-----|--------|
| FE_INIT | 1 | S | init_cpk 22B | init_rpk 320B | YES |
| FE_IDEV | 2 | S | ipl short@0, pparam long@2 | completion short@0, subdevc short@2 | YES |
| FE_OPEN | 3 | S | format short@0 | completion short@0, devsiz long@2, frmsiz long@6, secsiz short@10 | YES |
| FE_CLOS | 4 | S | dummy int@0 | completion short@0 | no |
| FE_READ | 5 | **A** | nbytes@0, physaddr@4, devaddr@8 | completion@0, status@2, nbytes@4 | YES |
| FE_RCON | 6 | S | physaddr naddr_t@0 | completion short@0 | YES |
| FE_WRIT | 7 | **A** | nbytes@0, physaddr@4, devaddr@8 | completion@0, status@2 | later |
| FE_WCON | 8 | S | physaddr naddr_t@0 | completion short@0 | YES |
| FE_DCTL | 9 | A | operation short@0, format_no short@2 | completion@0, status@2 | no |
| FE_EXIT | 0xb | S | exit_cpk 358B | dummy int@0 | no |
| FE_ERRM | 0xe | — | error_code short@0 | completion short@0 | no |

DISK=1, SIINTR=8, IPL_DK=4. Console device = mx (cdevsw[0]).
rootdev encoding: di major=0, `makedev(x,y)=(x<<8)|y`, `DIUNIT=(minor&0370)>>3`, `PART=minor&07`.
rootdev=0 = di0a; swapdev = minor+1 = di0b.

**Minimum to reach login:** FE_INIT, FE_IDEV, FE_OPEN, FE_READ(+interrupt), FE_RCON, FE_WCON.

## 6. How the completion interrupt is delivered

ND-500 interrupt: on an interrupt the microcode saves the live context into cxbtab[level], sets
IP_CURR, jumps to `_intvec` (raw vector, NOT ENTT). `_intvec` (locore.c:768): reads `_iplp`, sets up
_Kstack, reads IP_NEXT (word addr of int_descr), maps it into the shared seg
(idp_byte = (ip_next_word<<1) - _shseg + _sharebase), calls `dispatch(idp)` -> `(*fr_intr)(sub)` =
`diintr` -> `iodone` -> B_DONE -> wakeup. Returns via `lcntxt $CNTXMASK,cxbtab[old_ipl]` (restore
interrupted context).

Structures (byte offsets):
- `_iplp` = BSS 0x1cb20 (holds POINTER to ipl_rec). ipl_rec: ip_next@0(IP_NEXT), ip_current@4(IP_CURR),
  ip_mask@6(IP_MASK), ip_lock@8(IP_LOCK).
- `_cxbtab` = ABS 0x40000008; cxbtab[ipl] = 0x40000008 + ipl*256. CX offsets (machine/locore.h):
  P@0, L@4, B@8, R@12, I1@16,I2@20,I3@24,I4@28, A1@32..A4@44, E1@48..E4@60, ST1@64, CED@92,
  TRAPNUM@196, BSP@200, TRAPP@204, INFO@208, VADDR@212. CNTXMASK=0x1c3ffff.
- `_intvec` = 0x4ed, `_dispatch` = 0x388b0, IPL_DK = 4, DISK gen = 1.
- int_descr (22B, icb.h): id_next@0(ptr), id_ipl@4, id_s3add@6, id_s3dev@8, id_gen_dev@10,
  id_sub_dev@12, id_flag@14, id_s3func@16, id_resp_pkt@18(naddr_t).

nd500x delivers it at an instruction boundary after the call has returned, when IP_CURR is below the
level of the interrupt and interrupts are on: `nd500_fecall_deliver_interrupt` and
`nd500_fecall_tick`, called from `src/cpu/cpu.c`.

## 7. The disk image

`ND500X_DISK` names the root disk image, and `ND500X_DISK_RW` says what a write does, see
[user-guide.md](user-guide.md). Disk byte offset = `(fs_sector + blkzero(90)) * 1024` for the 8 MB
di70 images.
