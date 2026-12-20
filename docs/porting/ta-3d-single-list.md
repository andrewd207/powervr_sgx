<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright © 2026 Andrew Haines -->
# One page list for the TA and the 3D (SGX544): a design

**Built in parts:** the kernel's small form (§8) and the microkernel's late release (§9), both
off by default. Labels: **S**, the original driver does it (prose in
research/runs-2026-12-19/overlap-spec/FINDINGS.md); **O**, seen on our hardware; **U**,
unknown, with the test that would settle it.

## 1. The idea

The hardware's page manager (DPM) has one free list and one count of pages in use. The TA
takes pages from the list's head, and the 3D returns them at its tail.

- **Today** every scene's start rebuilds the list in memory, loads it and sets the count to
  0. That is right only if nothing is in flight. With overlap the 3D before it still
  returns pages into the list and count just reset.
- **The single list** loads the list once and then leaves it alone. Takes and returns
  balance by themselves, over any number of scenes, so there is nothing to reset and no
  moment at which a reset can go wrong. This is what the original driver does (S, §2.3).

## 2. What changes

| step | today | single list |
|---|---|---|
| PB | two halves, scenes alternate | one range, any scene takes any free page |
| list in memory | relinked by the CPU for each scene | written by the CPU at the load alone; then the DPM's |
| TA side load (0x0618, 0x061c, 0x0648, 0x0638, thresholds, 0x0684 = 1) | every scene | the first scene after the PB's creation, a microkernel start, or a power-up |
| 3D side load (0x0600, 0x0604, 0x064c, 0x0660, 0x0680 = 1) | every hand-over | the first hand-over after a TA side load |
| 0x063c = 3 (page release) | at the 3D's set-up | 0 at the set-up; 3 and the commit at the render's end (S, §1.5) |
| DPM slot (0x0630) | 8 for every scene: TA and 3D both on slot 0 | the TA on the slot the 3D isn't using, by read-modify-write (S, §2.1) |
| slot 1's state page (0x0674) | never written | the scene's state page, when it is on slot 1 |

A marker in the kernel (`pb->loaded_gen`, the microkernel generation the list was loaded
in) decides whether a scene loads. One marker is enough: the device has a single PB, shared
by every client (`pvrsgx_pb_get()`). The original needs three because each process has its own.

**The kernel must stop writing the list.** `pvrsgx_pb_freelist_reset_range()` in
`scene_begin()` goes: after the load the entries belong to the hardware, and a relink would
put pages that the 3D still reads back into the TA's hands.

### Order of work

Each step is a commit of its own, behind a switch, and is tested alone, serial first:

1. the release at the render's end, in serial mode with today's reload;
2. the opposite slots, in serial mode: scenes alternate 0 and 1;
3. the list loaded once, in serial mode;
4. the three together in mode 2, and `sgx544_pb_halves` no longer needed.

Step 3 can't come before step 1 in mode 2: with the release on from the start (0x063c = 3),
the 3D's returns and the TA's takes interleave freely. Whether the DPM allows that on one
list is U; the original never does it outside the release.

## 3. Memory

| | pages | size |
|---|---|---|
| one PB (the default, overlap off) | 0x1022 | 16 MiB |
| two halves (overlap today) | 0x2044 | 32 MiB |
| single list | 0x1022 | 16 MiB, or any size up to 0x8000 pages |

The single list saves 16 MiB and is also more flexible: one large scene may use all that
the small one beside it leaves, where a half is a hard limit for each.

**The size needed** is the two largest neighbouring scenes together. Scenes measured so
far are small: 0x37 pages for a test scene (O, dpmq), and 153 for a 2048x1200 scene on
another board (docs/STATE.md), against 4130. 16 MiB is enough for both until a heavy GL 2.1 client shows
otherwise; `pvrsgx_ta_hang_log()` gives the count when it does.

## 4. Running out of pages, and partial renders

The SGX544 path has no out-of-memory handling today, serial or not: the TA waits, the
finish wait times out, and the GPU is reset. The single list neither needs nor gives a fix,
but it changes what can happen:

- **A shortage can now come from the neighbour.** The TA may run dry only because the 3D
  beside it hasn't released its pages yet. That is not an error: the pages come back when
  the 3D ends.
- **So the first step of handling is to wait** (S, §3): pause the TA (0x0a74 b0), let the 3D
  end and release, reload the TA side from the live counters, resume (0x069c = 1). In our
  driver the TA stage polls for its finish, so it can see EVENT_STATUS b1 or b2 there.
- **If no 3D is running**, the scene alone is larger than the PB. The original then grows
  the thresholds once, and after that renders what it has (a partial render: 0x063c = 2, the
  TA's state moved to the other slot, colour and depth stored and loaded back).
- **Proposed first version:** the wait, then a clean failure with its own message. A partial
  render is a project of its own: it also needs the depth and stencil store and load
  mid-scene. Until then a scene over the limit fails as it does today, only with the cause
  named.
- **Reload from the live counters** (0x061c from 0x0700, 0x0648 from 0x0710, 0x0638 from the
  high halves of 0x0724 and 0x072c) is the one place where live values are right: the TA is
  paused and the 3D is idle, so nothing moves.

## 5. Recovery after a reset

A reset loses the hardware's list and count, and with them which pages were in use. Nothing
in flight survives a reset either, so every page is free again:

1. the microkernel restarts and `sdev->fw_gen` goes up (already so);
2. the next scene sees that `pb->loaded_gen` isn't `fw_gen`, relinks the whole list in memory
   and loads both sides, the count 0;
3. slots and their owners are cleared; slot 0 is taken first.

This is `pb_rearm()`'s rule for the render path, extended to the marker. Two more cases
need the same treatment:

- **Runtime power-off.** The DPM's registers are lost. The GPU is idle then, so a reload
  from scratch is safe and simpler than the original's save and restore (S, §2.3).
- **A TA stage that failed without a hang of the 3D beside it.** Today's path resets the
  whole GPU, so it is covered by the rule above.

**A leak is the new risk.** Today a lost page is back at the next scene's reload. With one
load for good it is gone until a reset. Serial runs already show pages that stay counted
after a render: 4 of 0x37 for the test scene (O). On another board the same sign, 82 of 153,
came from a terminate region smaller than the target, and was 0 once that was right
(docs/STATE.md). The reload hides them now. If they are really lost, 4130 pages last about 1000 small scenes, which is
under a minute. **This must be settled first** (U1 below).

A backstop either way: when the GPU is idle at a scene's start, a list whose count isn't
near 0 is simply reloaded. An idle moment comes often enough on a desktop, and the load
costs nothing there.

## 6. Unknowns, and the test for each

| | question | test |
|---|---|---|
| U1 | Are the 4 pages left after a render lost, or returned by the release at the end? | step 1 alone, serial, `sgx544_ta_dpm_log=3`: the count after each of 100 renders, and the terminate region against the target |
| U2 | Does the release at the end work with our microkernel? It already commits a non-zero 0x063c there, but waits for a pages-freed event first, which a 3D with 0x063c = 0 may never send (every render hung with `sgx544_ovl_dealloc=0`) | needs a microkernel change: after the render's end, write 3, commit, then wait for the event |
| U3 | Do opposite slots work, with slot 1's state page in 0x0674? | step 2, serial, scenes alternating; hashes against slot 0 |
| U4 | What do 0x0664's three bits need to be when only one side is loaded? | the original's rule (S, §2.3) first |

U2 means a new microkernel image, the only part of this that isn't kernel work alone.

## 7. Size and recommendation

About 200 lines in the kernel (the marker, the slots, the two moved writes), 20 to 30 in the
microkernel, and KUnit tests for the marker and the slot pick. The riskiest part is U2, since
each mistake there hangs every render.

A start count for each scene was tried first and isn't enough (ta-3d-overlap.md §12).

## 8. The small form: one list, loaded when idle

`sgx544_ovl_one_list=1` (default 0, for `sgx544_overlap=2`) is the part of this design that
needs no microkernel change:

- A scene beside a running 3D writes nothing to the free list's registers or memory. It goes
  on at the live head, with the live count.
- A scene that finds the GPU idle loads the whole list as new, as serial mode always does.
- The 3D returns its pages as today, from its start (0x063c = 3), to the end of the same list.

**Pages of two scenes stay apart** because a page has one place: the TA takes at the head,
the 3D returns at the end, and the list is never relinked while either is in flight. So the
TA reaches a page of the 3D beside it only after that 3D has returned it.
`sgx544_ovl_list_check=1` tests this at every hand-over, when neither phase runs: from the head
to the end, no page twice, none outside the buffer, and as many missing as the count says.

**Limits**

| case | what happens |
|---|---|
| Near the buffer's end | Over half the pages in use at a hand-over: the next scene waits for an idle GPU and loads. The buffer has twice the size asked for (32 MiB by default, as with the halves), so a scene beside a 3D finds at least the size asked for, the same promise as serial mode |
| One scene larger than that | As in serial mode: no partial render, the finish wait times out |
| Two busy clients, never idle | After 256 scenes on one load the next scene waits for an idle GPU. This also brings back pages that were lost without the count showing it |
| Reset | The microkernel run is remembered with the load; after a new one the next scene loads |
| Runtime power-off | The GPU was idle, so the next scene loads |
| Not enough room for twice the size | Neither halves nor one list: no overlap |

The wait is for the last job sent, which is on the GPU and ends or is reset, so it can't
deadlock. Other scenes that come meanwhile wait for the same.

**Result:** the pages of two scenes do stay apart, but the DPM can't take from a list while the
3D returns pages to it (ta-3d-overlap.md §12). The small form needs the late release below.

## 9. The late release: the microkernel's part

`UK_XR_RELEASE_AT_END=1` builds an SGX544 image whose render form keeps the 3D's pages until
the render has ended (step 1 of §2, unknown U2):

- **Kick:** 0x063c = 0, so the 3D returns nothing, and only the end of render is waited for.
- **End:** both cores' ISP idle, then 0x063c = 3 and its commit (0x06a4 = 1), a wait for
  EVENT_STATUS b0, 0x063c = 0, then the job completes as before.

The kernel needs no change: it doesn't write 0x063c between the kick and the end. The image
declares build variant bit 17, which the driver ignores. `sgx544_fw_name` loads it under its
own name.

**The baseline.** The installed image (md5 90bcc527) was rebuilt byte for byte: today's source
with `UK_XFER_CONST_DROP=0x63c,0x480 UK_TA_FINISH_GUARD=1 UK_USSE2_GUESS=idf`, packed with
features 0x82 (the build's own 0xc2 also names the cache invalidate), and the sgx2-asm of
2026-12-11. Later assemblers refuse register-pair tests with an odd register, which the
microkernel's source has.

**It isn't enough beside a TA.** Serial and unforced overlap are right, and so are forced waits
of 1, 2, 3, 4, 6, 7, 8, 10, 12 and 15 ms (one run each). With 5 ms the release lands in the
next scene's kicks, and every run broke the list (§10).

## 10. The release between the TA and the 3D, and the lost end

Two faults were left, both made by the 5 ms wait, and each has its own fix.

**The release lands in a TA.** The first bad list is that of the scene whose kicks the release
fell into. `UK_XR_RELEASE_BY_HOST=1` builds an image whose render form completes at the end of
render and never returns the pages; feature bit 18 tells the driver. `scene_release()` returns
them (0x063c = 3, 0x06a4 = 1, a wait for EVENT_STATUS b0, 0x063c = 0):

- before the next hand-over, when that scene's TA has finished and the 3D before it has ended;
- at the start of a scene on an idle GPU, before the list's load;
- not at all after a reset, which loads the list as new.

So neither a TA nor a 3D runs while pages come back. The pages of two scenes are in use at
once, until the second scene's hand-over.

**The render's end gets lost.** With that image every list was right, and the 3D still hung.
The GPU was idle (CLKGATESTATUS 0) and both cores had the end of render (EVENT_STATUS b18),
but the microkernel waited for it. Its dispatcher acknowledges TA_FINISHED (b13) and the
render's end from one snapshot and then branches to one handler, TA_FINISHED first. For a TA
that the host ran, `UK_TA_FINISH_GUARD` ended the task there. A render's end that came with
it was acknowledged and never handled. `UK_TA_FINISH_CHAIN=1` goes on to the snapshot's other
events. With overlap off no TA runs beside a 3D, so the two can't come together.

jellyfish, 800x600, 105 frames a run, the one list, a 5 ms wait. A run is right with no hang,
every frame's hash as with overlap off, and every list right:

| image | right runs | what went wrong |
|---|---|---|
| release at the end (§9) | 0 of 5 | hangs, broken lists |
| the same, 0x0664 = 0 after the hand-over (`sgx544_ovl_one_pb=1`) | 0 of 4 | the same |
| the same, 0x0630 b1 for slot 1 (`sgx544_ovl_slots=1`) | 0 of 1 | 3 hangs of the 3D, pages not returned |
| release by the host | 0 of 2 | one hang of the 3D each, every list right |
| release by the host, and the end kept | 8 of 8 | - |

**Slots (U3).** 0x0674 reads 0 after a write on this chip, the GPU idle or not. Slot 1 then
used page 0, so opposite slots could not be tried. They are not needed for the above.
