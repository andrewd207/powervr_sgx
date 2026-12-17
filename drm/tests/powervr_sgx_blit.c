// SPDX-License-Identifier: MIT
/* Copyright © 2026 Joseph Telaak */

/*
 * Transfer jobs through powervr_sgx: tools/tex's blit builder (sgxtex) writes the
 * background block, the pixel program and the end-of-tile program into client
 * memory, and one SUBMIT_JOBS transfer job with a CMD_TRANSFER stream runs each
 * blit (docs/TEX.md 3 and 10). Every destination byte is checked.
 *
 *   powervr_sgx_blit [-v] [-n rounds] [-T] [-2] [-c] [-C] [-p bytes]
 *
 * -T puts the sampled source in the texture heap instead of the general heap.
 * -2 first runs one round in a process of its own, to its exit, then the rounds
 * in a new one: the second client's programs sit at the first's addresses, so
 * the GPU's caches must not keep the first's (released-context invalidate).
 * -c runs only the clear, -C only the copy (one transfer a round: on the SGX530 only
 * the first transfer after the module loads runs, docs/log 2026-11-30). -p puts that many bytes of general heap before the
 * clear and copy destination, to see where a misplaced write moves.
 *
 * Bring-up flags for a new core (docs/porting/first-output.md), each off by default:
 *   -B bytes   general heap before the background block (moves 3D_REQ_BASE)
 *   -w n       the clear's destination is n x n
 *   -E, -E -E  the end-of-tile program, then the emit task too, is `nop [end]`
 *   -Z         the pixel-event program at the start of the PDS pixel heap
 *   -K         the clear writes 0x12345678
 *   -S words|@file   the clear shader (hex words, low word first)
 *   -X words   the end-of-tile program
 *   -P i=v     PBE word i (4: the sideband)
 *   -Q         o0 of the end-of-tile task points at the PBE words
 *   -t n       DOUTU word 0 b24-31 of the end-of-tile task and the clear
 *   -V w1      a one-DOUTU pixel-event program with this word 1
 *   -W w2, -O bits   the clear's DOUTU word 2, and bits ORed into its word 0
 *   -1 w1      the clear's DOUTU word 1 (default 4)
 *   -A off     an inline clear shader at this offset of the code object (0x140)
 *   -a off     a clear shader with a code object of its own starts this far into it
 *   -G         the pixel-event program in the SGX535's form: its tile word, no emit task
 *   -D         list the destination's nonzero words
 *   --dst-tex  the destination in the texture heap (Mesa's render targets are there)
 *   -g s0,m0,s1,m1,c   the end-of-tile tile word: in0 << s0 & m0 | in1 << s1 & m1 | c
 *   -R x0,y0,x1,y1   render only these tiles
 *   -k mask    the in1 bits that run the ptoff task (default 8)
 *   -j         the ptoff event runs the end-of-tile program too
 *   -Y         the clear as one job per tile
 *   -U bits    ORed into the end-of-tile task's DOUTU word 0
 *   -H         a host-written parameter buffer for tile (0,0) (addresses printed), rendered
 *              through the SGX530 transfer extension (render type 0)
 *   -I off     its region array entry's low bits
 *   -J off=val,...   words poked into it (byte offsets; from 0x3000, the background block)
 *   -L         with -H, a stream and region header for every tile of the 64x64 target
 *   -o words   with -H, the object's own pixel shader (hex words, comma separated)
 *   -q n       with -H, n TSP words per vertex in the object (default 2), its vertex format 0x40 | n
 *   -x word    (SGX530) the textured primary program's DOUTI word
 *   -e i=x,... (SGX530) bits x flipped in word i of the end-of-tile program
 *   -i n       the pixel-event program's task words get b24-31 = n (the clear's are left alone)
 *   -h words   (SGX530, with -P) instructions before the limm end-of-tile program
 *   -u off     with -o, the object's shader at this offset (below 0x200) of the main shader buffer
 *   -z         with -o and a source, the object's program also samples it (ignored by its shader)
 *   -y word[:or[:first]]   with -o, its primary PDS program also issues a DOUTI with this
 *              iterator word; or: ORed into its DOUTU word 0; first: the DOUTI before the DOUTU
 *   -F val     tile (0,0) of the clear's destination starts as val, not 0
 *   --fill=v   (to test) the clear's whole destination starts as v, not 0, so a PBE write of
 *              zeros shows; -D then lists the words that aren't v
 *   -M w0,w1,w2,w3[,ctl]   the end of tile DMAs these into pa0-pa3 (ctl default 0x80000003)
 *   -l n       tiles 2^n pixels wide (the SGX544's default 4; its width is open)
 *   -N         (USSE2) programs end with `nop [end]` alone, not `fa440700; nop [end]`
 *   -r n[,sec,pri]   (SGX544) the background block's PDS words carry their data rows at bit n
 *              (default none: only the program's device address >> 4); with sec and pri,
 *              those values at bit n in word 0 (the secondary) and word 2 (the primary)
 *   -s addr    (USSE2) the clear task first stores 0x600dc0de at addr, before its loop; 0: a
 *              page of the test's own, read back and printed after every clear
 *   -b name[=v],...   (SGX544) transfer forms to test, each off by default; "all" is every one
 *              below; v replaces a candidate's value where it has one:
 *     pctl[=v]   the background block's word 1 (pixel control) is v (0x0801e000)
 *     rows28     as -r 28,0,1: rows field at bit 28, 0 in the secondary's word, 1 in the primary's
 *     obj        the background as an object, the SGX530's form (sgxtex bg_object)
 *     doutu      DOUTU word 1: 0xa in the primary program (unless -1), 0x2 in the secondary
 *     pri[=v]    the primary program as 12 data words, then its code at +0x30: word 0 DOUTU
 *                word 0, 1 DOUTU word 1 (0xa unless -1), 4 v (0x0000f800), 6 the destination's
 *                address, 7 the 3D request base, 8 0x000e0e00, 9 0xcc03f03f
 *     sec        the secondary program as DOUTU word 0, 0x2, 0, 0, then its code at +0x10
 *     rows3      the pixel-event program's data as 3 rows (transfer word 10), code at +0x30
 *     tile32     tiles counted as 32x32 (last tile 0x00010001 for 64x64) unless -R
 *              The transfer words the client doesn't send (43, 44) are the driver's
 *              probe_xfer (tools/first-output/sgx544_xfer_candidates.sh); -b prints them.
 *              Word 11, the 3D's 0xa64, is the core table's now and needs no probe.
 *   -f i=v,... (SGX544) word i of the primary PDS program in memory (after its layout) is v
 *   -d i=v,... (SGX544) the same for the secondary program (i < 16)
 *   -m i=v,... word i (< 24) of the background block is v
 *   -5 [r3[,r4[,r5]]]   (SGX544, to test) the end-of-tile task as `fa440700`, six limms and an
 *              emit to the pixel back end that ends the task: r0 EOT_R0_RENDER (0x00310000),
 *              r1 the destination's address, r2 0x1f, r3 (default 0; "s" the destination's
 *              address), r4 (default 0), r5 (default (w - 1) | (h - 1) << 12; "0" for 0); the
 *              emit is
 *              the event task's with l21-25 = 25, h18 set and h0-15 clear; the limms carry
 *              [skipinv] (h23)
 *   -6[n]      with -5 (implied) and -s 0: the end-of-tile task first stores 0xe0e0e0e0 at the
 *              probe page + 0x100 (limm r0, limm r1, st, wdf; read back after the clear);
 *              n b0: after fa440700 instead of first; b1: st and wdf with h23 set too (to test)
 *   -7[m[,c]]  (SGX544, to test) the pixel-event program builds the end-of-tile task's DOUTU
 *              word 1 from in0 on every event: 12 data words (word 0 the task's word 0, word 6
 *              m, word 7 c), then ds0[0x30] = word 0, ds0[0x31] = (in0 & m) | c, DOUTU
 *              ds0[0x30], ds0[0x31], word 3 (0), HALT; m defaults to 0xffffffff, c to 0
 *   -3         (SGX544, to test) the pixel PDS programs' buffers (secondary and pixel event,
 *              primary) also mapped at their addresses | 0x80000000, in the general heap: a
 *              background whose pixel control has b13 or b14 fetches its program there
 *   -i n       also sets the task's DOUTU word 0 b24-31 in -V's and -7's programs
 *   --eot k=v,...   (SGX544, to test) the end-of-tile emit's registers and words, for -5 and
 *              --pe3: r0..r5 (--pe3 keeps its own r4), lo and hi (the emit's two words)
 *   --pe3[=k=v,...]   (SGX544, to test) the pixel-event program of sgx544-a31.md "End of
 *              tile": two branches on hardware conditions (default cc 3 and cc 4, each with
 *              b23; data laid out as the pe3_program comment says) choose path A (neither:
 *              DOUTU A.w0 w1a w2a), B (the first: B.w0 w1b w2b)
 *              or C (the second: C.w0, (in0 & m) | c, w2c). A, B and C are three end-of-tile
 *              tasks as -5's (8 temporaries; r4 0, 1, 0), each first storing its marker
 *              (a0a0a0a0, b0b0b0b0, c0c0c0c0) to its page of a report buffer and counting its
 *              runs there; the counts are printed after the clear. Keys:
 *                force=a|b|c   that path on every event (the others' branches never taken)
 *                cc0, cc1, inv0, inv1   the branches' conditions and b23
 *                tb            added to the branch targets (they count from the first code word)
 *                w1a, w2a, w1b, w2b, m, c (c=task: C's task word), w2c (default 0x100)
 *                douta=n       DOUTA first: 1 in0 to pa0, 2 in1 to pa0, 3 in0 to pa0 and in1
 *                              to pa1; each task logs pa0 and pa1
 *                c2=1          C's DOUTU straight from the data: words 8, 9 (w2c as its word 1), 3
 *                w1a=task etc. the path's own task word as that DOUTU word
 *                s1=f, s2=f    A's word 0 built by an OR from S1 operand f (with ds1[0]) or S2
 *                              operand f (with ds0[1]), into ds0[0x30]: which data word an
 *                              operand reads (A runs only if it holds A's task word)
 *                fill=mask     A's task word in the data words of mask (b0 word 0 .. b11)
 *                r<i><t>=v     task t's (a, b, c) emit register r<i> (0-5): a value, s the
 *                              destination's address, e its extents, x --tex's source, p its
 *                              pitch as r2 takes it (r4a etc. as before)
 *                bare=1        the tasks are fa440700, their limms and the emit (or nop [end])
 *                              alone: no marks, counts, logs or wdf, so no task report
 *                lo<t>=v, hi<t>=v   task t's emit words (default the common ones); nr<t>=n
 *                              only r0..r<n-1> loaded before its emit (default 6)
 *                dump=1        each task first stores r0-r3 and pa0-pa3 as it starts (at its
 *                              page + 0x800; printed), and doesn't count
 *                count=0       no counting (one store per task)
 *                temps=n       the tasks' temporaries (default 8)
 *                r4a, r4b, r4c each task's r4; emit=mask  which tasks emit (b0 A; default 7)
 *                shl=n, shr=n  C's word 1 from in0 shifted first: ((in0 << n) & m) | c
 *                cin=n         C masks input n (0-3) instead of in0
 *                seq=1         the tasks log the order they ran in (A's page + 0xc00; printed)
 *                emit2=1       each emitting task emits twice, the first without end
 *                lo=v, hi=v    the emit's two words, as --eot lo, hi
 *   --each=keys/keys/...   (SGX544, to test) round r of the clear (-n raised to their number)
 *              takes --pe3 keys r (mod their number) over the --pe3 and --eot settings; implies
 *              --pe3; each round prints its keys before its report. Only round 0 is valid while
 *              every transfer ends in a timeout: the reset after it spoils the rounds after
 *   --copy     (SGX544; its default when no other mode is given) the copy that completes:
 *              --tex's sampled source, the copy_words pixel-event program and its two
 *              tasks (COPY_TASKS_KEYS); --pe3 and --pe-raw keys after it override. The clear's
 *              check wants the source texel, and the channel order found is printed
 *   --sec-probe=FILE (SGX544, a probe tool) the secondary task becomes FILE's words (the
 *              --probe format), so a probe can fill sa with limm before the pixel task
 *   --probe-page-sa=N (SGX544, a probe tool) a zeroed page (PROBE_PAGE_BYTES, 1 MiB) for the
 *              probe's loads and stores, its address in saN through a DOUTA of the secondary
 *              PDS program (pixel control b17 set too); after the render the page's nonzero
 *              dwords are printed (`probe page dword I (+0xB): 0xV`, then the count)
 *   --probe-page-reg=N (SGX544, a probe tool) the same page, its address in rN (r0-r127) by a
 *              `limm rN, #page [skipinv]` the blit adds before the probe's words: no
 *              secondary program, no b17 (use it where --probe-page-sa's secondary faults)
 *   --probe-page-keep the page zeroed once, not every round: with -n 2 the report after round 2
 *              shows what round 1 stored once the next kick's cache flush wrote it back
 *   --probe-page-reg2=M:OFF a second register, rM = the page + OFF bytes (a second limm)
 *   --probe-page-align=BYTES the page registers (and the secondary's value) get the page's first
 *              address aligned to BYTES (a power of two), so a probe can OR an offset in
 *   --probe-dump-file=PATH the probe's target words to PATH (o0 rotated as reported), and its
 *              layout: quads holding one value or four, 8 x 8 blocks holding one, the first block
 *   --probe-reps=N (a probe tool) the render N times (1..PROBE_REPS_MAX); prints the wall time of
 *              each submit-and-wait as min, median and max, and, when the module samples job
 *              times (a31-gputime's module: the blit sets its job_timing parameter for the
 *              reps; debugfs pvrsgx_job_times), the SGX_CR_TIMER deltas of the jobs those
 *              renders made per kind of job and timer bank, in ticks and microseconds
 *              (GPU_TIMER_HZ, 18.75 MHz); --probe-dump's report follows the last rep
 *   --probe-doutu-units=N (--copy) the copy round's DOUTU word 0 b24-31 = N (fours of
 *              registers, the temporaries field), whatever the program set: the window probes
 *              (usse-probe/regwin)
 *   --probe-times=PATH the debugfs file to read (default: the first
 *              pvrsgx_job_times under /sys/kernel/debug/dri)
 *   --probe-target=W (a probe tool) a W x W target (TA_TILE_PX steps, to 1024 for --copy,
 *              TGT_PX_MAX for --ta) instead
 *              of 64 x 64; the probe report counts its W x W pixels
 *   --probe=FILE[,init=FILE2], --probe-dump   (SGX544) hand-written USSE2 instructions in the
 *              render's pixel task (--ta r3d=1, implied), docs/porting/cores/sgx544-a31.md
 *              "Instruction probes": FILE's lines are LOW HIGH hex (one instruction a line;
 *              # starts a comment), spliced after phas.i and before `or o0, pa0, #0 [end]`,
 *              which the probe's last word ends; init=FILE2's `REG VALUE` lines are `limm`s
 *              first. The probe leaves its result in pa0. After the render, pixel (0,0)'s
 *              value and how many of the 4096 equal it; --probe-dump lists every value
 *              (examples in drm/tests/usse-probe/), and row 0 and column 0 every 8 pixels. --tex may go with it: the clear stays
 *              the sampled copy whose pixel task probes splice into; --pe3 and --pe-raw are its
 *              end-of-tile tasks and may go with it too. --copy's transfer runs its pixel
 *              program on every pixel; the probe replaces it, its DOUTU taking the probe's task
 *              (in X.copy_use's 0x80-byte slot): only the copy's round runs, and its check
 *              reads the probe
 *   --pe-raw=w,...   (SGX544, to test) --pe3 with this pixel-event program instead (hex words,
 *              data then code, the transfer's 3 rows; A, B or C for that task's DOUTU word 0)
 *   --pix[=n]  (SGX544, to test) the clear's pixel task writes its colour to o0 (limm o0) for the
 *              PBE instead of storing it; n b0: [skipinv] on the limm; b1: the limm ends the
 *              task (h18); b2: the stores follow; b3: fa440700 before the limm; b4 (with -s 0):
 *              o0 read back (`or r2, o0, #0`) and stored at the probe page + 8, printed after
 *              the clear (b1 then ends the task at the nop instead); b5: o1-o7 the colour too
 *              (b1 then ends the task at o0's limm, before them: use it without b1)
 *   --tex[=k=v,...]   (SGX544, to test) the clear as the stock transfer's textured form
 *              (sgx544-a31.md): the source (64x64, every word col) sampled through the
 *              primary PDS program's DOUTU, DOUTI, DOUTT, HALT (12 data words: 0 DOUTU
 *              word 0, 1 0xa, 4 0xf800, 6 the source, 7 the 3D request base, 8 0x000e0e00,
 *              9 0xcc03f03f; code at +0x30), and the pixel task `fa440700; or o0, pa0, #0
 *              [skipinv end]`. Keys: col=v (0xff4080bf), w<i>=v a data word, c<i>=v a code
 *              word, c0-c7, dw=24 24 data words, code after (c0 the DOUTU 0x07000185, c1 the DOUTI 0x07040002, c2 the DOUTT 0x07081004:
 *              src2 row 1 in bits 12-17, then src1 row 2), rb=1 (with -s 0) pa0 stored at the
 *              probe page + 8 first
 *   --rgn[=k=v,...]   (SGX544, to test) region headers for a render type 0 over the
 *              background object, in the stock clear render's form (sgx544-a31.md, "A render
 *              before the transfer"): 32 headers of 12 bytes, word 0 (0x8 + 2x) << 16 |
 *              0x2200 | h << 12 | 2y for x 0-3, y 0-7, h = y >= 4, words 1 and 2 0, in a page
 *              of their own allocated last; prints the driver's probe_xfer for the render.
 *              Keys: n=v headers (32), w1=v word 1 of each, last=v ORed into the last
 *              header's word 0, term=1 word 1 of each = a stream of only 0xc0000000 (at
 *              +0x800 of the page, as an offset from the 3D request base); arr=1 the stock
 *              render's array instead (0x050c): 64 entries, x (bits 16-19, 2x) 0-3 then 4-7
 *              in halves of 32, y (bits 1-3, 2y) 0-7, b12 for y 4-7, b13 for the second half,
 *              b9 outside nx x ny tiles (2 x 2: 32-pixel tiles), w1 the stream (or w1=) for
 *              those inside, b26 on the first entry and last= (0x90000000) on the last inside;
 *              obj=1 the stream holds the stock clear's object (one triangle over the target,
 *              the background block's PDS words) instead of only the terminator;
 *              dpm=1-3 (with arr=1) a DPM set-up before the render (sgx544-a31.md, "DPM
 *              set-up"): a 0x222-page parameter buffer, its free list (prev << 16 | next
 *              per page, indexed from the 3D request base) and a zeroed state page, each
 *              allocated after the headers; the printed probe_xfer_regs loads the TA and
 *              3D free lists (1), then also points 0x062c at the state page with 0x0630 8
 *              (2), then also clears the DPM state and control (3)
 *   --pds8     (SGX544) the old 8-word PDS data blocks; --dsel-old the old DOUTU selects
 *              in --pe3's and --ta's programs (word 1 from bits 9-10, not 5-6)
 *   --pds2     (SGX544, the default) PDS data in 2-dword rows (row r: DS0 words 4r, 4r+1, DS1
 *              4r+2, 4r+3), the working TA programs' layout, for every program built
 *   --ta[=k=v,...]   (SGX544, to test) a TA pass the host runs before the job through the
 *              driver's probe_xfer_regs, printed (sgx544-a31.md, "A TA pass"): region headers
 *              (0x021c), tail pointers (0x0220), a VDM stream, a DPM state page, a 0x222-page
 *              PB with its free list, the TA terminate's PDS program and state task (code
 *              base 10); after the job, what the TA wrote there. -n 0 prints without a job.
 *              Keys: vdm=0 the stream is only 0xc0000000, 1 (default) the terminate first;
 *              type=6|4 its state-program word; pa0=0x2000 and reps=3 its DOUTAs; pa1 the
 *              region bound, derived from nx and ny as (nx - 1) << 16 | (ny - 1) unless pa1=
 *              gives it, so the TA's last-region mark lands on the last entry with a stream;
 *              emit=3|2|1|0 the task's end (ta_task()); temps=n; dpm=1-3 as --rgn
 *              (3); slot=8 (0x0630); otpm=reg 9 written there and EVENT_STATUS b20 waited
 *              for; reset=1 SOFT_RESET's TA bit pulsed first; kick=0x0200 the TA start;
 *              wait=0x2000 the EVENT_STATUS bits waited for after it; vdmlo=n ORed into
 *              0x0238; fill=1 the areas start as 0x5a5a5a5a; r3d=1 then the render over the
 *              headers, whose registers the kernel writes; a510=0 the headers, 1 the tail
 *              pointers, else that address for 0x0510, the one register printed, which
 *              overrides the array the kernel walks;
 *              mark=1|2 the task first stores 0xe1e1e1e1 at the block's spare page
 *              (+0x3000) and pa0-pa3 at +0x40, +0x80, +0xc0, +0x100, before (1) or after (2) its phas.i, then
 *              puts r0 back to 0; pdsva=addr the stream's state word names addr in place
 *              of the program (an unmapped addr: a PDS fault says the VDM sent it)
 *              (ta_task() for lim, tgt, tail and mark2); pre=1 the SGX545's empty update
 *              first (type 4, info 0x0400e100: a DOUTU to phas.i, nop [end]); dsym=1 each
 *              DOUTA's words also in its row's DS1 pair, read through src2 as well as src1
 *              (actl0=0 and actl=0x100 the two DOUTAs' control words); tinfo=v the
 *              terminate's info word below its rows (0x2022401; a working one is 0x2022201);
 *              st3=1 three type-4 entries naming the same program first, b13-15 = 2, 3, 4
 *              wk=1 the working TA frame's shape (ta_wk_pds()): the empty update, three
 *              state updates (0x800, 0), the terminate (pa0, pa1), with the task phas.i, one
 *              move, emit.t1 o0 [end]; wk=2 the terminate alone, wk=3 the empty update and it;
 *              arr=1 the region headers (0x021c) start as the working render's array (64
 *              entries of 12 bytes, x fastest in halves of 4: word 0 2x << 16 | 2y, b12 y 4-7,
 *              b13 x 4-7, b9 outside nx x ny tiles (2, 2); inside, word 1 the offset from the
 *              request base of a stream of only 0xc0000000 at the block + 0x3800), arr=2 the
 *              same with the first (b26) and last (b31|b28) marks set as well, though the TA
 *              rewrites that byte of every entry from pa1 either way; st=1 each inside tile's
 *              stream 0x80000002, 0xc0000000 (the working streams' first word), st=2 the working
 *              clear's stream and object as --rgn obj=1 (the object at +0x4800, shared); the
 *              streams run from the block + 0x3800, one 64-byte slot per inside tile, so no two
 *              tiles share one and every stream offset is on a 64-byte boundary; notA=1 the 3D
 *              walks the host-built array with no TA pass before it (no kick, no wait; the tiling
 *              set, the free list and the r3d hand-over still go); with no notA the kernel runs
 *              the TA pass itself, from DRM_POWERVR_SGX_EXT_SGX544_TA and the region array, and
 *              no probe_xfer_regs line is printed; tp=1 fills the tail-pointer page
 *              (0x0220) with 0x8040xxxx words as a working TA leaves it;
 *              ow1=v the drawn object's word 1 (its pixel control word) is v, apart from the
 *              background block's (by default the object takes the block's);
 *              on=n the object's TSP words per vertex (2: 1.0, the colour), tK=a:b:c word K of
 *              vertices 0, 1, 2, ofmt=v and osets=v its vertex format (0x40 | n) and sets' word
 *              (0x40000000); opri=1 the object runs its own primary program, at the
 *              background's + 0x200, which --tex's w and c keys change instead of the background's;
 *              the report lists every word of the block's first 0x2000 bytes the TA changed
 *
 * The SGX544 (USSE2, core id 0x0119; docs/porting/cores/sgx544-a31-plan.md stage 6) runs
 * only -c: the clear as stores from the pixel task (sgxtex_usse2_clear_stores, every
 * instance writing the whole block with st.a.d [moe]), the end-of-tile task, the emit
 * slot and the secondary program `fa440700; nop [end]`, a pixel-event program of one
 * DOUTU (as -V, word 1 0 unless given) and the clear task 4 temporaries (-t 1) unless
 * -t is given. The copies need the PBE, and no USSE2 emit to the PBE is in sgx2.xml,
 * so they are refused. -S replaces the clear as on any core (sgx2-asm words). The
 * driver takes USSE2 code only with allow_unisolated=1.
 *
 * Cases, 64x64 BGRA8888:
 *   clear    nothing  -> strided            every pixel the clear shader's colour
 * and from a CPU-written pattern:
 *   copy   strided  -> strided            exact copy
 *   up     strided  -> twiddled           (texture upload)
 *   down   twiddled -> linear             the upload read back: equals the pattern
 *   mipl   twiddled -> 32x32 strided, LINEAR  box filter
 * On the SGX530 the upload is twiddled on the CPU (no PBE twiddled write is known there),
 * and down and mipl read that.
 *
 * Exit 0 when every byte is right; 77 when there is no powervr_sgx device.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <drm.h>

#include "powervr_sgx_drm.h"
#include "sgxtex.h"

int ioctl(int fd, unsigned long req, ...);

/* Bits and fields, as the kernel's <linux/bits.h> and <linux/bitfield.h> have them. */
#define BITS_PER_LONG		32
#define BIT(nr)			(1UL << (nr))
#define GENMASK(h, l)		(((~0UL) << (l)) & (~0UL >> (BITS_PER_LONG - 1 - (h))))
#define __bf_shf(x)		(__builtin_ffsll(x) - 1)
#define FIELD_PREP(mask, val)	(((uint32_t)(val) << __bf_shf(mask)) & (uint32_t)(mask))
#define FIELD_GET(mask, w)	((((uint32_t)(w)) & (uint32_t)(mask)) >> __bf_shf(mask))

#define DRM_POWERVR_SGX_OBJ_ARRAY(cnt, ptr) \
	{ .stride = sizeof((ptr)[0]), .count = (cnt), .array = (__u64)(uintptr_t)(ptr) }

static int fd, verbose;
static uint32_t vm, ctx, syncobj;
static uint64_t heap_base[DRM_POWERVR_SGX_HEAP_COUNT], heap_next[DRM_POWERVR_SGX_HEAP_COUNT];
/* -T: the sampled source in the texture heap, as the sample-cache erratum wants. */
static int src_heap = DRM_POWERVR_SGX_HEAP_GENERAL;
/* --dst-tex: the clear's and copy's destination in the texture heap, as Mesa's render targets */
static int dst_heap = DRM_POWERVR_SGX_HEAP_GENERAL;

static int xioctl(unsigned long req, void *arg)
{
	int r;

	do
		r = ioctl(fd, req, arg);
	while (r == -1 && (errno == EINTR || errno == EAGAIN));
	return r == -1 ? -errno : 0;
}

static void die(const char *what, int e)
{
	fprintf(stderr, "powervr_sgx_blit: %s: %d\n", what, e);
	exit(1);
}

struct buf {
	uint32_t va, handle, size;
	uint8_t *cpu;	/* a code object's: a CPU copy, uploaded with upload() */
};

/*
 * A buffer object at the next free address of a heap: CPU-mapped, or in a
 * USSE heap a code object with a CPU copy.
 */
static struct buf bo(int heap, uint32_t size)
{
	int code = heap == DRM_POWERVR_SGX_HEAP_USSE_PIXEL || heap == DRM_POWERVR_SGX_HEAP_USSE_VERTEX;
	struct drm_powervr_sgx_ioctl_create_bo_args cb = {
		.size = (size + 0xfff) & ~0xfffu,
		.flags = code ? DRM_POWERVR_SGX_BO_CODE : DRM_POWERVR_SGX_BO_ALLOW_CPU_ACCESS,
	};
	struct drm_powervr_sgx_ioctl_get_bo_mmap_offset_args mo = {};
	struct drm_powervr_sgx_vm_bind_op op = { .op = DRM_POWERVR_SGX_VM_BIND_OP_MAP };
	struct drm_powervr_sgx_ioctl_vm_bind_args m = {
		.flags = DRM_POWERVR_SGX_VM_BIND_FLAG_SYNC,
		.ops = { .stride = sizeof(op), .count = 1, .array = (uintptr_t)&op },
	};
	struct buf b;
	int e;

	if (!heap_next[heap])
		heap_next[heap] = heap_base[heap] + 0x1000;
	if ((e = xioctl(DRM_IOCTL_POWERVR_SGX_CREATE_BO, &cb)))
		die("CREATE_BO", e);
	if (code) {
		b.cpu = calloc(1, cb.size);
		if (!b.cpu)
			die("calloc", ENOMEM);
	} else {
		mo.handle = cb.handle;
		if ((e = xioctl(DRM_IOCTL_POWERVR_SGX_GET_BO_MMAP_OFFSET, &mo)))
			die("GET_BO_MMAP_OFFSET", e);
		b.cpu = mmap(NULL, cb.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, mo.offset);
		if (b.cpu == MAP_FAILED)
			die("mmap", errno);
		memset(b.cpu, 0, cb.size);
	}
	b.handle = cb.handle;
	b.size = cb.size;
	m.vm_context_handle = vm;
	op.handle = cb.handle;
	op.device_addr = heap_next[heap];
	op.size = cb.size;
	if ((e = xioctl(DRM_IOCTL_POWERVR_SGX_VM_BIND, &m)))
		die("VM_BIND", e);
	b.va = (uint32_t)heap_next[heap];
	heap_next[heap] += cb.size;
	return b;
}

/* @b's pages a second time, at @va in the job's VM (-3). */
static void alias(const struct buf *b, uint32_t va)
{
	struct drm_powervr_sgx_vm_bind_op op = {
		.op = DRM_POWERVR_SGX_VM_BIND_OP_MAP, .handle = b->handle, .device_addr = va,
		.size = b->size,
	};
	struct drm_powervr_sgx_ioctl_vm_bind_args m = {
		.vm_context_handle = vm, .flags = DRM_POWERVR_SGX_VM_BIND_FLAG_SYNC,
		.ops = { .stride = sizeof(op), .count = 1, .array = (uintptr_t)&op },
	};
	int e = xioctl(DRM_IOCTL_POWERVR_SGX_VM_BIND, &m);

	if (e)
		die("VM_BIND (alias)", e);
	printf("PDS buffer 0x%08x also at 0x%08x\n", b->va, va);
}

static void put(struct buf *b, uint32_t va, const uint32_t *w, uint32_t n)
{
	memcpy(b->cpu + (va - b->va), w, n * 4);
}

/* A code object's bytes [va, va + bytes) to the GPU. */
static void upload(struct buf *b, uint32_t va, uint32_t bytes)
{
	struct drm_powervr_sgx_ioctl_upload_code_args a = {
		.handle = b->handle, .offset = va - b->va, .size = (bytes + 7) & ~7u,
		.pointer = (uintptr_t)(b->cpu + (va - b->va)),
	};
	int e = xioctl(DRM_IOCTL_POWERVR_SGX_UPLOAD_CODE, &a);

	if (e) {
		fprintf(stderr, "powervr_sgx_blit: UPLOAD_CODE rejected offset %#llx "
			"(handle %u, flags %u, offset %#llx, size %llu, words at %p)\n",
			(unsigned long long)a.bad_offset, a.handle, a.flags,
			(unsigned long long)a.offset, (unsigned long long)a.size,
			(void *)(uintptr_t)a.pointer);
		die("UPLOAD_CODE", e);
	}
}

/* The context's static programs, as blitest's context() (TEX.md 10). */
static struct sgxtex_blit_ctx X;
static struct buf usse, bgb, pdsc, pdsp, probec;
static struct buf pdse;	/* --copy --probe: the copy round's program, as submit() wrote it, live */
static uint32_t emit, eot_next, clear_use;
/*
 * -E (bring-up): the end-of-tile program is `nop [end]`, so nothing reaches the PBE;
 * -EE: the pixel event's emit task too.
 */
static int eot_nop;
/* -G (bring-up): the end-of-tile task's tile word in the SGX535's form (sgxtex) */
static int pe_tile535;
/* -g s0,m0,s1,m1,c (bring-up): the end-of-tile tile word's in0/in1 shifts and masks, and its constant */
static uint32_t pe_tile[5];
/* -R x0,y0,x1,y1 (bring-up): render only these tiles (first and last, inclusive) */
static int tile_range[4] = { -1 };
/* -k mask (bring-up): in1 bits that run the ptoff task */
static uint32_t ptoff_mask;
/* -M w0,w1,w2,w3[,ctl] (bring-up): the end of tile DMAs these four words into pa0-pa3 */
static uint32_t pe_words[5] = { 0, 0, 0, 0, 0x80000003 };
static int pe_dma_on;
/* -j (bring-up): the ptoff event runs the end-of-tile program too */
static int ptoff_eot;
/* -U bits (bring-up): ORed into the end-of-tile task's DOUTU word 0 */
static uint32_t eot_w0_or;
static struct buf peblk;
/* --rgn (bring-up, SGX544): the stock clear render's region headers */
static int rgn_mode;
static uint32_t rgn_n = 32, rgn_w1, rgn_last, rgn_term, rgn_arr, rgn_nx = 2, rgn_ny = 2, rgn_obj;
static uint32_t rgn_dpm;
static struct buf rgnb, dpm_pb, dpm_fl, dpm_st;

static int parse_rgn(char *arg)
{
	for (char *k = strtok(arg, ","); k; k = strtok(NULL, ",")) {
		char *v = strchr(k, '=');
		uint32_t x;

		if (!v)
			return -1;
		*v++ = 0;
		x = strtoul(v, NULL, 0);
		if (!strcmp(k, "n") && x && x <= 0x1000 / 12)
			rgn_n = x;
		else if (!strcmp(k, "w1"))
			rgn_w1 = x;
		else if (!strcmp(k, "last"))
			rgn_last = x;
		else if (!strcmp(k, "term"))
			rgn_term = x;
		else if (!strcmp(k, "arr"))
			rgn_arr = x;
		else if (!strcmp(k, "obj"))
			rgn_obj = x;
		else if (!strcmp(k, "dpm") && x <= 3)
			rgn_dpm = x;
		else if (!strcmp(k, "nx") && x && x <= 8)
			rgn_nx = x;
		else if (!strcmp(k, "ny") && x && x <= 8)
			rgn_ny = x;
		else
			return -1;
	}
	return 0;
}
/*
 * --ta (SGX544, to test): a TA pass driven by the host's register writes before the job
 * (sgx544-a31.md, "A TA pass"). Keys as parse_ta() below.
 */
static int ta_mode;
/* SGX544: PDS data in 2-dword rows (the working programs' layout); --pds8 the old 8-word blocks */
static int pds2_mode = 1;
static uint32_t ta_vdm = 1, ta_pa0 = 0x2000, ta_pa1 = 0x00010001, ta_reps = 3, ta_kick = 0x0200;
static uint32_t ta_wait = 0x2000, ta_3d, ta_fill, ta_vdmlo, ta_reset, ta_otpm, ta_emit = 3;
static uint32_t ta_type = 6, ta_a510, ta_temps, ta_dpm = 3, ta_slot = 8;
static uint32_t ta_mark, ta_mark_addr, ta_pdsva, ta_lim, ta_tgt = 1, ta_tail, ta_mark2, ta_pre, ta_dsym;
static uint32_t ta_tinfo = 0x2022401, ta_st3, ta_actl0, ta_actl = 0x100;
static uint32_t ta_wk, ta_arr, ta_nx = 2, ta_ny = 2, ta_st_form, ta_notA, ta_tp;
/* --ta: the VDM stream's address, for the kernel's TA pass (0 in the notA=1 mode) */
static uint32_t ta_vdm_va;
static int ta_pa1_set;	/* pa1= given: the bound derived from nx/ny is not used */
/* --ta ow1=: the drawn object's word 1 (pixel control), apart from the background block's */
static uint32_t ta_ow1;
static int ta_ow1_set;
/*
 * --ta st=2: the drawn object's TSP data, OBJ_TSP_WORDS_DEFAULT words per vertex unless on=
 * gives the count (word 0 1/w, 1.0; word 1 the packed colour; the rest 0); tK=a:b:c sets word
 * K of vertices 0, 1, 2; ofmt= and osets= the vertex format and the sets' word, which follow
 * the ISP words (sgx530-host-tiling.md, "Object blocks": format b6 1/w first, the low bits
 * the TSP words; sets b30 a packed colour after 1/w, set k's size at b2k-2k+1).
 */
#define OBJ_VERTICES			3u
#define OBJ_TSP_WORDS_DEFAULT		2u
#define OBJ_TSP_WORDS_MAX		12u
#define OBJ_TSP_RHW_RAW_ONE		0x3f800000u	/* 1.0f */
#define OBJ_TSP_COLOUR_RAW_DEFAULT	0xff4080bfu	/* the working clear's colour, packed */
#define OBJ_FMT_RHW_FLAG		BIT(6)
#define OBJ_FMT_WORDS_MASK		GENMASK(5, 0)
#define OBJ_SETS_COLOUR_FLAG		BIT(30)
static uint32_t ta_otsp = OBJ_TSP_WORDS_DEFAULT, ta_ofmt, ta_osets = OBJ_SETS_COLOUR_FLAG;
static uint32_t ta_ov[OBJ_TSP_WORDS_MAX][OBJ_VERTICES];
static uint32_t ta_ov_set;	/* bit K: tK= given */
static int ta_ofmt_set;
/*
 * --ta opri=1: the drawn object runs a primary program of its own, at the background's + 0x200,
 * and --tex's w and c keys change that one only, so the background keeps the stock program.
 * Its PDS word 2 holds the program's address in 16-byte units, as the block's does.
 */
#define OBJ_PRI_OFF_BYTES		0x200u
#define OBJ_PDS_PRI_WORD		2u
#define PDS_STATE_ADDR_UNIT_BYTES	16u
static uint32_t ta_opri;
/*
 * --ta draw=1 (with wk=1): a real draw through the TA, ahead of the terminate frame
 * (sgx544-a31.md, "TA bring-up"): a TA state update (a 12-word block in the SGX545 clear's
 * layout, STATE.md section 3, limmed into o0-o11 by its task and emitted to the MTE), then a
 * VDM draw of one triangle whose vertex PDS program fetches each vertex (8 dwords: x, y, z, w
 * and an RGBA colour as floats) into pa0-pa7, and whose vertex task copies pa0-pa7 to o0-o7.
 * draw=2: the state update alone, no draw.
 */
#define TA_DRAW_VTX_DWORDS		8u	/* x, y, z, w, r, g, b, a */
#define TA_DRAW_VTX_STRIDE		(TA_DRAW_VTX_DWORDS * 4u)
#define TA_DRAW_INDEX_COUNT		3u
#define TA_DRAW_VB_BYTES		0x1000u
#define TA_DRAW_IB_OFF			0x100u	/* the index list, in the vertex buffer's page */
/* Halfwords 1, 0, 2, 0, 0, 0: as 16-bit indices (1, 0, 2), as 32-bit ones (1, 2, 0). Either
 * reading draws the same triangle, so the index width needn't be known first. */
#define TA_DRAW_IB_HALFWORDS		6u
/* Code places, from the TA task object's start (the terminate's task at 0, the empty at 0x200) */
#define TA_DRAW_VTASK_OFF		0x400u
#define TA_DRAW_STASK_OFF		0x600u
/* PDS places, from the TA PDS object's start */
#define TA_DRAW_SPDS_OFF		0x300u
#define TA_DRAW_VPDS_OFF		0x340u
/* The VDM state update for a TA state block: rows (2-word units) b26-31, the working state
 * update's low bits 0x2022200 (b9, b17, b25), buffer index b13-15, size in 4-dword units b0-1 */
#define VDM_STATE_ROWS_SHIFT		26
#define VDM_STATE_TA_BLOCK_RAW		0x02022200u
#define VDM_STATE_INDEX_SHIFT		13
#define VDM_TYPE_SHIFT			28
#define VDM_TYPE_STATE_VAL		4u
#define VDM_PDS_ADDR_SHIFT		4
/* The draw (STATE.md section 2; the working clear's words, sgx544-a31.md "A working TA stream") */
#define VDM_DRAW_W0_TRI_RAW		0x81c00000u	/* triangles, the working draw's b22-24 */
#define VDM_DRAW_W2_BATCH8_RAW		0x70000000u	/* (batch - 1) << 28 */
#define VDM_DRAW_W3_MAXINDEX_RAW	0x003fffffu
#define VDM_DRAW_VPT_SHIFT		28		/* vertices per task - 1 */
#define VDM_DRAW_VPT_DEFAULT		8u
/* word 5: data rows (16 bytes) b0-6, input dwords b7-21, b22-23 (2 in the working draw),
 * output dwords b24-31 (G: dwords, from the working clear's 4 in and 5 out) */
#define VDM_DRAW_INFO_ROWS_SHIFT	0
#define VDM_DRAW_INFO_IN_SHIFT		7
#define VDM_DRAW_INFO_B22_SHIFT		22
#define VDM_DRAW_INFO_B22_VAL		2u
#define VDM_DRAW_INFO_OUT_SHIFT		24
/* The TA state block, SGX545 clear layout: the header, ISPA, ISPB, three PDS words, the region
 * clip (2), the output select, the MTE control, two TSP words */
#define TA_SB_WORDS			12u
/* vp=1: the block with the viewport group (header bit 0x100, 6 floats after the region clip,
 * STATE.md "Viewport") and the SGX545 draws' MTE control: 18 words, the triangle's size */
#define TA_SB_WORDS_MAX			18u
#define TA_SB_HDR_VIEWPORT_FLAG		0x100u
#define TA_SB_VIEWPORT_WORDS		6u
#define TA_SB_VIEWPORT_AT		8u	/* after the header, ISP (2), PDS (3), clip (2) */
#define TA_SB_MTE_DRAW_RAW		0x01555620u	/* no cull */
#define TA_SB_SIZE_ROUND		3u	/* the info word's size: (dwords + 3) >> 2 */
#define TA_SB_HDR_CLEAR_RAW		0xd4c3u
#define TA_SB_ISPA_ALWAYS_RAW		0x01d00200u	/* the working clear object's ISP word 0 */
#define TA_SB_ISPB_RAW			0x0000f000u	/* its word 1 */
#define TA_SB_RGNCLIP_ON_FLAG		BIT(31)
#define TA_SB_OUTSEL_DWORDS_SHIFT	16
#define TA_SB_OUTSEL_CLEAR_RAW		0x1800u	/* the SGX545 clear's: position and colour */
#define TA_SB_MTE_CLEAR_RAW		0x40u
#define TA_SB_TSP0_ONE_VEC4_VAL		5u
#define TA_SB_PDS_WORD0			3u	/* where the PDS words sit in the block */
static uint32_t ta_draw, ta_vtask, ta_dinfo, ta_dinfo_set, ta_dw0, ta_dw0_set;
static uint32_t ta_vpt = VDM_DRAW_VPT_DEFAULT;
/* vbva=, ibva=: the vertex fetch's and the index list's address instead (an unmapped one: a
 * fault, and its requestor, say the fetch was made) */
static uint32_t ta_vbva, ta_ibva;
/* vdoutu=, vx2=: the vertex PDS program's forms (ta_draw_vpds) */
static uint32_t ta_vdoutu, ta_vx2;
/*
 * vfmt=1: the hardware's working draw's vertex layout: 4 dwords (x, y, z and a packed
 * colour), 16 apart, one DMA of 4; the task moves pa0-pa2 to o0-o2 and limms w = 1.0 to o3
 * and the colour as floats to o4-o7; word 5 that draw's 0x05800202 unless dinfo= is given.
 */
#define TA_DRAW_VFMT1_DWORDS		4u
#define TA_DRAW_VFMT1_POS_DWORDS	3u
#define TA_DRAW_VFMT1_INFO_RAW		0x05800202u
#define TA_DRAW_VFMT1_COLOUR_RAW	0xff4080bfu
static uint32_t ta_vfmt;
/*
 * vcol=1 (with vfmt=1): each vertex its own colour, for the varyings path through the TA
 * (sgx544-a31.md, "Thirteenth round"). The vertex's dwords are x, y, green, red: the task
 * moves pa0-pa1 to o0-o1, limms z to o2 and w = 1.0 to o3, moves red (pa3) to o4 and green
 * (pa2) to o5, and limms blue 0 and alpha 1.0 to o6-o7. Vertex 0 red, 1 green, 2 black.
 */
#define TA_DRAW_VCOL_POS_DWORDS		2u
#define TA_DRAW_VCOL_GREEN_DWORD	2u	/* in the vertex, and its pa */
#define TA_DRAW_VCOL_RED_DWORD		3u
#define TA_DRAW_VCOL_O_RED		4u
#define TA_DRAW_VCOL_O_GREEN		5u
#define TA_DRAW_VCOL_O_BLUE		6u
#define TA_DRAW_VCOL_O_ALPHA		7u
static uint32_t ta_vcol;
/*
 * rj=N (1 to RJ_KICKS_MAX): the TA render as a render job (JOB_TYPE_RENDER on a render
 * context, an RT dataset of the target's size, DRM_POWERVR_SGX_EXT_SGX544_RENDER) instead of
 * the transfer with ext 6 and 7: N - 1 draw kicks of the stream, then the closing kick from
 * rjclose= (bytes into the stream, default RJ_CLOSE_OFF_DEFAULT, the terminate frame). rj=0
 * with rjset=1: no kick, the 3D alone over the region headers. The kernel runs the scene;
 * the bring-up module parameters stay unset (sgx544-a31.md, "Fourteenth round").
 */
#define RJ_KICKS_MAX			4u
#define RJ_CLOSE_OFF_DEFAULT		0x20u
#define RJ_PDS_ROWS			3u	/* the background programs' rows, as the transfer's */
static uint32_t ta_rj, ta_rj_set, ta_rj_close = RJ_CLOSE_OFF_DEFAULT;
/*
 * rcs=N (with rj=): per-core region arrays N bytes apart (region_headers_core_stride): the
 * TA runs on both cores, each marking its own copy of the array, which starts as core 0's
 * (sgx544-a31.md, "Twenty-seventh round"). Both copies sit below the block's +0x1000.
 * Default RJ_CORE_STRIDE_DEFAULT; rcs=0 is one array, the TA on core 0 alone.
 */
#define RJ_CORES			2u
#define RJ_REGION_BYTES			(64u * 12u)	/* the array's fixed 8 x 8 tiles */
#define RJ_REGION_AREA			0x1000u
#define RJ_CORE_STRIDE_ALIGN		16u
#define RJ_CORE_STRIDE_DEFAULT		0x400u	/* the hardware's own arrays' stride */
static uint32_t ta_rj_core_stride = RJ_CORE_STRIDE_DEFAULT;
static uint32_t rtds;	/* the render job's RT dataset */
/*
 * px=N (64, 128 or 256): the --ta render's target, N x N pixels, and its tiles (N / TA_TILE_PX
 * a side, nx= and ny= after it still override). The region array's fixed layout holds up to
 * 8 x 8 tiles (sgx544-a31.md, "Fifteenth round").
 */
#define TGT_PX_DEFAULT			64u
#define TGT_PX_MAX			256u
#define TA_TILE_PX			32u
static uint32_t tgt_px = TGT_PX_DEFAULT;
static const float ta_vcol_rg[3][2] = { { 1.0f, 0.0f }, { 0.0f, 1.0f }, { 0.0f, 0.0f } };
/* hw1z=1: the region array's inside tiles start with word 1 (the stream pointer) 0, for the TA
 * to fill; the host streams are still written */
static uint32_t ta_hw1z;
static uint32_t ta_sb[TA_SB_WORDS_MAX], ta_sb_set, ta_vp, ta_sb_n = TA_SB_WORDS;	/* sb<i>=: the block's word i */
/* tri=x0:y0:x1:y1:x2:y2 in pixels; the default covers the 64x64 target, as the clear's */
static float ta_tri[6] = { 0, 0, 128, 0, 0, 128 };
static float ta_vz = 0.5f;
static struct buf ta_vb;
static int ta_stask_done;
static void ta_draw_stask(const uint32_t *bg);
static uint32_t f32w(float f);
/* --ta: the block's first 0x5000 bytes as written before the job, to report what the TA changed */
static uint32_t ta_blk0[0x5000 / 4];
#define TA_MARK_WORD 0xe1e1e1e1u
static struct buf ta_blk, ta_st, ta_pds, ta_use, ta_pb, ta_fl;
#define TA_FILL_WORD 0x5a5a5a5au

static int parse_ta(char *arg)
{
	for (char *k = strtok(arg, ","); k; k = strtok(NULL, ",")) {
		char *v = strchr(k, '=');
		uint32_t x, i;

		if (!v)
			return -1;
		*v++ = 0;
		x = strtoul(v, NULL, 0);
		if (!strcmp(k, "vdm") && x <= 1)
			ta_vdm = x;
		else if (!strcmp(k, "pa0"))
			ta_pa0 = x;
		else if (!strcmp(k, "pa1"))
			ta_pa1 = x, ta_pa1_set = 1;
		else if (!strcmp(k, "reps") && x <= 4)
			ta_reps = x;
		else if (!strcmp(k, "kick") && !(x & 3) && x < 0x10000)
			ta_kick = x;
		else if (!strcmp(k, "wait"))
			ta_wait = x;
		else if (!strcmp(k, "r3d") && x <= 1)
			ta_3d = x;
		else if (!strcmp(k, "fill") && x <= 1)
			ta_fill = x;
		else if (!strcmp(k, "vdmlo") && x < 0x10)
			ta_vdmlo = x;
		else if (!strcmp(k, "reset") && x <= 1)
			ta_reset = x;
		else if (!strcmp(k, "otpm") && !(x & 3) && x < 0x10000)
			ta_otpm = x;
		else if (!strcmp(k, "emit") && x <= 3)
			ta_emit = x;
		else if (!strcmp(k, "type") && (x == 4 || x == 6))
			ta_type = x;
		else if (!strcmp(k, "a510"))
			ta_a510 = x;
		else if (!strcmp(k, "temps") && x <= 64)
			ta_temps = x;
		else if (!strcmp(k, "dpm") && x <= 3)
			ta_dpm = x;
		else if (!strcmp(k, "slot") && x < 16)
			ta_slot = x;
		else if (!strcmp(k, "mark") && x <= 2)
			ta_mark = x;
		else if (!strcmp(k, "pdsva") && !(x & 15))
			ta_pdsva = x;
		else if (!strcmp(k, "lim") && x <= 1)
			ta_lim = x;
		else if (!strcmp(k, "tgt") && x <= 3)
			ta_tgt = x;
		else if (!strcmp(k, "tail") && x <= 1)
			ta_tail = x;
		else if (!strcmp(k, "mark2") && x <= 1)
			ta_mark2 = x;
		else if (!strcmp(k, "pre") && x <= 1)
			ta_pre = x;
		else if (!strcmp(k, "dsym") && x <= 1)
			ta_dsym = x;
		else if (!strcmp(k, "tinfo") && x < (1u << 26))
			ta_tinfo = x;
		else if (!strcmp(k, "st3") && x <= 1)
			ta_st3 = x;
		else if (!strcmp(k, "actl0"))
			ta_actl0 = x;
		else if (!strcmp(k, "actl"))
			ta_actl = x;
		else if (!strcmp(k, "wk") && x <= 3)
			ta_wk = x;
		else if (!strcmp(k, "arr") && x <= 2)
			ta_arr = x;
		else if (!strcmp(k, "st") && x <= 2)
			ta_st_form = x;
		else if (!strcmp(k, "nx") && x >= 1 && x <= 8)
			ta_nx = x;
		else if (!strcmp(k, "ny") && x >= 1 && x <= 8)
			ta_ny = x;
		else if (!strcmp(k, "notA") && x <= 1)
			ta_notA = x;
		else if (!strcmp(k, "tp") && x <= 1)
			ta_tp = x;
		else if (!strcmp(k, "ow1"))
			ta_ow1 = x, ta_ow1_set = 1;
		else if (!strcmp(k, "opri") && x <= 1)
			ta_opri = x;
		else if (!strcmp(k, "on") && x >= 1 && x <= OBJ_TSP_WORDS_MAX)
			ta_otsp = x;
		else if (!strcmp(k, "ofmt"))
			ta_ofmt = x, ta_ofmt_set = 1;
		else if (!strcmp(k, "osets"))
			ta_osets = x;
		else if (!strcmp(k, "draw") && x <= 2)
			ta_draw = x;
		else if (!strcmp(k, "vtask") && x <= 6)
			ta_vtask = x;
		else if (!strcmp(k, "dinfo"))
			ta_dinfo = x, ta_dinfo_set = 1;
		else if (!strcmp(k, "dw0"))
			ta_dw0 = x, ta_dw0_set = 1;
		else if (!strcmp(k, "vp") && x <= 1)
			ta_vp = x, ta_sb_n = x ? TA_SB_WORDS_MAX : TA_SB_WORDS;
		else if (!strcmp(k, "vdoutu") && x <= 1)
			ta_vdoutu = x;
		else if (!strcmp(k, "hw1z") && x <= 1)
			ta_hw1z = x;
		else if (!strcmp(k, "vfmt") && x <= 1)
			ta_vfmt = x;
		else if (!strcmp(k, "vcol") && x <= 1)
			ta_vcol = x;
		else if (!strcmp(k, "rj") && x <= RJ_KICKS_MAX)
			ta_rj = x, ta_rj_set = 1;
		else if (!strcmp(k, "rjset") && x <= 1)
			ta_rj_set = x;
		else if (!strcmp(k, "rjclose"))
			ta_rj_close = x;
		else if (!strcmp(k, "rcs") && (!x || (x >= RJ_REGION_BYTES && !(x % RJ_CORE_STRIDE_ALIGN) &&
			 x * (RJ_CORES - 1) + RJ_REGION_BYTES <= RJ_REGION_AREA)))
			ta_rj_core_stride = x;
		else if (!strcmp(k, "px") && x >= TA_TILE_PX && x <= TGT_PX_MAX && !(x % TA_TILE_PX))
			tgt_px = x, ta_nx = ta_ny = x / TA_TILE_PX;
		else if (!strcmp(k, "vx2") && x <= 1)
			ta_vx2 = x;
		else if (!strcmp(k, "vbva"))
			ta_vbva = x;
		else if (!strcmp(k, "ibva"))
			ta_ibva = x;
		else if (!strcmp(k, "vpt") && x >= 1 && x <= 16)
			ta_vpt = x;
		else if (!strcmp(k, "vz"))
			ta_vz = strtof(v, NULL);
		else if (!strcmp(k, "tri")) {
			char *s = v;

			for (uint32_t j = 0; j < 6; j++) {
				ta_tri[j] = strtof(s, &s);
				if (*s != (j < 5 ? ':' : 0))
					return -1;
				s++;
			}
		} else if (!strncmp(k, "sb", 2) && sscanf(k + 2, "%u", &i) == 1 && i < TA_SB_WORDS_MAX)
			ta_sb[i] = x, ta_sb_set |= 1u << i;
		else if (k[0] == 't' && sscanf(k + 1, "%u", &i) == 1 && i < OBJ_TSP_WORDS_MAX) {
			char *s = v;

			for (uint32_t j = 0; j < OBJ_VERTICES; j++) {
				ta_ov[i][j] = strtoul(s, &s, 0);
				if (*s != (j + 1 < OBJ_VERTICES ? ':' : 0))
					return -1;
				s++;
			}
			ta_ov_set |= 1u << i;
		}
		else
			return -1;
	}
	return 0;
}

/* -H (bring-up): a host-written parameter buffer for tile (0,0): region array, region header,
 * control stream and one object (a triangle), stock-observed form; its addresses are printed */
static int host_pb;
/* -I off (bring-up): the region array entry's low bits (default 0) */
static uint32_t hpb_ra_low;
/* -J off=val,... (bring-up): words poked into the host PB (byte offsets) */
static uint32_t hpb_poke[128][2];
static int hpb_npoke;
/* -L (bring-up): the host PB covers every tile, each stream holding the one object */
static int hpb_all_tiles;
/* -q n (bring-up): the host-PB object's TSP words per vertex (default 2: 1.0 and the colour) */
static uint32_t hpb_tsp = 2;
/* -x word (bring-up, SGX530): the textured primary program's DOUTI word (ds1[1]) */
static uint32_t tex_douti;
static int tex_douti_set;
/* -o words (bring-up): the host-PB object's pixel shader, its PDS program at the clear's + 0x200 */
static uint32_t obj_shader[64];
static uint32_t obj_words, obj_use;
/* -y word (bring-up): the object's primary program also issues a DOUTI with this iterator word */
static uint32_t obj_iter, obj_w0_or;
static int obj_iter_set, obj_iter_first;
/* -z (bring-up, SGX530): the object's own program takes the copy's texture issue too (a dummy
 * sample its shader ignores), DOUTU waiting on it */
static int obj_dummy_tex;
/* -u off (bring-up): the object's shader at this offset (< 0x200) of the main shader buffer */
static uint32_t obj_in_usse;
/* -e idx=xor,... (bring-up): bits flipped in end-of-tile program words after it is built */
static uint32_t eot_xor[8][2];
static int eot_nxor;
/* -h words (bring-up, SGX530): instructions run before the limm end-of-tile program (with -P) */
static uint32_t eot_pre[16];
static uint32_t eot_npre;
static struct buf objb;
/* -F val (bring-up): tile (0,0) of the clear's destination starts as val */
static int prefill_set;
static uint32_t prefill;
static struct buf hpb;
static struct sgxtex_core core_cfg;
/* -D (bring-up): list the destination's nonzero words after the check */
static int dump_nonzero;
/* --fill v (to test): the clear's whole destination starts as v; -D lists the words not v */
static uint32_t dst_fill;
/* -B (bring-up): bytes of general heap before the background block, which moves 3D_REQ_BASE */
static uint32_t bg_pad;
/* -w (bring-up): the clear's destination is w x w (at most 64) */
static uint32_t clear_w = 64;
/* -Z (bring-up): the pixel-event program at the start of the PDS pixel heap (PDS_EXEC_BASE + 0) */
static int event_at_0;
static struct buf evb;

/* phas.i #0, #0 [wait=7]; limm o0, #CLEAR_COLOUR [end] */
static uint32_t CLEAR_COLOUR = 0xff00ff00u;
static uint32_t clear_shader[4096] = { 0x00000000, 0xfa440700, 0x0000ff00, 0xfc27f181 };
static uint32_t clear_words = 4;
static int clear_user;	/* -S or -K given: the clear shader as given, on any core */
/* a clear shader past its slot (to 0x200) gets a code object of its own */
static struct buf clear_bo;
/* -P i=v (bring-up): PBE word i (0-3, 4 the sideband) is v in the end-of-tile program */
/* -X (bring-up): the end-of-tile program as up to 32 hex words, low word first */
static uint32_t eot_words[32], eot_n;
/* -t (bring-up): DOUTU word 0 b24-31 of the end-of-tile task (and the clear's), raw */
/*
 * -Q (bring-up): the end-of-tile program also puts the address of a block
 * holding the PBE words and the sideband in o0 (an SGX530 task hands some
 * units a pointer in o0: docs/porting/cores/sgx530.md).
 */
static int pbe_ptr;
/*
 * -V w1 (bring-up): the pixel-event program is one DOUTU of the end-of-tile
 * task with this word 1, then HALT, instead of tools/gen's tile-field program.
 */
static int event_simple;
static uint32_t event_w1;
static struct buf pbeblk;
/* SGX530: each blit's PBE words, DMA'd into its end-of-tile task (one 32-byte slot per program) */
static struct buf pbeb;
static int eot_dma;
/* -3: the PDS buffers also at | 0x80000000 */
static int pds_alias;
/* -5: the SGX544 end-of-tile emit; r3 the destination's address, r5 0 */
static int eot_emit, eot_emit_r3_dst, eot_emit_r5_zero;
static uint32_t eot_emit_r3, eot_emit_r4;
/* -7: the pixel-event program builds DOUTU word 1 as (in0 & m) | c */
static int pe_in0;
static uint32_t pe_in0_m = 0xffffffffu, pe_in0_c;
/* -6: a marker store in the end-of-tile task (b0 after fa440700, b1 skipinv on st/wdf) */
static int eot_mark, eot_mark_mode;
static uint32_t eot_mark_addr;
#define EOT_MARK_WORD 0xe0e0e0e0u
#define SKIPINV_SHIFT 23	/* high word: the instruction runs for invalid instances too */
#define SKIPINV BIT(SKIPINV_SHIFT)
/*
 * The USSE instruction fields the blit's own words use (docs/ISA.md): an
 * instruction's condition at b24-26 (7 runs always) and its repeat or mask
 * field at b21 (the emit's l21-25 is 25, so b21-25). The MOVS select is a
 * 2-bit value in its word's slot (docs/PDS.md, "MOVS").
 */
#define SR_CC_MASK		GENMASK(26, 24)
#define SR_CC_VAL_ALWAYS	7
#define EOT_HW0_L_MASK		GENMASK(25, 21)
#define EOT_HW0_L_EMIT		25
#define EOT_HW0_RPT_MASK	GENMASK(20, 16)	/* h16-20, the emit's clear */
/* The emit's second word's low half: the task's src1 high, 1 at b1 of h17. */
#define EOT_HW1_LOW		0x00000002u
#define SR_SEL_SRC1_LO		0
#define SR_SEL_SRC1_HI		1
#define SR_SEL_SRC2_LO		2
#define SR_SEL_SRC2_HI		3
/*
 * The end-of-tile task's r2: the destination's pitch in 8-byte units, less one (0x1f for the
 * 64-pixel, 0x3f for the 128-pixel target; sgx544-a31.md, "Fifteenth round"). r2<task>=p.
 */
#define EOT_PX_BYTES		4u
#define EOT_R2_PITCH_UNIT_BYTES	8u
/* The end-of-tile task's r5, the target's extents: width minus one, height minus one above. */
#define EOT_R5_WIDTH_MASK	GENMASK(11, 0)
#define EOT_R5_HEIGHT_SHIFT	12
/* A pixel's 8-bit channels. */
#define PX_CHANNEL_MASK		GENMASK(7, 0)
/* The blit's own shapes: a pixel in a 4 x 4 group, 256 pixels a row, 32 a do-4 group. */
#define GROUP4_WORDS_PER_ROW	256
#define GROUP4_IN_ROW		32
#define PX_GROUP4_SHIFT		4
/* A sync wait's units, and its two seconds. */
#define NSEC_PER_SEC		1000000000ll
#define SYNC_WAIT_NS		2000000000ll
/*
 * The end-of-tile task's r0: bits 20-23 are the channel order its emit writes
 * (docs/porting/cores/sgx544-a31.md). EOT_CHAN_RGBA, 3 in that field, writes the source
 * texel as it is (0xff4080bf). Measured on the copy: 0 rotates it right by a byte, 1 writes
 * bf8040ff, 2 swaps red and blue, 0xa rotates it left. The render's and the copy's tasks both
 * take the order from here, over their own layout bits, so the two cannot drift apart again.
 */
#define EOT_R0_CHAN_SHIFT  20
#define EOT_R0_CHAN_MASK   GENMASK(23, 20)
#define EOT_R0_CHAN_VAL_RGBA 3u
#define EOT_CHAN_RGBA      FIELD_PREP(EOT_R0_CHAN_MASK, EOT_R0_CHAN_VAL_RGBA)
#define EOT_R0_RENDER_LAYOUT 0x00010000u	/* the render form's r0 outside the channel order */
#define EOT_R0_COPY_LAYOUT   0x08010000u	/* the copy form's r0 outside it (a 64 x 16 tile) */
#define EOT_R0_RENDER      (EOT_R0_RENDER_LAYOUT | EOT_CHAN_RGBA)	/* 0x00310000 */
#define EOT_R0_COPY        (EOT_R0_COPY_LAYOUT | EOT_CHAN_RGBA)	/* 0x08310000 */
/* --eot (SGX544, to test): the end-of-tile emit's r0-r5, and its two words, as given */
static int eot_r_set[6], eot_hw_set[2];
static uint32_t eot_r_val[6], eot_hw[2];
/*
 * --pe3 (SGX544, to test): the pixel-event program of docs/porting/cores/sgx544-a31.md
 * ("End of tile"), three paths on two hardware conditions, each starting a task of its own
 * (A, B, C at X.eot_use + 0x100 * k) that reports to pe3b + 0x1000 * k.
 */
static int pe3;
static struct {
	char force;			/* 0: the hardware's conditions; 'a', 'b', 'c': that path */
	uint32_t cc[2], inv[2], tb;	/* the two branches: condition, b23, target base */
	uint32_t w1[2], w2[2];		/* paths A and B: DOUTU words 1 and 2 */
	uint32_t m, c, w2c;		/* path C: word 1 = (in0 & m) | c, word 2 */
	int c_task, douta, count, c2, dump, rk[3][6], w1_task[2], w2_task[2], probe_s1, probe_s2;
	uint32_t fill, raw[40], raw_n, rkv[3][6];
	uint8_t raw_tok[40];		/* --pe-raw: 1, 2, 3 for the tokens A, B, C */
	uint32_t temps, r4[3], emit;	/* the tasks' temporaries, r4, which of them emit (b0 A) */
	int sh;				/* path C: in0 shifted first (> 0 left, < 0 right) */
	uint32_t cin;			/* path C: the input it masks (0: in0) */
	int seq, emit2;			/* the order the tasks ran in; an emit without end first */
	int ain0;			/* path A builds word 1 from in<cin> as C does */
	uint32_t tlo[3], thi[3], nr[3];	/* per task: the emit's words (0: the common ones), limms */
	int bare;			/* the tasks without their marks, counts, logs and wdf */
} pe3c = {
	.cc = { 3, 4 }, .inv = { 1, 1 }, .m = 0xffffffffu, .w2c = 0x100, .count = 1, .temps = 8,
	.r4 = { 0, 1, 0 }, .emit = 7, .probe_s1 = -1, .probe_s2 = -1,
};
static struct buf pe3b;
/* --each (to test): round r applies --pe3 keys each_spec[r % each_n] over the base settings */
static char *each_spec[64];
static unsigned each_n;
static __typeof__(pe3c) pe3_base;
static int eot_hw_set_base[2];
static uint32_t eot_hw_base[2];
#define PE3_MARK(k) (0xa0a0a0a0u + (k) * 0x10101010u)	/* a0a0a0a0, b0b0b0b0, c0c0c0c0 */
/*
 * --pix (SGX544, to test): the clear's pixel task writes its colour to o0 for the PBE
 * instead of storing it. b0: the limm with [skipinv]; b1: the limm ends the task (h18);
 * b2: the stores follow too; b3: fa440700 before the limm.
 */
static int pix_mode = -1;

/* --tex (SGX544, to test): the stock transfer's textured form; see the usage */
static int tex_mode, tex_rb;
static uint32_t tex_col = 0xff4080bf, tex_src_va;
/*
 * --tex's primary program: 12 data words (3 rows), then its code. The stock form has four code
 * words (DOUTU, DOUTI, DOUTT, HALT); c4-c7 make room for a second DOUTI and the like.
 * dw=24 gives both primaries 24 data words (rows 0-5) and starts the code there, for a second
 * DOUTI's own row; the PDS words' rows field (-r) has to say so (to test).
 */
#define TEX_DATA_WORDS		12u
#define TEX_DATA_WORDS_MAX	24u
#define TEX_CODE_WORDS_STOCK	4u
#define TEX_CODE_WORDS_MAX	8u
static uint32_t tex_w[TEX_DATA_WORDS_MAX], tex_c[TEX_CODE_WORDS_MAX];
static uint32_t tex_dw = TEX_DATA_WORDS;
static uint32_t tex_w_set, tex_c_set;

static int parse_tex(char *arg)
{
	for (char *t = strtok(arg, ","); t; t = strtok(NULL, ",")) {
		char *e = strchr(t, '=');
		uint32_t v;
		unsigned i;

		if (!e)
			return -1;
		*e = 0;
		v = (uint32_t)strtoul(e + 1, NULL, 0);
		if (!strcmp(t, "col"))
			tex_col = v;
		else if (!strcmp(t, "rb"))
			tex_rb = !!v;
		else if (!strcmp(t, "dw") && (v == TEX_DATA_WORDS || v == TEX_DATA_WORDS_MAX))
			tex_dw = v;
		else if (t[0] == 'w' && sscanf(t + 1, "%u", &i) == 1 && i < TEX_DATA_WORDS_MAX)
			tex_w[i] = v, tex_w_set |= 1u << i;
		else if (t[0] == 'c' && sscanf(t + 1, "%u", &i) == 1 && i < TEX_CODE_WORDS_MAX)
			tex_c[i] = v, tex_c_set |= 1u << i;
		else
			return -1;
	}
	return 0;
}

static void print_words(const uint32_t *w, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++)
		printf(" %08x", w[i]);
	printf("\n");
}

/* ---- instruction probes (--probe): hand-written USSE2 instructions in the render's pixel task ---- */

/*
 * --probe=FILE[,init=FILE2] (the 3D-only render, --ta r3d=1). FILE holds 64-bit USSE2
 * instructions, one a line: the low word, then the high word, in hex, `#` starting a comment.
 * init=FILE2 holds `REG VALUE` lines, each a temporary r4 up and a value, that the `limm`s
 * load before the probe. The mode, its splice point and the register contract are
 * docs/porting/cores/sgx544-a31.md, "Instruction probes".
 *
 * The render's pixel task is the copy shader at X.copy_use (sgxtex_copy_shader): `phas.i
 * #0, #0; or o0, pa0, #0 [skipinv end]`. The probe goes after the first instruction, which
 * set-up depends on, and before the second, where o0 takes pa0 as the output: the probe
 * leaves a p0 pixel's result in pa0, and the `or` moves it to o0.
 *
 * The task's registers on the SGX544 are the background block's pixel control word's window
 * (BG_PCTL_WINDOW_MASK), not DOUTU word 0's b24-31: the --copy round sets it from
 * PROBE_TASK_TEMPS, so r0-r7 are the probe's and pa0-pa1 sit above them.
 */
#define PROBE_WORDS_PER_INST	2u
#define PROBE_WORDS_MAX		1024u		/* the pixel task's window, the pixel heap's */
#define PROBE_INIT_MAX		64u
#define PROBE_TEMP_REGS		128u		/* r0-r127, a temporary's name */
#define PROBE_PRELOAD_FIRST	4u		/* the first temporary a preload may load: r4 */
#define PROBE_WORD_DIGITS	8
#define PROBE_HEX_DIGITS	"0123456789abcdefABCDEF"
#define PROBE_LINE_BYTES	8192
#define PROBE_HISTOGRAM_WORDS	256u		/* the distinct values the histogram keeps */
#define PROBE_LOW_WORD		0
#define PROBE_HIGH_WORD		1
#define PROBE_TAIL_WORDS	4u		/* probe_build()'s last two: or o0, pa0, #0; nop [end] */
#define PROBE_R1_OFF_BYTES	8u		/* --copy --probe -s: r1 stored at the probe page + 8 */
#define USSE2_ST_R1_AT_R0_LOW	0x80000001u	/* st.a.d r0, #0, r1 [moe], as -s's store */
#define USSE2_ST_R1_AT_R0_HIGH	0xf0220000u
#define USSE2_WDF_LOW		0x00000000u	/* wdf */
#define USSE2_WDF_HIGH		0xf9200000u
#define PROBE_DUMP_STEP_PX	8u		/* --probe-dump's row and column, every 8 pixels */
#define PROBE_QUAD_PX		2u		/* --probe-dump-file's layout: a 2 x 2 quad */
#define PROBE_BLOCK_PX		8u		/* and an 8 x 8 block */
#define PROBE_PIXEL_0		0u
#define PROBE_SKIPINV_SHIFT	23
#define PROBE_LIMM_WORDS	2u
#define PROBE_SHADER_SLOT	128u		/* the shader's slot, to the PBE's task at +0x80 */
#define PROBE_TASK_TEMPS	8u		/* r0-r7, all the probe may use: the window below sizes them */

/*
 * Background block word 1, the pixel control word, on the SGX544 (sgx544-a31.md, "The pixel
 * task's register window"). b27-29 is the pixel task's register window in fours: the
 * temporaries count up from r0 and the primary attributes take its top, pa0 at the window
 * less two. A temporary past the window reads another task's register and does not keep a
 * write. DOUTU word 0 b24-31 does not change it (C 2026-12-14).
 *
 * A drawn object's PDS state (its words 0-2 in the parameter buffer, as the TA writes them)
 * carries the same word at word 1, and the object's pixel task takes its window from there,
 * not from the background block's (sgx544-a31.md, "The drawn object's register window").
 */
#define BG_PCTL_WORD			1u	/* the background block's word 1 */
#define OBJ_PCTL_WORD			1u	/* a drawn object's word 1, the same word in its PDS state */
#define BG_PCTL_WINDOW_MASK		GENMASK(29, 27)	/* registers / 4 */
#define BG_PCTL_WINDOW_REGS_PER_UNIT	4u
#define BG_PCTL_WINDOW_UNITS_MAX	4u	/* 16 registers, the most tested (20-28 untried) */
/*
 * TODO: the window field is b27-31 (to 96 registers) and the bits below it go with the
 * window's size (sgx544-a31.md, "The pixel window to 96"); this mask and cap keep the
 * probe's windows to 16, where b13-16 alone ran. Words given whole (pctl=v, -m 1=) are
 * not checked against the observed hangs: a window of 28 with one DOUTI and a secondary
 * needs b24, and past 28 b25 with two DOUTIs, or none of b22-24, hung ("A window of 28
 * needs b24", "b25 past 28"; the rules are in sgx_frame544_test.c, pctl_known_hang()).
 */
#define PIXEL_TASK_PA_REGS		2u	/* pa0-pa1 at the window's top (the copy's sample in pa0) */
#define TEX_TASK_TEMPS			0u	/* the --tex task: phas.i; or o0, pa0, #0 */
#define TEX_RB_TASK_TEMPS		3u	/* --tex rb=1 adds r0 (the address) and r2 (pa0's copy) */
#define TEX_STORE_TASK_TEMPS		2u	/* -s adds the store's r0 (the address) and r1 (the word) */

/* A pixel control word with its window sized for temps temporaries and the attributes. */
static uint32_t pctl_window_sized(uint32_t pctl, uint32_t temps)
{
	uint32_t units = (temps + PIXEL_TASK_PA_REGS + BG_PCTL_WINDOW_REGS_PER_UNIT - 1) /
			 BG_PCTL_WINDOW_REGS_PER_UNIT;

	if (units > BG_PCTL_WINDOW_UNITS_MAX)
		die("the pixel task's registers are over the window's 16", E2BIG);
	return (pctl & ~BG_PCTL_WINDOW_MASK) | FIELD_PREP(BG_PCTL_WINDOW_MASK, units);
}

/* The render's pixel shader is sgxtex_copy_shader, what programs() puts at X.copy_use. */
#define PROBE_SHADER_OR		(2u)		/* its output step, `a0000000 28851001` */
static const uint32_t probe_nop_end[] = { 0x00000000, 0xf8040140 };	/* nop [end] */

static const char *probe_file, *probe_init_file;
static int probe_dump;
static const char *probe_dump_file;	/* --probe-dump-file=PATH */
static uint32_t probe_inst[PROBE_WORDS_MAX], probe_inst_n, probe_init_reg[PROBE_INIT_MAX],
		probe_init_val[PROBE_INIT_MAX], probe_init_n;
static uint32_t probe_prog[PROBE_WORDS_MAX], probe_prog_n;	/* the task's whole program */
static uint32_t probe_slot;	/* the code object's slot this build takes */

/*
 * --sec-probe=FILE (SGX544, a probe tool): the secondary program (the pixel
 * secondary PDS's DOUTU task, `nop [end]` by default) becomes FILE's words, in a
 * buffer of its own. The secondary task is the one that may write the sa
 * registers, so a probe that needs sa filled (texture state words, a uniform
 * array) loads them there with limm. FILE is --probe's format.
 */
#define SEC_PROBE_WORDS_MAX	256u
#define SEC_PROBE_BUF_BYTES	(SEC_PROBE_WORDS_MAX * 4u)
static const char *sec_probe_file;
static uint32_t sec_probe_w[SEC_PROBE_WORDS_MAX], sec_probe_n;
static struct buf secb;

/*
 * --probe-page-sa=N: a page for a probe's memory operations, its address in saN. The
 * secondary PDS program delivers it as the driver's draw-time constants are (sgx544-a31.md,
 * "Draw-time constants in sa: the pixel secondary program"): data row 0 the address and the
 * DOUTA control word (the sa register from b8), row 1 the DOUTU of the nop task (word 1 = 2,
 * the draw's; -b doutu|sec's word 1 overrides it), then the code: DOUTA row 0, DOUTU row 1, HALT. The pixel control word needs b17 for
 * the pixel task to see it; --probe-page-sa sets it in background block word 1.
 */
#define PROBE_PAGE_BYTES	0x100000u	/* 1 MiB: room for per-instance slots of a 512 x 512 target */
#define PROBE_PAGE_DWORDS	(PROBE_PAGE_BYTES / 4u)
#define PROBE_PAGE_LIST_MAX	64u		/* nonzero dwords printed after the render */
#define PROBE_SA_MAX		127u
#define PROBE_PDS_ROW_WORDS	4u		/* a data row: DS0 word 0 and 1, then two unused */
#define PROBE_PDS_DOUTA_ROW	0u
#define PROBE_PDS_DOUTU_ROW	1u
#define PROBE_PDS_DATA_ROWS	2u
#define PROBE_PDS_CODE_WORD	(PROBE_PDS_ROW_WORDS * PROBE_PDS_DATA_ROWS)
#define PROBE_PDS_WORDS		(PROBE_PDS_CODE_WORD + 3u)	/* DOUTA, DOUTU, HALT */
#define PROBE_PDS_SRC2_VAL_DOUTA	24u	/* the working DOUTAs' src2 field (sgx544_words.h) */
#define PROBE_PDS_SEL2_VAL	3u
#define PROBE_PDS_SEL3_VAL	1u
#define PROBE_PDS_DOUTU_W1_RAW_PIXEL	2u	/* the draw's pixel secondary's DOUTU word 1 (sgx544_words.h) */
#define PROBE_DOUTA_CTL_REG_SHIFT	8	/* the DOUTA control word: the sa register from b8 */
#define BG_PCTL_SECONDARY_FLAG	((uint32_t)BIT(17))	/* the pixel task sees the secondary's sa */
#define BG_SECONDARY_WORD	0u		/* the background block's word 0: the secondary's state word */
/* b27-31 of a PDS state word: the program's data words over 4 (sgx544_words.h); a two-row
 * secondary left at 0 runs its second row as code */
#define PDS_STATE_DATA_MASK		GENMASK(31, 27)
#define PDS_STATE_DATA_UNIT_WORDS	4u
static int probe_page_sa = -1;
static uint32_t probe_page_align_bytes;	/* --probe-page-align=BYTES: the registers get the page's first address so aligned */
static int probe_doutu_units_set;	/* --probe-doutu-units=N */
static uint32_t probe_doutu_units;
#define DOUTU_W0_UNITS_MASK	GENMASK(31, 24)	/* DOUTU word 0's temporaries count, in fours */

/* the address the page registers and the secondary hand the probe */
static uint32_t probe_page_addr(void);
/*
 * --probe-page-reg=N: the same page, its address put in rN by a `limm rN, #page [skipinv]` the
 * blit adds to the probe after init='s limms: no secondary program, no b17.
 */
#define PROBE_PAGE_REG_MAX	127u	/* r0-r127; at window 12 only r0-r7 are the probe's, at 20 r0-r17 */
static int probe_page_reg = -1;
/*
 * --probe-page-keep: the page is zeroed once, not before every round. The driver flushes and
 * invalidates the system-level cache before each kick, not after a job, so a pixel task's
 * stores can sit in that cache when the job completes; the next round's kick writes them back,
 * and the page report after round 2 shows round 1's stores (-n 2).
 */
static int probe_page_keep;
/*
 * --probe-page-reg2=M:OFF: a second register, rM = the page + OFF bytes, by a second limm after
 * --probe-page-reg's (for the repeat probes: which base register an iteration reads).
 */
static int probe_page_reg2 = -1;
static uint32_t probe_page_reg2_off_bytes;
static struct buf pageb;

/*
 * --probe-reps=N: the render N times, timed. The GPU timer (SGX_CR_TIMER, 0x0144) counts at
 * the core clock / 16, 18.75 MHz at 300 MHz (sgx544-a31.md); the module samples it at each
 * job's start and end with job_timing=1 and lists the last PVRSGX_GPUTIME_RING_ENTRIES jobs
 * in debugfs pvrsgx_job_times, one line each:
 *   id kind cores start_bank0 end_bank0 delta_bank0 start_core0 end_core0 delta_core0
 *   start_core1 end_core1 delta_core1 start_ns end_ns delta_ns
 */
#define PROBE_REPS_MAX		255u		/* below the module's ring of 256 jobs */
#define GPU_TIMER_HZ		18750000ull	/* SGX_CR_TIMER: 300 MHz / 16 */
#define NSEC_PER_USEC		1000ull
#define USEC_PER_SEC		1000000ull
#define PROBE_TIMES_DIR		"/sys/kernel/debug/dri"
#define PROBE_TIMES_NAME	"pvrsgx_job_times"
#define PROBE_JOB_TIMING_PARAM	"/sys/module/powervr_sgx/parameters/job_timing"
#define PROBE_TIMES_FIELDS	15		/* the fields of a job line */
#define PROBE_TIMES_KIND_BYTES	16
#define PROBE_TIMER_BANKS	3u		/* bank0, core0, core1 */
#define PROBE_JOBS_MAX		256u		/* the module's ring, PVRSGX_GPUTIME_RING_ENTRIES */
static unsigned probe_reps;
/*
 * --probe-target=W: the --copy transfer's target, W x W (TA_TILE_PX steps, up to
 * PROBE_TARGET_PX_MAX: 4 MiB); a --ta render's stays within its region array's TGT_PX_MAX.
 */
#define PROBE_TARGET_PX_MAX	1024u
static uint32_t probe_target_px;
static const char *probe_times_file;

static int sec_probe_load(void)
{
	char buf[PROBE_LINE_BYTES];
	FILE *f = fopen(sec_probe_file, "r");

	if (!f) {
		fprintf(stderr, "powervr_sgx_blit: --sec-probe: %s: %s\n", sec_probe_file, strerror(errno));
		return -1;
	}
	while (fgets(buf, sizeof(buf), f)) {
		char *c = strchr(buf, '#');
		unsigned lo, hi;

		if (c)
			*c = 0;
		if (sscanf(buf, "%x %x", &lo, &hi) != PROBE_WORDS_PER_INST)
			continue;
		if (sec_probe_n + PROBE_WORDS_PER_INST > SEC_PROBE_WORDS_MAX) {
			fclose(f);
			fprintf(stderr, "powervr_sgx_blit: --sec-probe: over %u words\n", SEC_PROBE_WORDS_MAX);
			return -1;
		}
		sec_probe_w[sec_probe_n++] = lo;
		sec_probe_w[sec_probe_n++] = hi;
	}
	fclose(f);
	return sec_probe_n ? 0 : -1;
}

/* A line's two words: 1, 0 if empty or a comment, -1 once it says what is wrong. */
static int probe_split(char *s, uint32_t v[2], const char *what)
{
	char *a = strtok(s, " \t\r\n"), *b = a ? strtok(NULL, " \t\r\n") : NULL;
	char *c = b ? strtok(NULL, " \t\r\n") : NULL;

	if (!a)
		return 0;
	if (!b || c || strlen(a) > PROBE_WORD_DIGITS || strlen(b) > PROBE_WORD_DIGITS ||
	    strspn(a, PROBE_HEX_DIGITS) != strlen(a) || strspn(b, PROBE_HEX_DIGITS) != strlen(b)) {
		fprintf(stderr, "powervr_sgx_blit: --probe: a line is %s: \"%s\"\n", what, a);
		return -1;
	}
	v[0] = (uint32_t)strtoul(a, NULL, 16);
	v[1] = (uint32_t)strtoul(b, NULL, 16);
	return 1;
}

/* An instruction's line, or with init a `REG VALUE` one: there the first is a temporary. */
static int probe_line(char *s, int init)
{
	uint32_t v[2];
	int r = probe_split(s, v, init ? "REG VALUE in hex, REG a temporary r4 up" : "LOW HIGH in hex");

	if (r <= 0)
		return r;
	if (init) {
		if (v[0] < PROBE_PRELOAD_FIRST || v[0] >= PROBE_TEMP_REGS)
			return fprintf(stderr, "powervr_sgx_blit: --probe init: a temporary is r%u up, "
				       "r%u down: r%x\n", PROBE_PRELOAD_FIRST, PROBE_TEMP_REGS - 1, v[0]), -1;
		if (probe_init_n == PROBE_INIT_MAX)
			return fprintf(stderr, "powervr_sgx_blit: --probe init: over %u values\n",
				       PROBE_INIT_MAX), -1;
		probe_init_reg[probe_init_n] = v[0];
		probe_init_val[probe_init_n++] = v[1];
	} else {
		if (probe_inst_n + PROBE_WORDS_PER_INST > PROBE_WORDS_MAX)
			return fprintf(stderr, "powervr_sgx_blit: --probe: over %u words\n",
				       PROBE_WORDS_MAX), -1;
		probe_inst[probe_inst_n++] = v[0];
		probe_inst[probe_inst_n++] = v[1];
	}
	return 0;
}

/* A probe file's lines, each to probe_line: 0, or -1 once a line said so. */
static int probe_read(const char *path, int init)
{
	char buf[PROBE_LINE_BYTES];
	FILE *f = fopen(path, "r");
	int e = 0;

	if (!f) {
		fprintf(stderr, "powervr_sgx_blit: --probe: %s: %s\n", path, strerror(errno));
		return -1;
	}
	while (!e && fgets(buf, sizeof(buf), f)) {
		char *c = strchr(buf, '#');

		if (c)
			*c = 0;
		e = probe_line(buf, init);
	}
	if (!e && ferror(f)) {
		fprintf(stderr, "powervr_sgx_blit: --probe: %s: %s\n", path, strerror(errno));
		e = -1;
	}
	fclose(f);
	return e;
}

/* The probe's file (the program) and the init's, when it has one: 0, or -1. */
static int probe_load(void)
{
	return probe_read(probe_file, 0) || (probe_init_file && probe_read(probe_init_file, 1)) ? -1 : 0;
}

/* One more instruction in the program. */
static void probe_add(uint32_t lo, uint32_t hi)
{
	if (probe_prog_n + PROBE_WORDS_PER_INST > PROBE_WORDS_MAX)
		die("--probe: the program is over the pixel window", E2BIG);
	probe_prog[probe_prog_n++] = lo;
	probe_prog[probe_prog_n++] = hi;
}

/*
 * The task: phas.i, the init's `limm`s (sgxtex's words, with [skipinv]), the probe, the
 * output step, nop [end]. The output step's `or o0, pa0, #0 [skipinv end]` ends the task
 * once its register is at p0, and p0's words (phas.i, the `or`) ran for every pixel before
 * any of the probe: so the probe's words run, and a probe of no words ends at the output step.
 * The probe's words are added as they are written (nop ends after it, unreached); an [end]
 * on the probe's last word would end it at once.
 */
static uint32_t probe_build(void)
{
	probe_prog_n = 0;
	probe_add(sgxtex_copy_shader[0], sgxtex_copy_shader[1]);
	for (uint32_t i = 0; i < probe_init_n; i++) {
		uint32_t w[PROBE_LIMM_WORDS];

		sgxtex_usse2_limm(w, probe_init_reg[i], probe_init_val[i]);
		probe_add(w[PROBE_LOW_WORD], w[PROBE_HIGH_WORD] | SKIPINV);
	}
	if (probe_page_reg >= 0) {	/* --probe-page-reg: the page's address in rN */
		uint32_t w[PROBE_LIMM_WORDS];

		sgxtex_usse2_limm(w, (uint32_t)probe_page_reg, probe_page_addr());
		probe_add(w[PROBE_LOW_WORD], w[PROBE_HIGH_WORD] | SKIPINV);
	}
	if (probe_page_reg2 >= 0) {	/* --probe-page-reg2: rM = the page + OFF */
		uint32_t w[PROBE_LIMM_WORDS];

		sgxtex_usse2_limm(w, (uint32_t)probe_page_reg2, probe_page_addr() + probe_page_reg2_off_bytes);
		probe_add(w[PROBE_LOW_WORD], w[PROBE_HIGH_WORD] | SKIPINV);
	}
	for (uint32_t i = 0; i < probe_inst_n; i += PROBE_WORDS_PER_INST)
		probe_add(probe_inst[i], probe_inst[i + PROBE_HIGH_WORD]);
	probe_add(sgxtex_copy_shader[PROBE_SHADER_OR], sgxtex_copy_shader[PROBE_SHADER_OR + PROBE_HIGH_WORD]);
	probe_add(probe_nop_end[0], probe_nop_end[1]);
	return probe_prog_n;
}

/*
 * The probe's USSE2 code object (UPLOAD_CODE, docs/UAPI.md): only a BO_CODE object takes
 * UPLOAD_CODE, and each call must land past every earlier one (keep_size = 1: the pixels'
 * program after phas.i, at one address, is no upload at all). So the object is opened to the
 * whole pixel window, and each build writes after the last, as sgxtex pairs them. Every
 * 0x100 slot is fresh code: the PDS's slot field holds 0-31 of a 0x2000-byte window.
 */
#define PROBE_SLOT_BYTES	0x100u		/* a task's slot, the PBE's task after it */
#define PROBE_SLOT_LIMIT	32u		/* the PDS slot field's 5 bits */
#define PROBE_OBJECT_BYTES	(PROBE_SLOT_LIMIT * PROBE_SLOT_BYTES)

#define PROBE_USE_OFF		0x180u		/* after the copy shader's 0x80 slot (X.copy_use's 4 words);
						 * the PBE's own task, not a pixel task's. A probe goes at
						 * X.copy_use, its program's words the copy's with the splice */
#define PROBE_PDS_DS0		4u		/* a primary PDS program's DOUTU word 0 in the PDS layout */

/* Each build's task into a new slot: the PBE's task after it, then. */
static int copy_mode;	/* --copy: set by main(), before probe_upload() and programs() */
static int probe_early;	/* the probe read and built before programs() (main()) */

static void probe_upload(uint32_t n)
{
	uint32_t va;

	if (n * 4 > PROBE_SHADER_SLOT)
		die("--probe: the task is over the copy's slot", E2BIG);
	if (probe_slot == PROBE_SLOT_LIMIT)
		die("--probe: over the pixel window's 32 slots (fewer rounds)", E2BIG);
	if (!probec.cpu)	/* before programs(), so the PDS keeps its slot, and the addresses */
		probec = bo(DRM_POWERVR_SGX_HEAP_USSE_PIXEL, PROBE_OBJECT_BYTES);
	va = probec.va + probe_slot++ * PROBE_SLOT_BYTES;
	put(&probec, va, probe_prog, n);
	upload(&probec, va, n * 4);
	if (verbose) {
		printf("--probe: the pixel task at 0x%08x:", va);
		print_words(probe_prog, n);
	}
}

/*
 * --probe-dump-file: the target's words as they are (o0 rotated, as the report's) to PATH,
 * row by row, and how the value is laid out: how many 2 x 2 quads hold one value and how many
 * four different ones, and how many 8 x 8 blocks one value. A per-instance register reads as
 * four values a quad; a per-quad one as one value a quad but not a block.
 */
static int block_same(const uint32_t *p, uint32_t x0, uint32_t y0, uint32_t side)
{
	for (uint32_t y = y0; y < y0 + side; y++)
		for (uint32_t x = x0; x < x0 + side; x++)
			if (p[y * tgt_px + x] != p[y0 * tgt_px + x0])
				return 0;
	return 1;
}

static void probe_layout(const uint32_t *p)
{
	uint32_t quads = 0, quad_same = 0, quad_distinct = 0, blocks = 0, block_one = 0;
	FILE *f;

	if (!probe_dump_file)
		return;
	f = fopen(probe_dump_file, "wb");
	if (!f || fwrite(p, sizeof(*p), (size_t)tgt_px * tgt_px, f) != (size_t)tgt_px * tgt_px)
		fprintf(stderr, "powervr_sgx_blit: --probe-dump-file %s: %s\n", probe_dump_file, strerror(errno));
	if (f)
		fclose(f);
	for (uint32_t y = 0; y + PROBE_QUAD_PX <= tgt_px; y += PROBE_QUAD_PX)
		for (uint32_t x = 0; x + PROBE_QUAD_PX <= tgt_px; x += PROBE_QUAD_PX) {
			uint32_t a = p[y * tgt_px + x], b = p[y * tgt_px + x + 1];
			uint32_t c = p[(y + 1) * tgt_px + x], d = p[(y + 1) * tgt_px + x + 1];

			quads++;
			quad_same += a == b && a == c && a == d;
			quad_distinct += a != b && a != c && a != d && b != c && b != d && c != d;
		}
	for (uint32_t y = 0; y + PROBE_BLOCK_PX <= tgt_px; y += PROBE_BLOCK_PX)
		for (uint32_t x = 0; x + PROBE_BLOCK_PX <= tgt_px; x += PROBE_BLOCK_PX) {
			blocks++;
			block_one += block_same(p, x, y, PROBE_BLOCK_PX);
		}
	printf("probe layout: %u/%u quads one value, %u/%u four values, %u/%u 8x8 blocks one value\n",
	       quad_same, quads, quad_distinct, quads, block_one, blocks);
	printf("probe layout: the first 8 x 8 block, row by row:");
	for (uint32_t y = 0; y < PROBE_BLOCK_PX && y < tgt_px; y++)
		for (uint32_t x = 0; x < PROBE_BLOCK_PX && x < tgt_px; x++)
			printf(" %08x", p[y * tgt_px + x]);
	printf("\n");
}

/*
 * After the render: pixel (0,0)'s value, and how many of the 64 x 64 equal it; with
 * --probe-dump, every distinct value and its count (the first 256 values: the colours a
 * probe writes are few).
 */
static void probe_report(const struct buf *dst)
{
	const uint32_t *p = (const uint32_t *)dst->cpu;
	uint32_t val[PROBE_HISTOGRAM_WORDS], cnt[PROBE_HISTOGRAM_WORDS], n = 0, v = p[PROBE_PIXEL_0];
	uint32_t same = 0, rest = 0;

	for (uint32_t i = 0; i < tgt_px * tgt_px; i++) {
		uint32_t k;

		same += p[i] == v;
		for (k = 0; k < n && val[k] != p[i]; k++)
			;
		if (k == n) {
			if (n == PROBE_HISTOGRAM_WORDS) {
				rest++;
				continue;
			}
			val[n] = p[i], cnt[n++] = 0;
		}
		cnt[k]++;
	}
	printf("probe: 0x%08x (%u/%u)\n", v, same, tgt_px * tgt_px);
	probe_layout(p);
	if (!probe_dump)
		return;
	/* the target is 64 x 64 words, row by row: a row and a column, for a value that varies */
	printf("probe: row 0 at x = 0, 8, ... 56, 63:");
	for (uint32_t x = 0; x < tgt_px; x += PROBE_DUMP_STEP_PX)
		printf(" %08x", p[x]);
	printf(" %08x\n", p[tgt_px - 1]);
	printf("probe: column 0 at y = 0, 8, ... 56, 63:");
	for (uint32_t y = 0; y < tgt_px; y += PROBE_DUMP_STEP_PX)
		printf(" %08x", p[y * tgt_px]);
	printf(" %08x\n", p[(tgt_px - 1) * tgt_px]);
	for (uint32_t k = 0; k < n; k++)
		printf("probe: 0x%08x x%u\n", val[k], cnt[k]);
	if (rest)
		printf("probe: %u more values than the histogram's %u\n", rest, PROBE_HISTOGRAM_WORDS);
}

static uint32_t probe_page_addr(void)
{
	uint32_t a = probe_page_align_bytes;

	return a ? (pageb.va + a - 1) & ~(a - 1) : pageb.va;
}

/*
 * --probe-page-sa: the page's nonzero dwords after the render, as dword offset and value (the
 * first PROBE_PAGE_LIST_MAX), and how many there were.
 */
static void probe_page_report(void)
{
	const volatile uint32_t *p = (const volatile uint32_t *)pageb.cpu;
	uint32_t n = 0;

	for (uint32_t i = 0; i < PROBE_PAGE_DWORDS; i++) {
		if (!p[i])
			continue;
		if (n < PROBE_PAGE_LIST_MAX)
			printf("probe page dword %u (+0x%x): 0x%08x\n", i, i * 4u, p[i]);
		n++;
	}
	printf("probe page: %u nonzero dwords of %u\n", n, PROBE_PAGE_DWORDS);
}

/*
 * The end-of-tile emit: the event task's emit (00c00082 fb20b108) with l21-25 = 25, h18 set
 * and h0-15 clear, or --eot lo=, hi= as given. 2 words.
 */
static uint32_t eot_emit_word(uint32_t *w)
{
	w[0] = eot_hw_set[0] ? eot_hw[0] :
	       FIELD_PREP(EOT_HW0_L_MASK, EOT_HW0_L_EMIT) |
	       (0x00c00082u & ~(EOT_HW0_L_MASK | EOT_HW0_RPT_MASK));
	w[1] = eot_hw_set[1] ? eot_hw[1] : (0xfb20b108u & 0xffff0000u) | EOT_HW1_LOW;
	return 2;
}

/* -5's end-of-tile task into eot_words: fa440700, limm r0-r5, emit [end] (to test). */
static void eot_emit_words(const struct sgxtex_surface *dst)
{
	uint32_t r[6] = {
		EOT_R0_RENDER, dst->addr, 0x1f, eot_emit_r3_dst ? dst->addr : eot_emit_r3, eot_emit_r4,
		eot_emit_r5_zero ? 0 :
		FIELD_PREP(EOT_R5_WIDTH_MASK, dst->w - 1) |
		((uint32_t)(dst->h - 1) << EOT_R5_HEIGHT_SHIFT),
	};

	uint32_t n = 0, mark[8];

	for (int i = 0; i < 6; i++)
		if (eot_r_set[i])
			r[i] = eot_r_val[i];

	if (eot_mark) {
		sgxtex_usse2_probe_store(mark, eot_mark_addr, EOT_MARK_WORD);	/* limm, limm, st, wdf */
		mark[1] |= SKIPINV;
		mark[3] |= SKIPINV;
		if (eot_mark_mode & 2) {
			mark[5] |= SKIPINV;
			mark[7] |= SKIPINV;
		}
	}
	if (eot_mark && !(eot_mark_mode & 1))
		memcpy(eot_words + n, mark, sizeof(mark)), n += 8;
	eot_words[n++] = 0;
	eot_words[n++] = 0xfa440700;
	if (eot_mark && (eot_mark_mode & 1))
		memcpy(eot_words + n, mark, sizeof(mark)), n += 8;
	for (int i = 0; i < 6; i++, n += 2) {
		sgxtex_usse2_limm(eot_words + n, i, r[i]);
		eot_words[n + 1] |= SKIPINV;
	}
	n += eot_emit_word(eot_words + n);
	eot_n = n;
	if (verbose) {
		printf("end-of-tile emit task:");
		print_words(eot_words, eot_n);
	}
}

/* USSE2 words for the --pe3 tasks, from sgx2-asm (mesa/src/sgx/isa/sgx2.xml), low word first */
static const uint32_t u2_st_r0_0_r1[2] = { 0x80000001, 0xf0220000 };	/* st.a.d r0, #0, r1 [moe] */
static const uint32_t u2_st_r0_1_pa0[2] = { 0xa0000080, 0xf0220000 };	/* st.a.d r0, #1, pa0 [moe] */
static const uint32_t u2_st_r0_2_pa1[2] = { 0xa0000101, 0xf0220000 };	/* st.a.d r0, #2, pa1 [moe] */
static const uint32_t u2_ld_r1_r0_3[2] = { 0xa0200180, 0xe8230000 };	/* ld.a.d r1, r0, #3 [moe] */
static const uint32_t u2_st_r0_3_r1[2] = { 0x80000181, 0xf0220000 };	/* st.a.d r0, #3, r1 [moe] */
static const uint32_t u2_imae_inc[2] = { 0x80204082, 0xa8020000 };	/* imae r1, r1, #1, r2 */
static const uint32_t u2_imae_log[2] = { 0x80604400, 0xa8020080 };	/* imae r3, r1, #8, r0 [t2=u32] */
static const uint32_t u2_st_r3_4_pa0[2] = { 0xa000c200, 0xf0220000 };	/* st.a.d r3, #4, pa0 [moe] */
static const uint32_t u2_st_r3_5_pa1[2] = { 0xa000c281, 0xf0220000 };	/* st.a.d r3, #5, pa1 [moe] */
static const uint32_t u2_wdf_w[2] = { 0x00000000, 0xf9200000 };		/* wdf */
static const uint32_t u2_st_r3_4_r4[2] = { 0x8000c204, 0xf0220000 };	/* st.a.d r3, #4, r4 [moe] */

/* one instruction with [skipinv] */
static uint32_t put_si(uint32_t *w, const uint32_t *insn)
{
	w[0] = insn[0];
	w[1] = insn[1] | SKIPINV;
	return 2;
}

/*
 * --pe3's task k (0 A, 1 B, 2 C), every instruction with [skipinv]: store PE3_MARK(k) at
 * its report area (pe3b + 0x1000 * k, word 0); with count, add 1 to word 3 (and with douta,
 * log pa0, pa1 at +0x10 + 8 * the old count); with douta, pa0 and pa1 to words 1 and 2;
 * wdf; fa440700; the -5 limms (r4 its own); the emit, or with emit's bit k clear nop [end].
 */
static uint32_t pe3_task(uint32_t *w, int k, const struct sgxtex_surface *dst)
{
	uint32_t n = 0, base = pe3b.va + 0x1000 * k;
	uint32_t r[6] = {
		EOT_R0_RENDER, dst->addr, 0x1f, eot_emit_r3_dst ? dst->addr : eot_emit_r3, pe3c.r4[k],
		eot_emit_r5_zero ? 0 :
		FIELD_PREP(EOT_R5_WIDTH_MASK, dst->w - 1) |
		((uint32_t)(dst->h - 1) << EOT_R5_HEIGHT_SHIFT),
	};

	for (int i = 0; i < 6; i++) {
		if (eot_r_set[i] && i != 4)
			r[i] = eot_r_val[i];
		/*
		 * r<i><task>=: 1 a value, 2 the destination's address, 3 its extents, 4 --tex's
		 * source, 5 its pitch as the emit's r2 takes it
		 */
		if (pe3c.rk[k][i])
			r[i] = pe3c.rk[k][i] == 5 ? dst->pitch * EOT_PX_BYTES / EOT_R2_PITCH_UNIT_BYTES - 1 :
			       pe3c.rk[k][i] == 4 ? tex_src_va : pe3c.rk[k][i] == 2 ? dst->addr :
			       pe3c.rk[k][i] == 3 ?
			       FIELD_PREP(EOT_R5_WIDTH_MASK, dst->w - 1) |
			       ((uint32_t)(dst->h - 1) << EOT_R5_HEIGHT_SHIFT) : pe3c.rkv[k][i];
	}
	if (pe3c.bare)		/* bare=1: fa440700, the limms and the emit alone */
		goto task;
	if (pe3c.dump) {	/* r0-r3 and pa0-pa3 as the task starts, to base + 0x800 */
		sgxtex_usse2_limm(w + n, 7, base + 0x800), w[n + 1] |= SKIPINV, n += 2;
		for (uint32_t i = 0; i < 8; i++) {
			/* st.a.d r7, #i, r<i> or pa<i - 4> [moe] (sgx2-asm) */
			w[n++] = (i < 4 ? 0x8001c000u : 0xa001c000u) | i << 7 | (i & 3);
			w[n++] = 0xf0220000u | SKIPINV;
		}
	}
	sgxtex_usse2_limm(w + n, 0, base), w[n + 1] |= SKIPINV, n += 2;
	sgxtex_usse2_limm(w + n, 1, PE3_MARK(k)), w[n + 1] |= SKIPINV, n += 2;
	n += put_si(w + n, u2_st_r0_0_r1);
	if (pe3c.count && !pe3c.dump) {
		n += put_si(w + n, u2_ld_r1_r0_3);
		n += put_si(w + n, u2_wdf_w);
		if (pe3c.douta) {
			n += put_si(w + n, u2_imae_log);
			n += put_si(w + n, u2_st_r3_4_pa0);
			n += put_si(w + n, u2_st_r3_5_pa1);
		}
		sgxtex_usse2_limm(w + n, 2, 1), w[n + 1] |= SKIPINV, n += 2;
		n += put_si(w + n, u2_imae_inc);
		n += put_si(w + n, u2_st_r0_3_r1);
	}
	if (pe3c.douta) {
		n += put_si(w + n, u2_st_r0_1_pa0);
		n += put_si(w + n, u2_st_r0_2_pa1);
	}
	if (pe3c.seq) {		/* the run order: log[counter] = this task's mark, at A's page + 0xc00 */
		sgxtex_usse2_limm(w + n, 0, pe3b.va + 0xc00), w[n + 1] |= SKIPINV, n += 2;
		n += put_si(w + n, u2_ld_r1_r0_3);
		n += put_si(w + n, u2_wdf_w);
		n += put_si(w + n, u2_imae_log);	/* r3 = r1 * 8 + r0 */
		sgxtex_usse2_limm(w + n, 4, PE3_MARK(k)), w[n + 1] |= SKIPINV, n += 2;
		n += put_si(w + n, u2_st_r3_4_r4);
		sgxtex_usse2_limm(w + n, 2, 1), w[n + 1] |= SKIPINV, n += 2;
		n += put_si(w + n, u2_imae_inc);
		n += put_si(w + n, u2_st_r0_3_r1);
	}
	n += put_si(w + n, u2_wdf_w);
task:
	w[n++] = 0;
	w[n++] = 0xfa440700;
	for (uint32_t i = 0; i < (pe3c.nr[k] ? pe3c.nr[k] : 6) && i < 6; i++, n += 2) {
		sgxtex_usse2_limm(w + n, i, r[i]);
		w[n + 1] |= SKIPINV;
	}
	if (pe3c.emit >> k & 1) {
		if (pe3c.emit2) {	/* the same emit without end (h18) first */
			n += eot_emit_word(w + n);
			w[n - 1] &= ~(1u << 18);
		}
		eot_emit_word(w + n);
		if (pe3c.tlo[k])
			w[n] = pe3c.tlo[k];
		if (pe3c.thi[k])
			w[n + 1] = pe3c.thi[k];
		n += 2;
	} else {
		w[n++] = 0;
		w[n++] = 0xf8040140;	/* nop [end] */
	}
	return n;
}
static uint32_t pbe_va;
/* -W w2, -O bits (bring-up): the clear's DOUTU word 2, and bits ORed into its word 0 */
static uint32_t clear_w2, clear_w0_or, clear_w1 = 4;
/* -A off (bring-up): an inline clear shader at this offset in the code object (default 0x140) */
static uint32_t clear_off = 0x140;
/* -a off (bring-up): a clear shader in its own code object starts this far into it */
static uint32_t clear_bo_off;
static int temps_set;
/* -i n (bring-up): the pixel-event program's task words get b24-31 = n, the clear's untouched */
static int ev_temps_set;
static uint32_t ev_temps;
static uint32_t temps_field;
/* -l: tile width log2; -N (USSE2): no fa440700 before nop [end] */
static int tile_log2_set, no_end_word;
/* -S given (USSE2: -K alone only changes the colour of the clear of stores) */
static int clear_s;
/* -r (SGX544): the background PDS words' row field; -s: the clear's probe store */
static uint32_t bg_rows_shift;
static int bg_rows_set;
static uint32_t bg_rows[2];
/*
 * -b (SGX544, bring-up): transfer forms to test, none settled. CAND_* bits, and the values
 * that pctl and pri take.
 */
enum {
	CAND_pctl_flag = BIT(0),
	CAND_rows28_flag = BIT(1),
	CAND_obj_flag = BIT(2),
	CAND_doutu_flag = BIT(3),
	CAND_pri_flag = BIT(4),
	CAND_sec_flag = BIT(5),
	CAND_rows3_flag = BIT(6),
	CAND_tile32_flag = BIT(7),
};
static const char *const cand_names[] = { "pctl", "rows28", "obj", "doutu", "pri", "sec", "rows3", "tile32" };
static uint32_t cand;
static uint32_t cand_pctl = 0x0801e000, cand_pri_w4 = 0x0000f800;
/* -1 given: the clear's DOUTU word 1 as given, whatever -b says */
static int clear_w1_set;
/* the secondary program's DOUTU word 1 (sgxtex: 4) */
static int sec_w1_set;
static uint32_t sec_w1;
/* -f, -d, -m: words poked into the primary and secondary PDS programs and the background block */
#define MAX_POKES 32
struct poke {
	uint32_t i, v;
};
static struct poke pri_poke[MAX_POKES], sec_poke[MAX_POKES], bg_poke[MAX_POKES];
static int n_pri_poke, n_sec_poke, n_bg_poke;
static int probe_set;
static uint32_t probe_addr;
static struct buf probeb;
#define PROBE_WORD 0x600dc0deu
static uint32_t tile_log2;
static int pbe_set[5];
static uint32_t pbe_val[5];
/* -K (bring-up): the clear writes 0x12345678 instead, to tell its pixels from other writes */
static const uint32_t clear_shader_k[4] = { 0x00000000, 0xfa440700, 0x00145678, 0xfc244111 };

/* A PDS program built in 2-dword rows, into client memory in the core's layout. */
static uint32_t put_pds(struct buf *b, uint32_t va, const uint32_t *w, uint32_t rows, uint32_t code)
{
	uint32_t t[64];
	uint32_t out = sgxtex_pds_layout(t, w, rows, code);

	put(b, va, t, out * 4 + code);
	return out;
}

/*
 * Each blit's end-of-tile program goes to the next 128 bytes of the code
 * object: once mapped, a code object only takes uploads past its end.
 */
/*
 * PDS words (docs/PDS.md): MOVS, the ALU, and BRA with b23. On the SGX544 a MOVS's src2 row
 * is bits 12-17 (sgx544-a31.md, "--tex": the stock DOUTT's source at src2 row 1 = words 6, 7
 * reaches the texture unit), so out0's select is bit 11 alone (0 or 1); s1-s3 keep their
 * bits, though only s2 (bits 7-8, a DOUTU's third word) has been seen to matter.
 */
#define PE_MOVS(r1, r2, s0, s1, s2, s3, d) \
	(0x07000000u | (r1) << 18 | (r2) << 12 | ((s0) & 1) << 11 | (s1) << 9 | (s2) << 7 | (s3) << 5 | (d))
#define PE_ALU(op, s, s1, s2, dst) (0x07000000u | (uint32_t)(op) << 28 | (s) << 27 | (s1) << 16 | (s2) << 9 | (dst))
#define PE_BRA(cc, inv, t) (0x90000000u | (uint32_t)(cc) << 24 | (uint32_t)(inv) << 23 | (t))
#define PE_NEVER(t) PE_BRA(7, 1, t)	/* b23 inverts: never taken (sgx544-a31.md) */
#define PE_ALWAYS(t) PE_BRA(7, 0, t)
#define PE_DOUTU 5
/*
 * A DOUTU of src1 row r with the third word's select s2 (bits 7-8). Word 1 comes from the
 * select in bits 5-6: 1 (src1's high word) in the working programs' DOUTUs, where our older
 * form had 0 there and 1 in bits 9-10 (G; sgx544-a31.md, "A TA pass"). --dsel-old builds the older form.
 */
static int dsel_old;
#define PE_DOUTU_W(r, s2) (dsel_old ? PE_MOVS(r, 0, 0, 1, s2, 0, PE_DOUTU) : PE_MOVS(r, 0, 0, 0, s2, 1, PE_DOUTU))
#define PE_DOUTA 6
#define PDS_HALT_WORD 0xaf000000u
/* The transfer command's tile range: x at b16-31, y at b0-15 (docs/TEX.md, word 12). */
#define XFER_TILE_X_MASK GENMASK(31, 16)
#define XFER_TILE_Y_MASK GENMASK(15, 0)
/* CORE_ID: the core at b16-31, the rest its configuration (the kernel's SGX_sgxinfo). */
#define CORE_ID_CORE_MASK GENMASK(31, 16)
#define CORE_ID_SGX530_TEXT 0x0112
#define CORE_ID_SGX544_TEXT 0x0119

/*
 * --pe3's pixel-event program (to test): 12 data words, then its code at +0x30, by the reading
 * every run so far fits (sgx544-a31.md, "Sixth round"): the data is PDS.md's two-dword
 * interleave (ds0[n] at word (n >> 1) * 4 + (n & 1), ds1[n] two words further); an S1 operand
 * counts 16-bit halves as PDS.md says (8 is ds0[4], word 8); an S2 operand counts DS1 words
 * (4 is ds1[4], word 10); a DOUTU's src1 row r is words 4r and 4r + 1, and src2 row 0's
 * select 2 reads word 3 (select 3, word 2, G). Data words:
 *    0 A.w0  1 A.w1  2 B.w2  3 A.w2 | 4 B.w0  5 B.w1  6 c  7 0 | 8 C.w0  9 C.w2  10 m  11 0x100
 *   [douta: and ds1[0x30], ds0[1], ds1[0]; and ds1[0x31], ds0[1], ds1[0]      zeros
 *           douta in0 (2: in1), src2 row 0x18 hi                           pa0
 *           (3: or ds1[0x32] and ds1[0x33], ds0[1], ds1[5]; douta in0; douta in1, row 0x19)]
 *           bra.cc<cc0> [b23 inv0] LB
 *           bra.cc<cc1> [b23 inv1] LC
 *           doutu row 0 lo, row 0 hi, src2 row 0 sel 2  A: words 0, 1, 3
 *           halt
 *   LB:     doutu row 1 lo, row 1 hi, src2 row 0 sel 3  B: words 4, 5, 2
 *           halt
 *   LC:     or ds0[0x30], ds0[4], ds1[3]            word 8 (C.w0) | word 7 (0)
 *           and ds0[0x31], in0, ds1[4]              in0 & word 10 (m)
 *           or ds0[0x31], ds0[0x31], ds1[2]         | word 6 (c)
 *           doutu ds0[0x30], ds0[0x31], src2 row 0 sel 2    C: word 2 is A.w2 (word 3)
 *           halt
 *   (ain0=1: A builds its word 1 as C does, from its own word 0, m and c, before its doutu;
 *   c2=1: C is doutu row 2 lo, row 2 hi, src2 row 0 sel 2: words 8, 9 (w2c as word 1), 3;
 *   s1=f / s2=f: A's word 0 from one OR into ds0[0x30], with ds1[0] or ds0[1])
 * Branch targets count from the first code word (C). hi= has no effect any more.
 */
static void pe3_program(void)
{
	uint32_t m[40] = {}, n = 12, k, lb, lc, use[3], alen;

	for (k = 0; k < 3; k++)
		use[k] = sgxtex_doutu(X.eot_use + 0x100 * k, pe3c.temps);
	m[0] = use[0];
	m[1] = pe3c.w1_task[0] ? use[0] : pe3c.w1[0];
	m[2] = pe3c.w2_task[1] ? use[1] : pe3c.w2[1];
	m[3] = pe3c.w2_task[0] ? use[0] : pe3c.w2[0];
	m[4] = use[1];
	m[5] = pe3c.w1_task[1] ? use[1] : pe3c.w1[1];
	m[6] = pe3c.c_task ? use[2] : pe3c.c;
	m[8] = use[2];
	m[9] = pe3c.w2c;
	m[10] = pe3c.m;
	m[11] = 0x100;
	for (k = 0; k < 12; k++)	/* fill=mask: A's task word in these data words */
		if (pe3c.fill >> k & 1)
			m[k] = use[0];
	if (pe3c.raw_n) {		/* --pe-raw: the program as given */
		for (k = 0; k < pe3c.raw_n && k < 40; k++)
			m[k] = pe3c.raw_tok[k] ? use[pe3c.raw_tok[k] - 1] : pe3c.raw[k];
		n = k;
		goto out;
	}
	if (pe3c.douta) {	/* 1: in0 to pa0; 2: in1 to pa0; 3: in0 to pa0 and in1 to pa1 */
		m[n++] = PE_ALU(0xc, 1, 2 * 1, 0, 0x70);	/* and ds1[0x30], ds0[1], ds1[0]: 0 */
		m[n++] = PE_ALU(0xc, 1, 2 * 1, 0, 0x71);	/* and ds1[0x31], ds0[1], ds1[0]: 0 */
		if (pe3c.douta == 3) {
			m[n++] = PE_ALU(0xc, 0, 2 * 1, 5, 0x72);	/* or ds1[0x32], ds0[1], ds1[5]: 0x100 */
			m[n++] = PE_ALU(0xc, 0, 2 * 1, 5, 0x73);
			m[n++] = PE_MOVS(0x20, 0x18, 0, 3, 0, 0, PE_DOUTA);
			m[n++] = PE_MOVS(0x20, 0x19, 1, 2, 0, 0, PE_DOUTA);
		} else {
			m[n++] = PE_MOVS(0x20, 0x18, pe3c.douta == 2, 3, 0, 0, PE_DOUTA);
		}
	}
	k = n - 12;
	alen = pe3c.ain0 ? 5 : pe3c.probe_s1 >= 0 || pe3c.probe_s2 >= 0 ? 4 : 2;
	lb = k + 2 + alen + pe3c.tb;
	lc = lb + 2;
	m[n++] = pe3c.force == 'b' ? PE_ALWAYS(lb) : pe3c.force ? PE_NEVER(lb) :
		 PE_BRA(pe3c.cc[0], pe3c.inv[0], lb);
	m[n++] = pe3c.force == 'c' ? PE_ALWAYS(lc) : pe3c.force ? PE_NEVER(lc) :
		 PE_BRA(pe3c.cc[1], pe3c.inv[1], lc);
	if (pe3c.ain0) {	/* ain0: A as the stock's fall-through, word 1 (in<cin> & m) | c */
		m[n++] = PE_ALU(0xc, 0, 2 * 0, 3, 0x30);	/* or ds0[0x30], ds0[0], ds1[3]: word 0 | word 7 */
		m[n++] = PE_ALU(0xc, 1, 2 * (0x40 + pe3c.cin), 4, 0x31);	/* and ds0[0x31], in<cin>, ds1[4] */
		m[n++] = PE_ALU(0xc, 0, 2 * 0x31, 2, 0x31);	/* or ds0[0x31], ds0[0x31], ds1[2] */
		m[n++] = PE_DOUTU_W(0x18, 2);	/* ds0[0x30], ds0[0x31], word 3 */
	} else if (alen == 4) {	/* s1=/s2=: A's word 0 is that operand ORed with ds1[0] or ds0[1] */
		m[n++] = pe3c.probe_s1 >= 0 ? PE_ALU(0xc, 0, pe3c.probe_s1 & 0xff, 0, 0x30) :
			 PE_ALU(0xc, 0, 2 * 1, pe3c.probe_s2 & 0x7f, 0x30);
		m[n++] = PE_ALU(0xc, 0, 2 * 1, 2 * 0, 0x31);	/* or ds0[0x31], ds0[1], ds1[0] */
		m[n++] = PE_DOUTU_W(0x18, 2);
	} else {
		m[n++] = PE_DOUTU_W(0, 2);
	}
	m[n++] = PDS_HALT_WORD;
	m[n++] = PE_DOUTU_W(1, 3);
	m[n++] = PDS_HALT_WORD;
	if (pe3c.c2) {		/* C straight from the data: words 8, 9, 3 */
		m[n++] = PE_DOUTU_W(2, 2);
	} else {
		m[n++] = PE_ALU(0xc, 0, 2 * 4, 3, 0x30);	/* or ds0[0x30], ds0[4], ds1[3]: word 8 | word 7 */
		if (pe3c.sh) {	/* shl|shr ds0[0x31], in0, #n (PDS.md, opcode f); and ds0[0x31], ds0[0x31], ds1[4] */
			m[n++] = 0xf7000000u | (pe3c.sh < 0) << 27 | (0x80 + pe3c.cin) << 16 |
				 (uint32_t)(pe3c.sh < 0 ? -pe3c.sh : pe3c.sh) << 8 | 0x31;
			m[n++] = PE_ALU(0xc, 1, 2 * 0x31, 4, 0x31);
		} else {
			m[n++] = PE_ALU(0xc, 1, 2 * (0x40 + pe3c.cin), 4, 0x31);	/* and ds0[0x31], in<cin>, ds1[4] */
		}
		m[n++] = PE_ALU(0xc, 0, 2 * 0x31, 2, 0x31);	/* or ds0[0x31], ds0[0x31], ds1[2]: | word 6 */
		m[n++] = PE_DOUTU_W(0x18, 2);	/* ds0[0x30], ds0[0x31], word 3 */
	}
	m[n++] = PDS_HALT_WORD;
out:
	put(event_at_0 ? &evb : &pdsc, X.pds_event, m, n);
	printf("--pe3: pixel-event program at 0x%08x, tasks A B C at 0x%08x 0x%08x 0x%08x (words 0 %08x %08x %08x):",
	       X.pds_event, X.eot_use, X.eot_use + 0x100, X.eot_use + 0x200, use[0], use[1], use[2]);
	print_words(m, n);
}

static void eot_place(void)
{
	uint32_t ev[SGXTEX_EVENT_WORDS], slot = pe3 ? 0x300 : 0x80;

	if (eot_next + slot > usse.size)
		die("out of code space", ENOSPC);
	X.eot_use = usse.va + eot_next;
	pbe_va = pbeb.va + eot_next / 0x80 * 32;
	eot_next += slot;
	if (pe3) {
		pe3_program();
		return;
	}
	if (eot_dma)
		sgxtex_xctx_pixel_event_dma(ev, X.eot_use, emit, pbe_va);
	else
		sgxtex_xctx_pixel_event(ev, X.eot_use, emit);
	if (pe_in0) {
		/*
		 * 12 data words, code at +0x30, as --pe3's (sgx544-a31.md, "Sixth round"): word 0
		 * the task's, word 6 (ds1[2]) m, word 7 (ds1[3]) c, the rest 0.
		 */
		uint32_t m[17] = { sgxtex_doutu(X.eot_use, 4) };

		m[6] = pe_in0_m;
		m[7] = pe_in0_c;
		if (ev_temps_set)	/* -i: the task's temporaries */
			m[0] = (m[0] & 0x00ffffff) | ev_temps << 24;
		/* ALU: op c, s (1 and, 0 or), src1 S1 (16-bit units), src2 S2, dst U (PDS.md) */
		m[12] = PE_ALU(0xc, 0, 0, 0, 0x30);		/* or  ds0[0x30], ds0[0], ds1[0] (word 2) */
		m[13] = PE_ALU(0xc, 1, 2 * 0x40, 2, 0x31);	/* and ds0[0x31], in0, ds1[2] (word 6) */
		m[14] = PE_ALU(0xc, 0, 2 * 0x31, 3, 0x31);	/* or  ds0[0x31], ds0[0x31], ds1[3] (word 7) */
		m[15] = PE_DOUTU_W(0x18, 2);	/* ds0[0x30], ds0[0x31], word 3 */
		m[16] = 0xaf000000;	/* HALT */
		put(event_at_0 ? &evb : &pdsc, X.pds_event, m, 17);
		if (verbose) {
			printf("pixel-event program at 0x%08x:", X.pds_event);
			print_words(m, 17);
		}
		return;
	}
	if (event_simple) {
		/* DOUTU ds0[0..1] (ds1[0] word 2), HALT, after the 4 data rows the command names */
		memset(ev, 0, sizeof(ev));
		ev[0] = sgxtex_doutu(X.eot_use, 4);
		if (ev_temps_set)	/* -i: the task's temporaries */
			ev[0] = (ev[0] & 0x00ffffff) | ev_temps << 24;
		ev[1] = event_w1;
		ev[4 * SGXTEX_EVENT_ROWS] = sgxtex_doutu_movs(0);
		ev[4 * SGXTEX_EVENT_ROWS + 1] = 0xaf000000;
		if (cand & CAND_rows3_flag) {	/* -b rows3, to test: 12 data words (word 8, ds1[0], 0), code at +0x30 */
			uint32_t m[14] = { ev[0], ev[1] };

			m[12] = sgxtex_doutu_movs(0);
			m[13] = 0xaf000000;
			put(event_at_0 ? &evb : &pdsc, X.pds_event, m, 14);
			return;
		}
		put_pds(event_at_0 ? &evb : &pdsc, X.pds_event, ev, SGXTEX_EVENT_ROWS, 2);
		return;
	}
	if (temps_set || ev_temps_set) {
		uint32_t tf = ev_temps_set ? ev_temps : temps_field;

		/* ds0[0] and ds1[0]: the end-of-tile task's word 0 (sgxtex_xctx_pixel_event) */
		ev[0] = (ev[0] & 0x00ffffff) | tf << 24;
		ev[2] = (ev[2] & 0x00ffffff) | tf << 24;
	}
	put_pds(event_at_0 ? &evb : &pdsc, X.pds_event, ev, SGXTEX_EVENT_ROWS,
		SGXTEX_EVENT_WORDS - 4 * SGXTEX_EVENT_ROWS);
}

/*
 * The secondary program into client memory: with --probe-page-sa the probe layout (it
 * wins over -b sec, which base lines carry); else as sgxtex lays it out, or with -b sec
 * (to test) DOUTU word 0, word 1, 0, 0 and the code at +0x10; then -d's words.
 * It has 0x40 bytes before the pixel-event program.
 */
static void secondary(const uint32_t *sec)
{
	uint32_t m[16] = {}, n;

	if (probe_page_sa >= 0) {	/* --probe-page-sa: the page's address into saN */
		m[PROBE_PDS_ROW_WORDS * PROBE_PDS_DOUTA_ROW] = probe_page_addr();
		m[PROBE_PDS_ROW_WORDS * PROBE_PDS_DOUTA_ROW + 1] = (uint32_t)probe_page_sa << PROBE_DOUTA_CTL_REG_SHIFT;
		m[PROBE_PDS_ROW_WORDS * PROBE_PDS_DOUTU_ROW] = sec[PROBE_LOW_WORD];
		m[PROBE_PDS_ROW_WORDS * PROBE_PDS_DOUTU_ROW + 1] = sec_w1_set ? sec[PROBE_HIGH_WORD] :
								   PROBE_PDS_DOUTU_W1_RAW_PIXEL;
		m[PROBE_PDS_CODE_WORD] = PE_MOVS(PROBE_PDS_DOUTA_ROW, PROBE_PDS_SRC2_VAL_DOUTA, 0, 0,
						 PROBE_PDS_SEL2_VAL, PROBE_PDS_SEL3_VAL, PE_DOUTA);
		m[PROBE_PDS_CODE_WORD + 1] = PE_MOVS(PROBE_PDS_DOUTU_ROW, 0, 0, 0, PROBE_PDS_SEL2_VAL,
						     PROBE_PDS_SEL3_VAL, PE_DOUTU);
		m[PROBE_PDS_CODE_WORD + 2] = PDS_HALT_WORD;
		n = PROBE_PDS_WORDS;
	} else if (cand & CAND_sec_flag) {
		m[0] = sec[0];
		m[1] = sec[1];
		m[4] = sec[4];	/* DOUTU; HALT */
		m[5] = sec[5];
		n = 6;
	} else {
		n = sgxtex_pds_layout(m, sec, 1, 2) * 4 + 2;
	}
	for (int i = 0; i < n_sec_poke; i++) {
		m[sec_poke[i].i] = sec_poke[i].v;
		n = sec_poke[i].i + 1 > n ? sec_poke[i].i + 1 : n;
	}
	put(&pdsc, X.pds_secondary, m, n);
	if (cand || n_sec_poke || verbose || probe_page_sa >= 0) {
		printf("secondary PDS at 0x%08x:", X.pds_secondary);
		print_words(m, n);
	}
}

/*
 * The background pixel program into client memory: as sgxtex lays it out, or with
 * -b pri (to test) as 12 data words with the code at +0x30; then -f's words.
 */
static void primary(const struct sgxtex_blit *b, const struct sgxtex_surface *dst)
{
	uint32_t m[32] = {}, n;

	if (tex_mode) {		/* --tex: DOUTU, DOUTI, DOUTT, HALT */
		/* the stock's three DOUTs (sgx544-a31.md): row 0; row 1; src2 row 1 then src1 row 2 */
		static const uint32_t code[4] = { 0x07000185, 0x07040002, 0x07081004, 0xaf000000 };

		m[0] = b->pds[0];
		m[1] = 0xa;
		m[4] = 0x0000f800;
		m[6] = tex_src_va;
		m[7] = X.bg & 0xfff00000u;
		m[8] = 0x000e0e00;
		m[9] = 0xcc03f03f;
		uint32_t nc = TEX_CODE_WORDS_STOCK, o[32], *k = ta_opri ? o : m;

		for (uint32_t i = 0; i < TEX_CODE_WORDS_STOCK; i++)
			m[tex_dw + i] = code[i];
		n = tex_dw + TEX_CODE_WORDS_STOCK;
		/* the keys change the drawn object's own program with --ta opri=1, else this one */
		memcpy(o, m, sizeof(o));
		for (uint32_t i = 0; i < TEX_DATA_WORDS_MAX; i++)
			if (tex_w_set & 1u << i)
				k[i] = tex_w[i];
		for (uint32_t i = TEX_CODE_WORDS_STOCK; i < TEX_CODE_WORDS_MAX; i++)
			if (tex_c_set & 1u << i)
				nc = i + 1;
		for (uint32_t i = 0; i < nc; i++)
			if (tex_c_set & 1u << i)
				k[tex_dw + i] = tex_c[i];
		if (ta_opri) {
			put(&pdsp, X.pds_primary + OBJ_PRI_OFF_BYTES, o, tex_dw + nc);
			printf("the object's primary PDS at 0x%08x:", X.pds_primary + OBJ_PRI_OFF_BYTES);
			print_words(o, tex_dw + nc);
		} else {
			n = tex_dw + nc;
		}
	} else if (cand & CAND_pri_flag) {
		m[0] = b->pds[0];			/* DOUTU word 0 */
		m[1] = clear_w1_set ? clear_w1 : 0xa;	/* DOUTU word 1 */
		m[4] = cand_pri_w4;
		m[6] = dst->addr;			/* a buffer's address */
		m[7] = X.bg & 0xfff00000u;		/* the 3D request base (transfer word 6) */
		m[8] = 0x000e0e00;
		m[9] = 0xcc03f03f;
		m[12] = sgxtex_doutu_movs(0);		/* DOUTU; HALT */
		m[13] = 0xaf000000;
		n = 14;
	} else {
		n = sgxtex_pds_layout(m, b->pds, 3, 4) * 4 + 4;
	}
	for (int i = 0; i < n_pri_poke; i++) {
		m[pri_poke[i].i] = pri_poke[i].v;
		n = pri_poke[i].i + 1 > n ? pri_poke[i].i + 1 : n;
	}
	put(&pdsp, X.pds_primary, m, n);
	if (cand || n_pri_poke || verbose) {
		printf("primary PDS at 0x%08x:", X.pds_primary);
		print_words(m, n);
	}
}

static void programs(void)
{
	uint32_t sec[SGXTEX_SECONDARY_WORDS], nop;

	usse = bo(DRM_POWERVR_SGX_HEAP_USSE_PIXEL, 0x20000);
	if (bg_pad)
		bo(DRM_POWERVR_SGX_HEAP_GENERAL, bg_pad);
	if (host_pb)		/* before the background block: with -B, at its 1 MiB base */
		hpb = bo(DRM_POWERVR_SGX_HEAP_GENERAL, 0x3000);
	bgb = bo(DRM_POWERVR_SGX_HEAP_GENERAL, 0x4800);
	pdsc = bo(DRM_POWERVR_SGX_HEAP_PDS_PIXEL, 0x1800);
	pdsp = bo(DRM_POWERVR_SGX_HEAP_PDS_PIXEL, 0x400);
	if (copy_mode && probe_file) {	/* the copy round's program, submit()'s to fill */
		pdse = bo(DRM_POWERVR_SGX_HEAP_GENERAL, SGXTEX_BLIT_PDS_WORDS * 4);
		X.pds_primary_copy = pdse.va;
	}
	X.bg = bgb.va;
	X.pds_secondary = pdsc.va;
	X.pds_event = pdsc.va + 0x40;	/* past an 8-word core's secondary */
	if (event_at_0) {
		uint64_t next = heap_next[DRM_POWERVR_SGX_HEAP_PDS_PIXEL];

		heap_next[DRM_POWERVR_SGX_HEAP_PDS_PIXEL] = heap_base[DRM_POWERVR_SGX_HEAP_PDS_PIXEL];
		evb = bo(DRM_POWERVR_SGX_HEAP_PDS_PIXEL, 0x1000);
		heap_next[DRM_POWERVR_SGX_HEAP_PDS_PIXEL] = next;
		X.pds_event = evb.va;
	}
	X.pds_primary = pdsp.va;
	if (pds_alias) {
		alias(&pdsc, pdsc.va | 0x80000000u);
		alias(&pdsp, pdsp.va | 0x80000000u);
		if (event_at_0)
			alias(&evb, evb.va | 0x80000000u);
	}
	emit = usse.va + 0x80;
	nop = usse.va + 0xc0;
	X.copy_use = usse.va + 0x100;
	if (probe_file)	/* the probe's task at X.copy_use; else programs()'s copy shader there */
		put(&usse, X.copy_use, probe_prog, probe_prog_n);
	clear_use = usse.va + clear_off;
	put(&usse, emit, sgxtex_emit_shader, 6);
	if (eot_nop > 1)
		put(&usse, emit, (const uint32_t[6]){ 0, 0xfa440700, 0, 0xf8040140 }, 6);
	/* the SGX535's ptoff task, `ptoff [end]`, in the unused emit slot */
	if (pe_tile535 || core_cfg.sgx530)
		put(&usse, emit, (const uint32_t[2]){ 0, 0xf8348000 }, 2);
	put(&usse, nop, sgxtex_nop_shader, 4);
	if (core_cfg.usse2) {	/* the SGX545's emit shader is USSE1: its slot ends too */
		uint32_t w[4];
		uint32_t n = sgxtex_usse2_nop(w, !no_end_word);

		put(&usse, emit, w, n);
		put(&usse, nop, w, n);
	}
	if (sec_probe_file) {	/* --sec-probe: the secondary task is the file's */
		secb = bo(DRM_POWERVR_SGX_HEAP_USSE_PIXEL, SEC_PROBE_BUF_BYTES);
		nop = secb.va;
		put(&secb, nop, sec_probe_w, sec_probe_n);
		upload(&secb, nop, sec_probe_n * 4);
		printf("secondary task (--sec-probe) at 0x%08x, %u words\n", nop, sec_probe_n);
	}
	if (obj_words && obj_in_usse) {	/* below 0x200: uploaded with the static programs */
		obj_use = usse.va + obj_in_usse;
		put(&usse, obj_use, obj_shader, obj_words);
	} else if (obj_words) {
		objb = bo(DRM_POWERVR_SGX_HEAP_USSE_PIXEL, 0x200);
		obj_use = objb.va;
		put(&objb, obj_use, obj_shader, obj_words);
		upload(&objb, obj_use, obj_words * 4);
	}
	if (core_cfg.sgx530)
		put(&usse, X.copy_use, sgxtex_copy_shader_530, 2);
	else if (!core_cfg.usse2)
		put(&usse, X.copy_use, sgxtex_copy_shader, 4);
	if (core_cfg.usse2 && !clear_user) {
		/* USSE2: the clear of stores, once main() knows its destination (usse2_clear) */
	} else if (clear_words * 4 > 0x200 - clear_off) {
		clear_bo = bo(DRM_POWERVR_SGX_HEAP_USSE_PIXEL, clear_bo_off + clear_words * 4);
		clear_use = clear_bo.va + clear_bo_off;
		put(&clear_bo, clear_use, clear_shader, clear_words);
		upload(&clear_bo, clear_use, clear_words * 4);
	} else {
		put(&usse, clear_use, clear_shader, clear_words);
	}
	upload(&usse, usse.va, 0x200);
	eot_next = 0x200;
	sgxtex_xctx_secondary(sec, nop);
	if (sec_w1_set)
		sec[1] = sec_w1;	/* ds0[1], DOUTU word 1 */
	secondary(sec);
}

/*
 * One blit, or with clr the clear (the background pixel program runs the clear
 * shader): sgxtex's words into client memory, the rest as the transfer command.
 */
static int submit(const struct sgxtex_surface *src, const struct sgxtex_surface *dst, int filter, int clr)
{
	struct sgxtex_blit b;
	struct drm_powervr_sgx_cmd_transfer t = { .head.size = sizeof(t) };
	struct drm_powervr_sgx_ext_sgx530_transfer ht = {
		.base.name = DRM_POWERVR_SGX_EXT_SGX530_TRANSFER,
		.flags = DRM_POWERVR_SGX_EXT_SGX530_TRANSFER_HOST_TILED,
	};
	struct drm_powervr_sgx_ext_sgx544_transfer_regions rg = {
		.base.name = DRM_POWERVR_SGX_EXT_SGX544_TRANSFER_REGIONS,
	};
	struct drm_powervr_sgx_ext_sgx544_ta ta = {
		.base.name = DRM_POWERVR_SGX_EXT_SGX544_TA,
	};
	struct drm_powervr_sgx_sync_op op = {
		.handle = syncobj,
		.flags = DRM_POWERVR_SGX_SYNC_OP_FLAG_SIGNAL |
			 DRM_POWERVR_SGX_SYNC_OP_FLAG_HANDLE_TYPE_SYNCOBJ,
	};
	struct drm_powervr_sgx_job j = {
		.type = DRM_POWERVR_SGX_JOB_TYPE_TRANSFER, .context_handle = ctx,
		.flags = dst->layout == SGXTEX_LAYOUT_TWIDDLED ? DRM_POWERVR_SGX_SUBMIT_JOB_TRANSFER_DST_TWIDDLED : 0,
		.cmd = (uintptr_t)&t,
		.sync_ops = DRM_POWERVR_SGX_OBJ_ARRAY(1, &op),
	};
	struct drm_powervr_sgx_ioctl_submit_jobs_args a = { .jobs = DRM_POWERVR_SGX_OBJ_ARRAY(1, &j) };
	struct drm_syncobj_wait w = {
		.handles = (uintptr_t)&syncobj, .count_handles = 1, .timeout_nsec = INT64_MAX,
	};
	struct drm_syncobj_array r = { .handles = (uintptr_t)&syncobj, .count_handles = 1 };
	struct timespec now;
	int e;

	eot_place();
	sgxtex_blit_build(&b, &X, src, dst, filter);
	if (clr && !probe_file) {
		sgxtex_clear_pixel_program(b.pds, clear_use);
		b.pds[0] |= clear_w0_or;
		b.pds[1] = clear_w1;	/* ds0[1], DOUTU word 1 */
		b.pds[2] = clear_w2;	/* ds1[0], DOUTU word 2 */
		if (temps_set)
			b.pds[0] = (b.pds[0] & 0x00ffffff) | temps_field << 24;
		if (core_cfg.usse2 && tex_mode)	/* the window: the --tex task's temporaries and pa0-pa1 */
			b.bg[BG_PCTL_WORD] = pctl_window_sized(b.bg[BG_PCTL_WORD],
							       tex_rb ? TEX_RB_TASK_TEMPS :
							       probe_set ? TEX_STORE_TASK_TEMPS : TEX_TASK_TEMPS);
	} else if (clr) {	/* --probe: the clear round's task is the probe's too (as the render's),
				 * the clear shader at clear_use's 0x80 slot, the probe's words at X.copy_use */
		sgxtex_clear_pixel_program_temps(b.pds, clear_use, PROBE_TASK_TEMPS);
		b.pds[0] |= clear_w0_or;
		b.pds[1] = clear_w1;
		b.pds[2] = clear_w2;
		if (core_cfg.usse2)	/* the window that holds the temporaries and pa0-pa1 */
			b.bg[BG_PCTL_WORD] = pctl_window_sized(b.bg[BG_PCTL_WORD], PROBE_TASK_TEMPS);
	}
	if (!clr && probe_doutu_units_set)	/* --probe-doutu-units: the copy round's b24-31 */
		b.pds[0] = (b.pds[0] & ~DOUTU_W0_UNITS_MASK) | FIELD_PREP(DOUTU_W0_UNITS_MASK, probe_doutu_units);
	if (tex_douti_set && !clr)
		b.pds[3] = tex_douti;
	primary(&b, dst);
	if (!clr)	/* the copy round's program, as this submit leaves it, for --probe's check */
		memcpy(pdse.cpu, b.pds, sizeof(b.pds));
	for (int i = 0; i < n_bg_poke; i++)
		b.bg[bg_poke[i].i] = bg_poke[i].v;
	if (probe_page_sa >= 0) {	/* --probe-page-sa: the pixel task sees the secondary's sa */
		static int said;

		b.bg[BG_PCTL_WORD] |= BG_PCTL_SECONDARY_FLAG;
		b.bg[BG_SECONDARY_WORD] = (b.bg[BG_SECONDARY_WORD] & ~PDS_STATE_DATA_MASK) |
					  FIELD_PREP(PDS_STATE_DATA_MASK, PROBE_PDS_CODE_WORD / PDS_STATE_DATA_UNIT_WORDS);
		if (!said++)
			printf("probe page: pixel control word (background word 1) 0x%08x\n", b.bg[BG_PCTL_WORD]);
	}
	if (obj_words) {
		uint32_t op[SGXTEX_BLIT_PDS_WORDS];

		sgxtex_clear_pixel_program(op, obj_use);
		if (obj_dummy_tex && !clr) {
			memcpy(op, b.pds, sizeof(op));
			op[0] = sgxtex_doutu(obj_use, 0) | 1u << 20;
		}
		if (obj_iter_set) {	/* DOUTU; DOUTI ds1[1] (with ds0[2], ds0[3] zero); HALT */
			op[0] |= obj_w0_or;
			op[3] = obj_iter;
			op[12 + !obj_iter_first] = 0x070418a2;
			op[12 + obj_iter_first] = sgxtex_doutu_movs(0);
			op[14] = 0xaf000000;
		}
		put_pds(&pdsp, X.pds_primary + 0x200, op, 3, 4);
	}
	if (host_pb)		/* -J offsets from 0x3000: the background block, right after the PB */
		for (int i = 0; i < hpb_npoke; i++)
			if (hpb_poke[i][0] >= 0x3000 && hpb_poke[i][0] < 0x3000 + 4 * SGXTEX_BLIT_BG_WORDS)
				b.bg[(hpb_poke[i][0] - 0x3000) / 4] = hpb_poke[i][1];
	put(&bgb, X.bg, b.bg, SGXTEX_BLIT_BG_WORDS);
	if (ta_mode)	/* --ta draw: the state block carries the block's PDS words */
		ta_draw_stask(b.bg);
	if (ta_mode && ta_arr && ta_st_form) {
		/*
		 * --ta st=1|2: one stream per inside tile, from block + 0x3800, one 64-byte slot each
		 * (the stride ta_build()'s array uses, as a working render's are): the working streams'
		 * first word 0x80000002, then with st=2 the working clear's object entry (0x4488ffff,
		 * then 0x04000000 | its word 9's dword offset from the request base) and the object
		 * itself at +0x4800 as --rgn obj=1, then 0xc0000000. Every tile names its own stream
		 * (sgx530-host-tiling.md: one stream per tile), so the walk does not read one tile's
		 * stream for the next.
		 */
		/* the PDS words, the TSP words per vertex (ta_otsp), then the ISP words, the format
		 * and sets' words and the vertices, as the working clear's object */
		static const uint32_t isp[] = { 0x01d00200, 0x0000f000, 0x4a304a30 };
		static const uint32_t vtx[] = { 0x40004000, 0x3f800000, 0x48004000, 0x3f800000,
						0x40004800, 0x3f800000 };
		uint32_t o[3 + OBJ_TSP_WORDS_MAX * OBJ_VERTICES + 5 + 6] = { b.bg[0], b.bg[1], b.bg[2] };
		uint32_t isp_at = 3 + ta_otsp * OBJ_VERTICES, ow = 0;
		uint32_t base = X.bg & 0xfff00000u, off = (ta_blk.va + 0x4800 + isp_at * 4 - base) / 4;
		uint32_t st[4] = { 0x80000002, 0xc0000000 }, n = 2, nt = ta_nx * ta_ny, t;

		for (uint32_t v = 0; v < OBJ_VERTICES; v++)
			for (uint32_t k = 0; k < ta_otsp; k++)
				o[3 + v * ta_otsp + k] = ta_ov_set & 1u << k ? ta_ov[k][v] :
							 k == 0 ? OBJ_TSP_RHW_RAW_ONE :
							 k == 1 ? OBJ_TSP_COLOUR_RAW_DEFAULT : 0;
		ow = isp_at;
		memcpy(o + ow, isp, sizeof(isp));
		ow += (sizeof(isp) / sizeof(isp[0]));
		o[ow++] = ta_ofmt_set ? ta_ofmt : OBJ_FMT_RHW_FLAG | FIELD_PREP(OBJ_FMT_WORDS_MASK, ta_otsp);
		o[ow++] = ta_osets;
		memcpy(o + ow, vtx, sizeof(vtx));
		ow += (sizeof(vtx) / sizeof(vtx[0]));

		/*
		 * The object's PDS words are the block's: it runs the background's pixel program,
		 * so its word 1 carries the window submit() sized for that program's temporaries
		 * (pctl_window_sized()). The object's task takes its window from this word, not
		 * the block's (C 2026-12-14). ow1=: the object's word apart from the block's.
		 */
		if (ta_ow1_set)
			o[OBJ_PCTL_WORD] = ta_ow1;
		if (ta_opri)
			o[OBJ_PDS_PRI_WORD] += OBJ_PRI_OFF_BYTES / PDS_STATE_ADDR_UNIT_BYTES;
		if (ta_st_form == 2) {
			printf("--ta st=2: the object's PDS words %08x %08x %08x\n", o[0], o[OBJ_PCTL_WORD], o[2]);
			put(&ta_blk, ta_blk.va + 0x4800, o, ow);
			printf("--ta st=2: the object:");
			print_words(o, ow);
			st[1] = 0x4488ffff, st[2] = 0x04000000 | off, st[3] = 0xc0000000, n = 4;
		}
		for (t = 0; t < nt && t < 64; t++)
			put(&ta_blk, ta_blk.va + 0x3800 + t * 64, st, n);
		printf("--ta st=%u: %u streams from 0x%08x, 64 bytes apart:", ta_st_form, nt,
		       ta_blk.va + 0x3800);
		print_words(st, n);
	}
	if (rgn_mode && rgn_obj) {
		/*
		 * --rgn obj=1: the stock clear render's object (O, sgx544-a31.md): the background
		 * block's PDS words, 1.0 and the colour per vertex, 01d00200 0000f000 4a304a30,
		 * format 0x42, 0x40000000, then one triangle (0,0) (128,0) (0,128) at z 1.0, in the
		 * page after the headers; the stream at +0x800 points at its word 9.
		 */
		uint32_t o[20] = { b.bg[0], b.bg[1], b.bg[2], 0x3f800000, 0xff4080bf, 0x3f800000,
				   0xff4080bf, 0x3f800000, 0xff4080bf, 0x01d00200, 0x0000f000,
				   0x4a304a30, 0x00000042, 0x40000000, 0x40004000, 0x3f800000,
				   0x48004000, 0x3f800000, 0x40004800, 0x3f800000 };
		uint32_t base = X.bg & 0xfff00000u, off = (rgnb.va + 0x1000 + 9 * 4 - base) / 4;
		uint32_t st[4] = { 0x80000002, 0x4488ffff, 0x04000000 | off, 0xc0000000 };

		put(&rgnb, rgnb.va + 0x1000, o, 20);
		put(&rgnb, rgnb.va + 0x800, st, 4);
		printf("--rgn obj: object at 0x%08x, stream %08x %08x %08x %08x\n",
		       rgnb.va + 0x1000, st[0], st[1], st[2], st[3]);
	}
	if (host_pb) {
		/* at 3D_REQ_BASE, as the stock frame's PB: object page 0, control streams page 1,
		 * region array 0x2000 and region headers 0x2640 */
		static uint32_t w[0x3000 / 4];
		uint32_t base = X.bg & 0xfff00000u, *o = w + 3 + 3 * hpb_tsp;
		static const uint32_t isp[] = {
			0x01d00200, 0x000000f0, 0x46124612, 0x00000040, 0x40000000,
			0x41004000, 0x3f000000, 0x40004100, 0x3f000000, 0x40004000, 0x3f000000,
		};

		memset(w, 0, sizeof(w));
		w[0] = b.bg[0];			/* PDS: the clear's secondary, control, primary */
		w[1] = b.bg[1];
		w[2] = b.bg[2] + (obj_words ? 0x200 >> 4 : 0);	/* -o: the object's own program */
		for (uint32_t i = 0; i < 3; i++) {	/* per vertex: 1.0, the colour, then zeros */
			w[3 + i * hpb_tsp] = 0x3f800000;
			if (hpb_tsp > 1)
				w[4 + i * hpb_tsp] = 0xff00ff00;
		}
		memcpy(o, isp, sizeof(isp));
		o[3] |= hpb_tsp;		/* the vertex format: TSP words per vertex */
		w[0x1000 / 4] = 0x44a8ffff;		/* tile 0's stream: one object, at its ISP word A */
		w[0x1000 / 4 + 1] = o - w;
		w[0x1000 / 4 + 2] = 0xc0000000;
		w[0x2000 / 4] = 0x90000000 | hpb_ra_low;	/* region array: tile 0, the last */
		w[0x2640 / 4] = 0x90000000;		/* region header: tile (0,0), the last */
		w[0x2640 / 4 + 1] = 0x1000;		/* its stream */
		if (hpb_all_tiles) {	/* the stock frame's layout: headers row by row at 8-pixel positions */
			uint32_t tw = 1u << core_cfg.tile_w_log2, nx = 64 / tw, ny = 64 / 16;

			for (uint32_t t = 0; t < nx * ny; t++) {
				uint32_t *st = w + (0x1000 + 0x40 * t) / 4, *h = w + 0x2640 / 4 + 3 * t;

				st[0] = 0x44a8ffff;
				st[1] = o - w;
				st[2] = 0xc0000000;
				h[0] = (t % nx) * tw / 8 << 16 | (t / nx) * 16 / 8;
				h[1] = 0x1000 + 0x40 * t;
				h[2] = 0;
			}
			w[0x2640 / 4 + 3 * (nx * ny - 1)] |= 0x90000000;
		}
		for (int i = 0; i < hpb_npoke; i++)
			if (hpb_poke[i][0] < sizeof(w))
				w[hpb_poke[i][0] / 4] = hpb_poke[i][1];
		put(&hpb, hpb.va, w, 0x3000 / 4);
		printf("host PB at 0x%08x (3D base 0x%08x): region array +0x2000, region header +0x2640; PDS %08x %08x %08x\n",
		       hpb.va, base, b.bg[0], b.bg[1], b.bg[2]);
		if (obj_words)
			printf("object's own pixel program: PDS word 2 %08x, shader at 0x%08x\n", w[2], obj_use);
	}
	if (verbose)
		printf("background block at 0x%08x\n", X.bg);
	if (cand || n_bg_poke) {
		printf("background block:");
		print_words(b.bg, SGXTEX_BLIT_BG_WORDS);
	}
	if (pbe_set[0] | pbe_set[1] | pbe_set[2] | pbe_set[3] | pbe_set[4]) {
		struct sgxpbe p;
		int tw = dst->layout == SGXTEX_LAYOUT_TWIDDLED;

		sgxpbe_words(&p, dst->w, dst->h, tw ? dst->w : dst->pitch, dst->addr, dst->pbefmt, tw, 0);
		for (int i = 0; i < 4; i++)
			if (pbe_set[i])
				p.w[i] = pbe_val[i];
		if (pbe_set[4])
			p.side = pbe_val[4];
		if (verbose)
			printf("PBE %08x %08x %08x %08x side %08x\n", p.w[0], p.w[1], p.w[2], p.w[3], p.side);
		sgxpbe_eot_program(b.eot, &p);
		for (int i = 0; i < eot_nxor; i++)
			b.eot[eot_xor[i][0]] ^= eot_xor[i][1];
		if (eot_npre) {
			memcpy(eot_words, eot_pre, eot_npre * 4);
			memcpy(eot_words + eot_npre, b.eot, SGXPBE_EOT_WORDS * 4);
			eot_n = eot_npre + SGXPBE_EOT_WORDS;
		}
	}
	if (pbe_ptr) {
		struct sgxpbe p;
		int tw = dst->layout == SGXTEX_LAYOUT_TWIDDLED;
		uint32_t blk[8] = {}, v = pbeblk.va;

		sgxpbe_words(&p, dst->w, dst->h, tw ? dst->w : dst->pitch, dst->addr, dst->pbefmt, tw, 0);
		memcpy(blk, p.w, sizeof(p.w));
		blk[4] = p.side;
		put(&pbeblk, pbeblk.va, blk, 8);
		/* phas, limm o0, #block (bank 1 in word 1 b0-1), then the rest of the program */
		eot_n = SGXPBE_EOT_WORDS + 2;
		memcpy(eot_words, b.eot, 2 * 4);
		eot_words[2] = v & 0x1fffff;
		eot_words[3] = 0xfca00000 | (v >> 21 & 0x1f) << 4 | (v >> 26) << 12 | 1;
		memcpy(eot_words + 4, b.eot + 2, (SGXPBE_EOT_WORDS - 2) * 4);
	}
	if (eot_dma) {
		uint32_t w[SGXPBE_DMA_WORDS];

		sgxpbe_dma_words(w, &b.pbe);
		put(&pbeb, pbe_va, w, SGXPBE_DMA_WORDS);
		sgxpbe_eot_program_dma(b.eot, &b.pbe);
		for (int i = 0; i < eot_nxor; i++)
			b.eot[eot_xor[i][0]] ^= eot_xor[i][1];
	}
	if (eot_nop) {
		memset(b.eot, 0, sizeof(b.eot));
		if (core_cfg.usse2)
			sgxtex_usse2_nop(b.eot, !no_end_word);
		else
			memcpy(b.eot, sgxtex_nop_shader, sizeof(sgxtex_nop_shader));
	}
	if (eot_emit)
		eot_emit_words(dst);
	if (pe3) {
		for (int k = 0; k < 3; k++) {
			uint32_t w[128], n = pe3_task(w, k, dst);

			if (n > 64)	/* each task has 0x100 bytes */
				die("--pe3: a task is longer than 0x100 bytes (fewer of dump, douta, seq)", EINVAL);

			put(&usse, X.eot_use + 0x100 * k, w, n);
			upload(&usse, X.eot_use + 0x100 * k, n * 4);
			if (verbose) {
				printf("--pe3 task %c:", 'A' + k);
				print_words(w, n);
			}
		}
	} else if (eot_n) {
		put(&usse, X.eot_use, eot_words, eot_n);
		upload(&usse, X.eot_use, eot_n * 4);
	} else {
		put(&usse, X.eot_use, b.eot, SGXPBE_EOT_WORDS);
		upload(&usse, X.eot_use, SGXPBE_EOT_WORDS * 4);
	}
	__sync_synchronize();

	/* The transfer command (uAPI revision 3): what the kernel turns into the firmware's */
	t.bg_block_addr = X.bg;
	t.pixel_event_pds_addr = b.cmd[9];
	t.pixel_event_pds_rows = b.cmd[10];
	t.first_tile_x = FIELD_GET(XFER_TILE_X_MASK, b.cmd[12]);
	t.first_tile_y = FIELD_GET(XFER_TILE_Y_MASK, b.cmd[12]);
	t.last_tile_x = FIELD_GET(XFER_TILE_X_MASK, b.cmd[13]);
	t.last_tile_y = FIELD_GET(XFER_TILE_Y_MASK, b.cmd[13]);
	if ((cand & CAND_rows3_flag) || pe_in0 || pe3)	/* -b rows3, -7 or --pe3, to test */
		t.pixel_event_pds_rows = 3;
	if (cand & CAND_tile32_flag) {	/* -b tile32, to test: 32x32 tiles */
		t.last_tile_x = (dst->w + 31) / 32 - 1;
		t.last_tile_y = (dst->h + 31) / 32 - 1;
	}
	if (tile_range[0] >= 0) {
		t.first_tile_x = tile_range[0];
		t.first_tile_y = tile_range[1];
		t.last_tile_x = tile_range[2];
		t.last_tile_y = tile_range[3];
	}
	t.bg_depth_f32 = b.cmd[2];
	if (ta_3d) {		/* --ta r3d: the render over the client's region array */
		rg.region_headers_addr = ta_blk.va;
		t.head.extensions = (uintptr_t)&rg;
		if (!ta_notA && ta_vdm_va) {	/* the kernel runs the TA pass: its VDM stream
						 * and the target's size (the screen register
						 * 0x0248) ride the chain after the region array */
			ta.vdm_addr = ta_vdm_va;
			ta.width = dst->w;
			ta.height = dst->h;
			rg.base.next = (uintptr_t)&ta;
		}
	} else if (host_pb) {	/* render type 0 over the host PB's region headers */
		ht.region_headers_addr = hpb.va + 0x2640;
		t.head.extensions = (uintptr_t)&ht;
	}

	if (ta_3d && ta_rj_set) {	/* rj=: the same render as a render job */
		struct drm_powervr_sgx_cmd_render rc = {
			.head.size = sizeof(rc),
			.pixel_event_pds_addr = t.pixel_event_pds_addr,
			.pixel_event_pds_rows = t.pixel_event_pds_rows,
			.bg_pds_secondary_addr = X.pds_secondary, .bg_pds_secondary_rows = RJ_PDS_ROWS,
			.bg_pds_primary_addr = X.pds_primary, .bg_pds_primary_rows = RJ_PDS_ROWS,
			.bg_depth_f32 = t.bg_depth_f32,
		};
		struct drm_powervr_sgx_ext_sgx544_render re = {
			.base.name = DRM_POWERVR_SGX_EXT_SGX544_RENDER,
			.bg_block_addr = t.bg_block_addr,
			.region_headers_addr = ta_blk.va,
			.region_headers_core_stride = ta_rj_core_stride,
		};
		struct drm_powervr_sgx_cmd_ta_kick k[RJ_KICKS_MAX];

		/* rcs=: every other core's array a copy of core 0's, as written above */
		for (uint32_t c = 1; ta_rj_core_stride && c < RJ_CORES; c++)
			memcpy(ta_blk.cpu + c * ta_rj_core_stride, ta_blk.cpu, RJ_REGION_BYTES);
		if (ta_rj_core_stride)
			printf("--ta rj: per-core region arrays, 0x%x apart\n", ta_rj_core_stride);

		rc.head.extensions = (uintptr_t)&re;
		for (uint32_t i = 0; i < ta_rj; i++)
			k[i] = (struct drm_powervr_sgx_cmd_ta_kick){
				.head.size = sizeof(k[i]),
				.vdm_base = ta_vdm_va + (i == ta_rj - 1 ? ta_rj_close : 0),
			};
		j.type = DRM_POWERVR_SGX_JOB_TYPE_RENDER;
		j.flags = 0;
		j.cmd = (uintptr_t)&rc;
		j.ta_kicks = (struct drm_powervr_sgx_obj_array)DRM_POWERVR_SGX_OBJ_ARRAY(ta_rj, k);
		j.rt_dataset_handle = rtds;
		printf("--ta rj: a render job of %u kick%s (the closing from +0x%x)\n", ta_rj,
		       ta_rj == 1 ? "" : "s", ta_rj_close);
		xioctl(DRM_IOCTL_SYNCOBJ_RESET, &r);
		if ((e = xioctl(DRM_IOCTL_POWERVR_SGX_SUBMIT_JOBS, &a)))
			die("SUBMIT_JOBS (render job)", e);
		clock_gettime(CLOCK_MONOTONIC, &now);
		w.timeout_nsec = now.tv_sec * NSEC_PER_SEC + now.tv_nsec + SYNC_WAIT_NS;
		return xioctl(DRM_IOCTL_SYNCOBJ_WAIT, &w);
	}
	xioctl(DRM_IOCTL_SYNCOBJ_RESET, &r);
	if ((e = xioctl(DRM_IOCTL_POWERVR_SGX_SUBMIT_JOBS, &a)))
		die("SUBMIT_JOBS", e);
	clock_gettime(CLOCK_MONOTONIC, &now);
	w.timeout_nsec = now.tv_sec * NSEC_PER_SEC + now.tv_nsec + SYNC_WAIT_NS;
	return xioctl(DRM_IOCTL_SYNCOBJ_WAIT, &w);
}

static int blit(const struct sgxtex_surface *src, const struct sgxtex_surface *dst, int filter)
{
	return submit(src, dst, filter, 0);
}

/* -Y (bring-up): the clear as one job per tile, each waited for */
static int per_tile_jobs;

static int clear(const struct sgxtex_surface *dst)
{
	int e = 0;

	if (!per_tile_jobs)
		return submit(dst, dst, SGXTEX_FILTER_NEAREST, 1);
	for (int y = 0; y < (int)(dst->h + 15) / 16; y++)
		for (int x = 0; x < (int)(dst->w + 15) / 16; x++) {
			tile_range[0] = tile_range[2] = x;
			tile_range[1] = tile_range[3] = y;
			e |= submit(dst, dst, SGXTEX_FILTER_NEAREST, 1);
		}
	tile_range[0] = -1;
	return e;
}

/* --probe-times, else the first /sys/kernel/debug/dri/<n>/pvrsgx_job_times that opens */
static FILE *probe_times_open(void)
{
	static char path[PROBE_LINE_BYTES];
	DIR *dir;
	struct dirent *d;
	FILE *f = NULL;

	if (probe_times_file)
		return fopen(probe_times_file, "r");
	if (!(dir = opendir(PROBE_TIMES_DIR)))
		return NULL;
	while (!f && (d = readdir(dir))) {
		if (d->d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "%s/%s/%s", PROBE_TIMES_DIR, d->d_name, PROBE_TIMES_NAME);
		f = fopen(path, "r");
	}
	closedir(dir);
	if (f)
		probe_times_file = path;
	return f;
}

struct probe_job_time {
	unsigned long long id;
	char kind[PROBE_TIMES_KIND_BYTES];
	uint32_t ticks[PROBE_TIMER_BANKS];
};

/*
 * The module's job lines with an id above after_id, up to max of them; returns how many,
 * or -1 when the file cannot be read. *last_id is the highest id listed.
 */
static int probe_times_read(unsigned long long after_id, struct probe_job_time *out, unsigned max,
			    unsigned long long *last_id)
{
	char line[PROBE_LINE_BYTES];
	FILE *f = probe_times_open();
	int n = 0;

	*last_id = after_id;
	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f)) {
		struct probe_job_time t;
		unsigned cores, s[PROBE_TIMER_BANKS], en[PROBE_TIMER_BANKS];
		unsigned long long sn, enn, dn;

		if (line[0] == '#')
			continue;
		if (sscanf(line, "%llu %15s %u %x %x %u %x %x %u %x %x %u %llu %llu %llu", &t.id, t.kind, &cores,
			   &s[0], &en[0], &t.ticks[0], &s[1], &en[1], &t.ticks[1], &s[2], &en[2], &t.ticks[2],
			   &sn, &enn, &dn) != PROBE_TIMES_FIELDS)
			continue;
		if (t.id > *last_id)
			*last_id = t.id;
		if (t.id > after_id && (unsigned)n < max)
			out[n++] = t;
	}
	fclose(f);
	return n;
}

static int probe_u64_cmp(const void *a, const void *b)
{
	const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;

	return x < y ? -1 : x > y;
}

/* min, median and max of n values (sorted in place) */
static void probe_stats(uint64_t *v, unsigned n, uint64_t *min, uint64_t *med, uint64_t *max)
{
	qsort(v, n, sizeof(*v), probe_u64_cmp);
	*min = v[0];
	*med = v[n / 2];
	*max = v[n - 1];
}

/*
 * The module's job_timing parameter (a31-gputime's module): set to on, returning what it
 * was (0 or 1), or -1 when the module has none or it cannot be written.
 */
static int probe_job_timing(int on)
{
	FILE *f = fopen(PROBE_JOB_TIMING_PARAM, "r+");
	int c, was;

	if (!f)
		return -1;
	c = fgetc(f);
	was = c == '1' || c == 'Y' || c == 'y';
	rewind(f);
	if (fputs(on ? "1" : "0", f) < 0) {
		fclose(f);
		return -1;
	}
	return fclose(f) ? -1 : was;
}

/* GPU timer ticks to microseconds, rounded to the nearest */
static uint64_t probe_ticks_us(uint64_t ticks)
{
	return (ticks * USEC_PER_SEC + GPU_TIMER_HZ / 2) / GPU_TIMER_HZ;
}

/*
 * --probe-reps: the render probe_reps times, each submit-and-wait timed on the CPU; then the
 * GPU timer deltas of the jobs they made, from the module's ring (job_timing=1), per kind
 * of job (a render with --ta is a TA job and a 3D job, a --copy one transfer job).
 */
static int probe_timed(const struct sgxtex_surface *dst)
{
	static const char *const bank_names[PROBE_TIMER_BANKS] = { "bank0", "core0", "core1" };
	/* the ring holds what jobs the reps made, a render's TA and 3D jobs too */
	uint64_t wall[PROBE_REPS_MAX], v[PROBE_REPS_MAX], lo, med, hi;
	struct probe_job_time jt[PROBE_JOBS_MAX];
	unsigned long long first_id, last_id;
	int e = 0, n, timing_was = probe_job_timing(1);

	probe_times_read(0, NULL, 0, &first_id);
	for (unsigned i = 0; i < probe_reps; i++) {
		struct timespec t0, t1;

		clock_gettime(CLOCK_MONOTONIC, &t0);
		e |= clear(dst);
		clock_gettime(CLOCK_MONOTONIC, &t1);
		wall[i] = (uint64_t)((t1.tv_sec - t0.tv_sec) * NSEC_PER_SEC + (t1.tv_nsec - t0.tv_nsec));
	}
	if (timing_was == 0)
		probe_job_timing(0);
	for (unsigned i = 0; i < probe_reps; i++)
		v[i] = (wall[i] + NSEC_PER_USEC / 2) / NSEC_PER_USEC;
	probe_stats(v, probe_reps, &lo, &med, &hi);
	printf("probe time: min %llu us, median %llu us, max %llu us over %u (wall, submit to wait)\n",
	       (unsigned long long)lo, (unsigned long long)med, (unsigned long long)hi, probe_reps);
	n = probe_times_read(first_id, jt, sizeof(jt) / sizeof(jt[0]), &last_id);
	if (n < 0) {
		printf("probe gpu: no job times (%s: load the module with job_timing=1, mount debugfs)\n",
		       probe_times_file ? probe_times_file : PROBE_TIMES_DIR "/*/" PROBE_TIMES_NAME);
		return e;
	}
	if (!n) {
		printf("probe gpu: %s lists no job after id %llu (job_timing=0?)\n", probe_times_file, first_id);
		return e;
	}
	/* one line per kind of job and timer bank: the kinds in the order the first rep made them */
	for (int k = 0; k < n; k++) {
		int seen = 0;
		unsigned m = 0;

		for (int j = 0; j < k && !seen; j++)
			seen = !strcmp(jt[j].kind, jt[k].kind);
		if (seen)
			continue;
		for (unsigned b = 0; b < PROBE_TIMER_BANKS; b++) {
			m = 0;
			for (int j = k; j < n; j++)
				if (!strcmp(jt[j].kind, jt[k].kind) && m < PROBE_REPS_MAX)
					v[m++] = jt[j].ticks[b];
			probe_stats(v, m, &lo, &med, &hi);
			printf("probe gpu %s %s: min %llu, median %llu, max %llu ticks (%llu, %llu, %llu us) over %u jobs\n",
			       jt[k].kind, bank_names[b], (unsigned long long)lo, (unsigned long long)med,
			       (unsigned long long)hi, (unsigned long long)probe_ticks_us(lo),
			       (unsigned long long)probe_ticks_us(med), (unsigned long long)probe_ticks_us(hi), m);
		}
	}
	return e;
}

static uint32_t pattern(uint32_t x, uint32_t y)
{
	return 0xff000000 | (x * 4) << 16 | (y * 4) << 8 | ((x ^ y) * 4 & 0xff);
}

/* Bytes of a strided/linear BGRA8888 surface that differ from want(). */
static int check(const char *name, int e, const struct buf *b, uint32_t w, uint32_t h, uint32_t pitch,
		 uint32_t (*want)(uint32_t, uint32_t))
{
	const uint32_t *p = (const uint32_t *)b->cpu;
	int bad = 0;

	for (uint32_t y = 0; y < h; y++)
		for (uint32_t x = 0; x < w; x++)
			if (p[y * pitch + x] != want(x, y)) {
				if (verbose && bad < 4)
					printf("  %s (%u,%u) %08x want %08x\n", name, x, y, p[y * pitch + x],
					       want(x, y));
				bad++;
			}
	printf("%-5s %s, %u/%u pixels right\n", name, e ? "TIMED OUT" : "done", w * h - bad, w * h);
	if (dump_nonzero) {
		uint32_t n = 0, x0 = ~0u, y0 = ~0u, x1 = 0, y1 = 0;

		for (uint32_t i = 0; i < h * pitch; i++) {
			if (p[i] == dst_fill)
				continue;
			if (n++ < 4096)	/* a whole 64x64 target */
				printf("  nz %5u (%u,%u) %08x\n", i, i % pitch, i / pitch, p[i]);
			x0 = i % pitch < x0 ? i % pitch : x0;
			x1 = i % pitch > x1 ? i % pitch : x1;
			y0 = i / pitch < y0 ? i / pitch : y0;
			y1 = i / pitch > y1 ? i / pitch : y1;
		}
		printf("  %u words not %08x, box (%u,%u)-(%u,%u), last word %08x\n", n, dst_fill, x0, y0, x1, y1,
		       p[h * pitch - 1]);
	}
	return e || bad;
}

/* LINEAR at half size: (((a+b+1)>>1) + ((c+d+1)>>1) + 1) >> 1 per channel (TEX.md 10). */
static uint32_t box(uint32_t x, uint32_t y)
{
	uint32_t a = pattern(2 * x, 2 * y), b = pattern(2 * x + 1, 2 * y);
	uint32_t c = pattern(2 * x, 2 * y + 1), d = pattern(2 * x + 1, 2 * y + 1), v = 0;

	for (int s = 0; s < 32; s += 8) {
		uint32_t ab = (((a >> s) & 0xff) + ((b >> s) & 0xff) + 1) >> 1;
		uint32_t cd = (((c >> s) & 0xff) + ((d >> s) & 0xff) + 1) >> 1;

		v |= ((ab + cd + 1) >> 1) << s;
	}
	return v;
}

static uint32_t clear_colour(uint32_t x, uint32_t y)
{
	(void)x, (void)y;
	return CLEAR_COLOUR;
}

/*
 * USSE2 (SGX544): the clear as stores of CLEAR_COLOUR into the clear_w x clear_w
 * block at dst (pitch 64), in a code object of its own; -t is its temporaries.
 */
static void usse2_clear(uint32_t dst)
{
	uint32_t pre = 0;

	if (probe_set) {	/* -s: one store first, apart from the loop */
		sgxtex_usse2_probe_store(clear_shader, probe_addr, PROBE_WORD);
		pre = SGXTEX_USSE2_PROBE_WORDS;
	}
	if (tex_mode && (copy_mode || ta_3d) && probe_file) {
		/*
		 * --copy --probe: on the SGX544 the copy is this clear's round (the --tex task,
		 * then the end-of-tile copy tasks), so the probe replaces this task: the same
		 * fa440700 ... or o0, pa0, #0 frame with the probe's words between. --ta r3d=1
		 * --tex --probe: the render's background and its drawn object (st=2) run this
		 * task too, so the probe is the drawn object's pixel task.
		 */
		uint32_t tail = PROBE_TAIL_WORDS, cut = probe_prog_n - tail;

		memcpy(clear_shader + pre, probe_prog, cut * 4);
		pre += cut;
		if (probe_set) {
			/*
			 * The result through memory, as -s's store (o0 never reaches the pixels
			 * here: the end-of-tile tasks copy): limm r0, probe page + 8;
			 * st.a.d r0, #0, r1; wdf. The probe leaves its result in r1.
			 */
			sgxtex_usse2_limm(clear_shader + pre, 0, probe_addr + PROBE_R1_OFF_BYTES);
			pre += PROBE_WORDS_PER_INST;
			clear_shader[pre++] = USSE2_ST_R1_AT_R0_LOW;
			clear_shader[pre++] = USSE2_ST_R1_AT_R0_HIGH;
			clear_shader[pre++] = USSE2_WDF_LOW;
			clear_shader[pre++] = USSE2_WDF_HIGH;
		}
		memcpy(clear_shader + pre, probe_prog + cut, tail * 4);
		clear_words = pre + tail;
		goto upload;
	}
	if (tex_mode) {		/* --tex: fa440700; [rb: pa0 to the probe page + 8;] or o0, pa0, #0 [skipinv end] */
		clear_shader[pre++] = 0;
		clear_shader[pre++] = 0xfa440700;
		if (tex_rb) {	/* sgx2-asm words */
			sgxtex_usse2_limm(clear_shader + pre, 0, probe_addr + 8);
			clear_shader[pre + 1] |= SKIPINV;
			pre += 2;
			clear_shader[pre++] = 0xa0400000;	/* or r2, pa0, #0 [skipinv] */
			clear_shader[pre++] = 0x50810008;
			clear_shader[pre++] = 0x80000002;	/* st.a.d r0, #0, r2 [moe skipinv] */
			clear_shader[pre++] = 0xf0220000 | SKIPINV;
			clear_shader[pre++] = 0;		/* wdf [skipinv] */
			clear_shader[pre++] = 0xf9200000 | SKIPINV;
		}
		clear_shader[pre++] = 0xa0000000;	/* or o0, pa0, #0 [skipinv], h18 the end */
		clear_shader[pre++] = 0x50810009 | 1u << 18;
		for (int i = 0; i < 16; i++, pre += 2) {	/* nops after the end, as the clear of stores */
			clear_shader[pre] = 0;
			clear_shader[pre + 1] = 0xf8000140;
		}
		clear_words = pre;
		goto upload;
	}
	if (pix_mode >= 0) {	/* --pix: limm o0, #colour (o is bank 1 in h0-1, usse2-isa.md) */
		if (pix_mode & 8) {
			clear_shader[pre++] = 0;
			clear_shader[pre++] = 0xfa440700;
		}
		sgxtex_usse2_limm(clear_shader + pre, 0, CLEAR_COLOUR);
		clear_shader[pre + 1] |= 1 | (pix_mode & 1 ? SKIPINV : 0) | (pix_mode & 2 && !(pix_mode & 16) ? 1u << 18 : 0);
		pre += 2;
		for (uint32_t o = 1; pix_mode & 32 && o < 8; o++, pre += 2) {	/* b5: o1-o7 the colour too */
			sgxtex_usse2_limm(clear_shader + pre, o, CLEAR_COLOUR);
			clear_shader[pre + 1] |= 1 | (pix_mode & 1 ? SKIPINV : 0);
		}
		if (pix_mode & 16) {	/* o0 read back and stored at the probe page + 8 (sgx2-asm words) */
			sgxtex_usse2_limm(clear_shader + pre, 0, probe_addr + 8);
			clear_shader[pre + 1] |= SKIPINV;
			pre += 2;
			clear_shader[pre++] = 0x60400000;	/* or r2, o0, #0 [skipinv] */
			clear_shader[pre++] = 0x50810008;
			clear_shader[pre++] = 0x80000002;	/* st.a.d r0, #0, r2 [moe skipinv] */
			clear_shader[pre++] = 0xf0220000 | SKIPINV;
			clear_shader[pre++] = 0;		/* wdf [skipinv] */
			clear_shader[pre++] = 0xf9200000 | SKIPINV;
		}
		if (!(pix_mode & 4)) {
			if (!(pix_mode & 2) || pix_mode & 16)
				pre += sgxtex_usse2_nop(clear_shader + pre, !no_end_word);
			for (int i = 0; i < 16; i++, pre += 2) {	/* nops after the end, as the clear of stores */
				clear_shader[pre] = 0;
				clear_shader[pre + 1] = 0xf8000140;
			}
			clear_words = pre;
			goto upload;
		}
	}
	clear_words = sgxtex_usse2_clear_stores(clear_shader + pre, sizeof(clear_shader) / 4 - pre, dst,
						 CLEAR_COLOUR, clear_w, clear_w, 64, !no_end_word);
	if (!clear_words)
		die("the clear of stores doesn't fit", EINVAL);
	clear_words += pre;
upload:
	clear_bo = bo(DRM_POWERVR_SGX_HEAP_USSE_PIXEL, clear_bo_off + clear_words * 4);
	clear_use = clear_bo.va + clear_bo_off;
	put(&clear_bo, clear_use, clear_shader, clear_words);
	upload(&clear_bo, clear_use, clear_words * 4);
	if (verbose)
		printf("USSE2 clear: %u words of stores at 0x%08x, %ux%u at 0x%08x\n", clear_words, clear_use,
		       clear_w, clear_w, dst);
}

/*
 * --ta's state task (USSE2 words, low word first): phas.i wait=7 (the SGX545's state-emit
 * start, and the word every SGX544 task so far needs), pa0 and pa1 to o0 and o1 by `or #0`
 * (lim=1: the pa0 and pa1 keys' values limmed into o0 and o1, no DOUTA needed), then the
 * ending emit=k picks: 3 the SGX545's three-emit end (emit.t3 r0; op0xd6; emit.t1 o0 [end
 * f3_20]), 2 its last emit alone, 1 the SGX535's single emit.t1 r0, #2, #0 [end f3_20], 0 no
 * emit (phas.i, nop [end]). tgt=t sets the last emit's target (h14-15); tail=1 takes [end]
 * off it and ends with fa440700, nop [end]. The emit and op0xd6 words are the SGX545's
 * encoding (sgx-asm): the special class keeps it on USSE2 (usse2-isa.md), and the SGX544's
 * own end-of-tile emits decode with it. mark2=1 stores 0xe2e2e2e2 at the mark + 0xc after
 * emit.t3 and op0xd6, and with tail=1 0xe3e3e3e3 at + 0x10 after the last emit (r2, r3).
 */
static void ta_store2(uint32_t *w, uint32_t *n, uint32_t off, uint32_t v)
{
	static const uint32_t st_r2_r3[2] = { 0x80008003, 0xf0220000 };	/* st.a.d r2, #0, r3 [moe] */

	sgxtex_usse2_limm(w + *n, 2, ta_mark_addr + off);
	sgxtex_usse2_limm(w + *n + 2, 3, v);
	memcpy(w + *n + 4, st_r2_r3, 8);
	memcpy(w + *n + 6, u2_wdf_w, 8);
	for (int i = 1; i < 8; i += 2)
		w[*n + i] |= SKIPINV;
	*n += 8;
}

static uint32_t ta_task(uint32_t *w)
{
	static const uint32_t head[] = { 0x00000000, 0xfa440700,	/* phas.i #0, #0 [wait=7] */
					 0xa0000000, 0x50010009,	/* or o0, pa0, #0 */
					 0xa0200080, 0x50010009 };	/* or o1, pa1, #0 */
	static const uint32_t end3[] = { 0xa0000000, 0xfb23c000,	/* emit.t3 r0, #0, #0 */
					 0x00000000, 0xff200000 };	/* op0xd6 #0 */
	static const uint32_t last2[] = { 0xa0200000, 0xfb2f4000 };	/* emit.t1 o0, #0, #0 [end f3_20] */
	static const uint32_t last1[] = { 0xa0200100, 0xfb274000 };	/* emit.t1 r0, #2, #0 [end f3_20] */
	static const uint32_t end0[] = { 0x00000000, 0xfa440700, 0x00000000, 0xf8040140 };
	uint32_t n = 0, mark[48], mn = 0;

	/*
	 * The marker at +0, then pa0-pa3 each from a base of its own at +0x40 + 0x40 * i (no
	 * immediate offsets: their unit on USSE2 stores is unproven), r0 back to 0; [skipinv].
	 */
	if (ta_mark) {
		sgxtex_usse2_probe_store(mark, ta_mark_addr, TA_MARK_WORD);	/* limm, limm, st, wdf */
		mn = 8;
		for (uint32_t i = 0; i < 4; i++) {
			sgxtex_usse2_limm(mark + mn, 0, ta_mark_addr + 0x40 + 0x40 * i);
			mark[mn + 2] = 0xa0000000 | i;	/* st.a.d r0, #0, pa<i> [moe] (sgx2-asm) */
			mark[mn + 3] = 0xf0220000;
			mn += 4;
		}
		memcpy(mark + mn, u2_wdf_w, 8), mn += 2;
		sgxtex_usse2_limm(mark + mn, 0, 0), mn += 2;
		for (uint32_t i = 1; i < mn; i += 2)
			mark[i] |= SKIPINV;
	}
	if (ta_mark == 1)
		memcpy(w, mark, mn * 4), n += mn;
	memcpy(w + n, head, 8), n += 2;
	if (ta_mark == 2)
		memcpy(w + n, mark, mn * 4), n += mn;
	if (ta_lim) {	/* limm o0, #pa0; limm o1, #pa1 (h0: the output bank, sgx2-asm) */
		sgxtex_usse2_limm(w + n, 0, ta_pa0);
		sgxtex_usse2_limm(w + n + 2, 1, ta_pa1);
		w[n + 1] |= 1;
		w[n + 3] |= 1;
		n += 4;
	} else if (ta_wk) {	/* the working task's one move: or o0, pa0, #0 [rpt=2] with h21, h23 (h12 rpt) */
		w[n] = 0xa0000000;
		w[n + 1] = 0x50a11009;
		n += 2;
	} else {
		memcpy(w + n, head + 2, 16), n += 4;
	}
	if (ta_emit == 0 && !ta_wk) {
		memcpy(w + n, end0, sizeof(end0));
		return n + 4;
	}
	if (ta_emit == 3 && !ta_wk) {
		memcpy(w + n, end3, sizeof(end3)), n += 4;
		if (ta_mark2)
			ta_store2(w, &n, 0x200, 0xe2e2e2e2u);
	}
	memcpy(w + n, ta_emit == 1 && !ta_wk ? last1 : last2, 8);
	w[n + 1] = (w[n + 1] & ~0xc000u) | (ta_tgt & 3) << 14;
	if (ta_tail)
		w[n + 1] &= ~(1u << 18);
	n += 2;
	if (ta_tail) {
		if (ta_mark2)
			ta_store2(w, &n, 0x240, 0xe3e3e3e3u);
		memcpy(w + n, end0, sizeof(end0)), n += 4;
	}
	return n;
}

/* The 3D's state update's pixel task, the one --probe's geometry-less render runs. */
static uint32_t ta_state_use;

static int ta_ap(char *s, int k, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	k += vsnprintf(s + k, k < 4096 ? 4096 - k : 0, fmt, ap);
	va_end(ap);
	return k;
}

/*
 * wk: a PDS program in the working TA's form, written as it lies in memory: data words 0/1, 4/5
 * and 8/9 for src1 rows 0, 1 and 2 (a row is four words), code from word 12; every MOVS with
 * selects (0, 0, 3, 1), condition 7; the DOUTAs src2 row 12 (0x18000, bits 13-17), the DOUTUs src2 row 0. DOUTA (v0, c0), DOUTA (v1, c1), DOUTU
 * (task, 0), HALT; with v0 = v1 = c0 = c1 = 0 the empty update: data words 0/1 the DOUTU,
 * code from word 4, DOUTU, HALT.
 */
static void ta_wk_pds(uint32_t va, uint32_t v0, uint32_t c0, uint32_t v1, uint32_t c1, uint32_t task)
{
	uint32_t w[16] = { 0 };

	if (v0 == 0x800 && c0 == 0 && v1 == 0 && c1 == 0x100)
		ta_state_use = va;
	if (!v0 && !c0 && !v1 && !c1) {
		w[0] = task;
		w[4] = PE_MOVS(0, 0, 0, 0, 3, 1, PE_DOUTU);
		w[5] = PDS_HALT_WORD;
		put(&ta_pds, va, w, 6);
		return;
	}
	w[0] = v0, w[1] = c0, w[4] = v1, w[5] = c1, w[8] = task;
	w[12] = PE_MOVS(0, 24, 0, 0, 3, 1, PE_DOUTA);
	w[13] = PE_MOVS(1, 24, 0, 0, 3, 1, PE_DOUTA);
	w[14] = PE_MOVS(2, 0, 0, 0, 3, 1, PE_DOUTU);
	w[15] = PDS_HALT_WORD;
	put(&ta_pds, va, w, 16);
}

/* USSE2 words for the draw's tasks (low word first). */
#define U2_PHAS_WAIT7_LO		0x00000000u	/* phas.i #0, #0 [wait=7] */
#define U2_PHAS_WAIT7_HI		0xfa440700u
#define U2_NOP_END_LO			0x00000000u	/* nop [end] */
#define U2_NOP_END_HI			0xf8040140u
/* or o<k>, pa<k>, #0: the working TA task's form, o in l21-27, pa in l7-13 (single numbering) */
#define U2_OR_OPA_LO_RAW		0xa0000000u
#define U2_OR_OPA_HI_RAW		0x50010009u
#define U2_OR_DST_SHIFT			21
#define U2_OR_SRC_SHIFT			7
/* limm's output bank: h0 (sgx2-asm) */
#define U2_LIMM_OBANK_FLAG		BIT(0)
/* emit (SGX545 fields, sgx.xml): target h14-15, end h18, f12 h12, f3_20 l21, src0 o-bank h19 */
#define U2_EMIT_T1_O0_END_F320_LO	0xa0200000u	/* emit.t1 o0, #0, #0 [end f3_20] (working) */
#define U2_EMIT_T1_O0_END_F320_HI	0xfb2f4000u
#define U2_EMIT_T1_R0_END_F320_HI	0xfb274000u	/* emit.t1 r0, #0, #0 [end f3_20] */
#define U2_EMIT_F12_FLAG		BIT(12)		/* the SGX535 vertex emit's f12 */
#define U2_EMIT_F10_FLAG		BIT(10)
/* emit.t3 r0, #0, #0 [end f12 f10]: the SGX545 vertex task's first phase (target 3, no f3_20) */
#define U2_EMIT_T3_R0_END_LO		0xa0000000u
#define U2_EMIT_T3_R0_END_HI		0xfb27c000u

/*
 * The draw's vertex task: phas.i, pa0-pa7 to o0-o7, then the ending vtask= picks:
 * 0 the SGX535 driver's one-phase vertex emit (emit.t1 r0, #0, #0 [end f12 f3_20]);
 * 1 nop [end] (no emit: the stock compiler's program as it hands it over);
 * 2 the TA state task's emit.t1 o0, #0, #0 [end f3_20];
 * 3 emit.t1 r0, #0, #0 [end f3_20] (no f12);
 * 4 the SGX545's two phases: emit.t3 r0, #0, #0 [end f12 f10], phas.i, then
 *   emit.t1 r0, #0, #0 [end f12 f10 f3_20];
 * 5 emit.t1 r0, #0, #0 [end f12 f10 f3_20] alone;
 * 6 as 0, but the outputs limmed, ignoring the fetch: o0-o3 the first vertex's x, y, z
 *   and 1.0, o4-o7 the colour (every vertex the same: a degenerate triangle).
 */
static uint32_t ta_draw_vtask(uint32_t *w)
{
	uint32_t n = 0;

	static const float colour[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
	uint32_t moves = ta_vtask == 6 ? 0 : ta_vfmt ? TA_DRAW_VFMT1_POS_DWORDS : TA_DRAW_VTX_DWORDS;
	const float pos[4] = { ta_tri[0], ta_tri[1], ta_vz, 1.0f };

	w[n++] = U2_PHAS_WAIT7_LO, w[n++] = U2_PHAS_WAIT7_HI;
	if (ta_vcol) {
		static const uint32_t mv[][2] = {
			{ 0, 0 }, { 1, 1 },
			{ TA_DRAW_VCOL_O_RED, TA_DRAW_VCOL_RED_DWORD },
			{ TA_DRAW_VCOL_O_GREEN, TA_DRAW_VCOL_GREEN_DWORD },
		};
		const uint32_t lm[][2] = {
			{ 2, f32w(ta_vz) }, { 3, f32w(1.0f) },
			{ TA_DRAW_VCOL_O_BLUE, f32w(0.0f) }, { TA_DRAW_VCOL_O_ALPHA, f32w(1.0f) },
		};

		for (uint32_t i = 0; i < sizeof(mv) / sizeof(mv[0]); i++) {
			w[n++] = U2_OR_OPA_LO_RAW | mv[i][0] << U2_OR_DST_SHIFT | mv[i][1] << U2_OR_SRC_SHIFT;
			w[n++] = U2_OR_OPA_HI_RAW;
		}
		for (uint32_t i = 0; i < sizeof(lm) / sizeof(lm[0]); i++, n += 2) {
			sgxtex_usse2_limm(w + n, lm[i][0], lm[i][1]);
			w[n + 1] |= U2_LIMM_OBANK_FLAG;
		}
		moves = TA_DRAW_VTX_DWORDS;	/* every output written */
	}
	for (uint32_t k = 0; k < moves && !ta_vcol; k++) {
		w[n++] = U2_OR_OPA_LO_RAW | k << U2_OR_DST_SHIFT | k << U2_OR_SRC_SHIFT;
		w[n++] = U2_OR_OPA_HI_RAW;
	}
	for (uint32_t k = moves; k < TA_DRAW_VTX_DWORDS; k++, n += 2) {	/* vfmt=1: w, colour */
		sgxtex_usse2_limm(w + n, k, f32w(ta_vtask == 6 ? (k < 4 ? pos[k] : colour[k - 4]) :
						 k == moves ? 1.0f : colour[k - moves - 1]));
		w[n + 1] |= U2_LIMM_OBANK_FLAG;
	}
	switch (ta_vtask) {
	case 0:
	case 6:
		w[n++] = U2_EMIT_T1_O0_END_F320_LO, w[n++] = U2_EMIT_T1_R0_END_F320_HI | U2_EMIT_F12_FLAG;
		break;
	case 1:
		w[n++] = U2_NOP_END_LO, w[n++] = U2_NOP_END_HI;
		break;
	case 2:
		w[n++] = U2_EMIT_T1_O0_END_F320_LO, w[n++] = U2_EMIT_T1_O0_END_F320_HI;
		break;
	case 4:
		w[n++] = U2_EMIT_T3_R0_END_LO;
		w[n++] = U2_EMIT_T3_R0_END_HI | U2_EMIT_F12_FLAG | U2_EMIT_F10_FLAG;
		w[n++] = U2_PHAS_WAIT7_LO, w[n++] = U2_PHAS_WAIT7_HI;
		/* fall through */
	case 5:
		w[n++] = U2_EMIT_T1_O0_END_F320_LO;
		w[n++] = U2_EMIT_T1_R0_END_F320_HI | U2_EMIT_F12_FLAG | U2_EMIT_F10_FLAG;
		break;
	default:
		w[n++] = U2_EMIT_T1_O0_END_F320_LO, w[n++] = U2_EMIT_T1_R0_END_F320_HI;
		break;
	}
	return n;
}

/* PDS words for the draw's programs (PE_MOVS's SGX544 form: src2 row b12-17). */
#define PDS_OP_SHIFT			28
#define PDS_ALU_CC_ALWAYS_RAW		0x07000000u
#define PDS_OP_ADD_VAL			4u
#define PDS_OP_MUL16_VAL		6u
#define PDS_OP_OR_VAL			0xcu
#define PDS_S1_IN0_LO_VAL		0x80u	/* S1 numbering: in0's low half */
#define PDS_U_DS1_VAL			0x40u	/* U numbering: DS1 word 0 */
#define PDS_DS0_TMP0			0x30u	/* DS0 0x30:0x31, src1 row 0x18 */
#define PDS_ROW_DS0_TMP_VAL		0x18u
#define PDS_DS1_TMP2			0x32u	/* DS1 0x32: the index x stride */
#define PDS_SRC2_ROW_DOUTA_VAL		24u	/* the working DOUTAs' src2 field */
#define PE_DOUTD			3
#define PDS_DOUTU_CC3_RAW		0x03000000u	/* condition 3: the SGX545's closing vertex DOUTU */
#define PDS_DOUTD_CTRL_DWORDS_SHIFT	0	/* dwords - 1 */
#define PDS_DOUTD_CTRL_REG_SHIFT	8	/* the first attribute register */
/*
 * vdoutu=1: the vertex DOUTU as the hardware's working draw has it: selects 0, 0, 3, 3 and
 * bit 4 of the destination field set (0x15). vx2=1: its DOUTD form instead of ADD and OR,
 * the x2 MOVS (b24-27 all set) that adds a third word, src2 row 0x19 (DS1 0x32, the index x
 * stride, in 2-dword rows), to the address: src1 row 0, selects 0, 0, 3, 1. It bins and
 * renders (sgx544-a31.md, "Twelfth round"); the ADD/OR form (vx2=0) still bins nothing.
 */
#define PDS_DOUTU_DEST_B4_FLAG		BIT(4)
#define PDS_MOVS_X2_RAW			0x2f000000u
#define PDS_MOVS_SRC1_ROW_SHIFT		18
#define PDS_MOVS_SRC2_ROW_SHIFT		12
#define PDS_MOVS_SEL0_SHIFT		11
#define PDS_MOVS_SEL1_SHIFT		9
#define PDS_MOVS_SEL2_SHIFT		7
#define PDS_MOVS_SEL3_SHIFT		5
/*
 * This core's PDS data rows are 2 dwords in each bank: src1 row r names DS0 words 2r and
 * 2r+1, src2 row r DS1 words 2r and 2r+1 (sgx544-a31.md, "Twelfth round"). The MOVS src2
 * field is b12-17 and select 0 the one bit b11.
 */
#define PDS_DATA_ROW_DWORDS		2u
#define PDS_ROW_DS1_TMP2_VAL		(PDS_DS1_TMP2 / PDS_DATA_ROW_DWORDS)	/* 0x19 */
#define PDS_X2_SEL0_VAL			0u	/* one bit: the old 2 spilled into the src2 row */
#define PDS_X2_SEL2_VAL			3u
#define PDS_X2_SEL3_VAL			1u
#define PDS_DOUTU_SEL3_HW_VAL		3u

/*
 * The vertex fetch, per vertex (PDS.md "What the DDK generates"; the SGX544's rows are 2
 * dwords, PDS_DATA_ROW_DWORDS): DS0 row 0 = (vertex buffer, DMA control), DS1[0] = the
 * stride; DS0 row 1 = the DOUTU.
 * ds1[0x32] = in0 * stride (MUL16), ds0[0x30] = buffer + that (ADD), ds0[0x31] = the control
 * (OR with ds1[1] = 0), DOUTD of row 0x18 in the working DOUTAs' two-word form, DOUTU cc3 of
 * row 1, HALT; or, with vx2=1, the one-MOVS form (DOUTD .x2, adding src2's word).
 */
static uint32_t ta_draw_vpds(uint32_t *w, uint32_t vb, uint32_t doutu0)
{
	uint32_t n = 8;

	memset(w, 0, 8 * 4);
	w[0] = vb;
	w[1] = ((ta_vfmt ? TA_DRAW_VFMT1_DWORDS : TA_DRAW_VTX_DWORDS) - 1) << PDS_DOUTD_CTRL_DWORDS_SHIFT |
	       0 << PDS_DOUTD_CTRL_REG_SHIFT;
	w[2] = (ta_vfmt ? TA_DRAW_VFMT1_DWORDS : TA_DRAW_VTX_DWORDS) * 4;
	w[4] = doutu0;
	w[n++] = PE_ALU(PDS_OP_MUL16_VAL, 0, PDS_S1_IN0_LO_VAL, 0, PDS_U_DS1_VAL + PDS_DS1_TMP2);
	if (ta_vx2) {
		w[n++] = PDS_MOVS_X2_RAW | 0 << PDS_MOVS_SRC1_ROW_SHIFT |
			 PDS_ROW_DS1_TMP2_VAL << PDS_MOVS_SRC2_ROW_SHIFT |
			 PDS_X2_SEL0_VAL << PDS_MOVS_SEL0_SHIFT |
			 0 << PDS_MOVS_SEL1_SHIFT |
			 PDS_X2_SEL2_VAL << PDS_MOVS_SEL2_SHIFT | PDS_X2_SEL3_VAL << PDS_MOVS_SEL3_SHIFT |
			 PE_DOUTD;
	} else {
		w[n++] = PE_ALU(PDS_OP_ADD_VAL, 0, 0, 2 * PDS_DS1_TMP2, PDS_DS0_TMP0);
		w[n++] = PE_ALU(PDS_OP_OR_VAL, 0, 2 * 1, 2 * 1, PDS_DS0_TMP0 + 1);
		w[n++] = PE_MOVS(PDS_ROW_DS0_TMP_VAL, PDS_SRC2_ROW_DOUTA_VAL, 0, 0, 3, 1, PE_DOUTD);
	}
	w[n++] = (PE_MOVS(1, 0, 0, 0, 3, ta_vdoutu ? PDS_DOUTU_SEL3_HW_VAL : 1, PE_DOUTU) &
		  ~PDS_ALU_CC_ALWAYS_RAW) | PDS_DOUTU_CC3_RAW |
		 (ta_vdoutu ? PDS_DOUTU_DEST_B4_FLAG : 0);
	w[n++] = PDS_HALT_WORD;
	return n;
}

static uint32_t f32w(float f)
{
	uint32_t u;

	memcpy(&u, &f, 4);
	return u;
}

/*
 * The draw's state task, once the background block's PDS words are known (submit()): phas.i,
 * limm o0-o11 with the block, emit.t1 o0, #0, #0 [end f3_20], at the task object + 0x600.
 */
static void ta_draw_stask(const uint32_t *bg)
{
	uint32_t blk[TA_SB_WORDS_MAX] = {
		TA_SB_HDR_CLEAR_RAW, TA_SB_ISPA_ALWAYS_RAW, TA_SB_ISPB_RAW, bg[0], bg[1], bg[2],
		TA_SB_RGNCLIP_ON_FLAG | (ta_nx - 1), ta_ny - 1,
		TA_DRAW_VTX_DWORDS << TA_SB_OUTSEL_DWORDS_SHIFT | TA_SB_OUTSEL_CLEAR_RAW,
		TA_SB_MTE_CLEAR_RAW, TA_SB_TSP0_ONE_VEC4_VAL, 0,
	};
	uint32_t w[64], n = 0;

	if (!ta_draw || ta_stask_done)
		return;
	ta_stask_done = 1;
	if (ta_vp) {	/* the viewport group: the target's pixels from clip space, y up as a pbuffer */
		const float half_w = 32.0f * ta_nx / 2, half_h = 32.0f * ta_ny / 2;
		const uint32_t vp[TA_SB_VIEWPORT_WORDS] = {
			f32w(half_w), f32w(half_w), f32w(half_h), f32w(half_h), f32w(0.5f), f32w(0.5f),
		};

		memmove(blk + TA_SB_VIEWPORT_AT + TA_SB_VIEWPORT_WORDS, blk + TA_SB_VIEWPORT_AT,
			(TA_SB_WORDS - TA_SB_VIEWPORT_AT) * 4);
		memcpy(blk + TA_SB_VIEWPORT_AT, vp, sizeof(vp));
		blk[0] |= TA_SB_HDR_VIEWPORT_FLAG;
		blk[TA_SB_VIEWPORT_AT + TA_SB_VIEWPORT_WORDS + 1] = TA_SB_MTE_DRAW_RAW;
	}
	for (uint32_t i = 0; i < ta_sb_n; i++)
		if (ta_sb_set & 1u << i)
			blk[i] = ta_sb[i];
	w[n++] = U2_PHAS_WAIT7_LO, w[n++] = U2_PHAS_WAIT7_HI;
	for (uint32_t i = 0; i < ta_sb_n; i++, n += 2) {
		sgxtex_usse2_limm(w + n, i, blk[i]);
		w[n + 1] |= U2_LIMM_OBANK_FLAG;
	}
	w[n++] = U2_EMIT_T1_O0_END_F320_LO, w[n++] = U2_EMIT_T1_O0_END_F320_HI;
	put(&ta_use, ta_use.va + TA_DRAW_STASK_OFF, w, n);
	upload(&ta_use, ta_use.va + TA_DRAW_STASK_OFF, n * 4);
	printf("--ta draw: state block");
	print_words(blk, ta_sb_n);
	printf("--ta draw: state task 0x%08x", ta_use.va + TA_DRAW_STASK_OFF);
	print_words(w, n);
}

/*
 * The draw's part of the stream (draw=1 or 2), before the terminate frame: the state update,
 * then (draw=1) the draw. Returns the words written at b.
 */
static uint32_t ta_draw_stream(uint32_t *b, uint32_t use_off)
{
	uint32_t sp = ta_pds.va + TA_DRAW_SPDS_OFF, vp = ta_pds.va + TA_DRAW_VPDS_OFF;
	uint32_t so = use_off + TA_DRAW_STASK_OFF, vo = use_off + TA_DRAW_VTASK_OFF;
	uint32_t w[64], n = 0, k, *vb, rows;
	uint16_t *ib;

	/* the state update's program: DOUTU (row 0) the state task, HALT (the empty update's form) */
	memset(w, 0, sizeof(w));
	w[0] = (10 + (so >> 23)) | ((so & 0x7fffff) >> 3) << 4;
	w[4] = PE_MOVS(0, 0, 0, 0, 3, 1, PE_DOUTU);
	w[5] = PDS_HALT_WORD;
	put(&ta_pds, sp, w, 6);
	b[n++] = VDM_TYPE_STATE_VAL << VDM_TYPE_SHIFT | sp >> VDM_PDS_ADDR_SHIFT;
	b[n++] = 2u << VDM_STATE_ROWS_SHIFT | VDM_STATE_TA_BLOCK_RAW | 1u << VDM_STATE_INDEX_SHIFT |
		 (ta_sb_n + TA_SB_SIZE_ROUND) >> 2;
	printf("--ta draw: state program 0x%08x", sp);
	print_words(w, 6);
	if (ta_draw != 1)
		return n;

	/* the vertices and the index list */
	ta_vb = bo(DRM_POWERVR_SGX_HEAP_GENERAL, TA_DRAW_VB_BYTES);
	vb = (uint32_t *)ta_vb.cpu;
	for (uint32_t v = 0; v < 3; v++) {
		uint32_t *p = vb + v * (ta_vfmt ? TA_DRAW_VFMT1_DWORDS : TA_DRAW_VTX_DWORDS);

		p[0] = f32w(ta_tri[2 * v]), p[1] = f32w(ta_tri[2 * v + 1]), p[2] = f32w(ta_vz);
		if (ta_vfmt) {
			p[3] = TA_DRAW_VFMT1_COLOUR_RAW;
			if (ta_vcol) {
				p[TA_DRAW_VCOL_GREEN_DWORD] = f32w(ta_vcol_rg[v][1]);
				p[TA_DRAW_VCOL_RED_DWORD] = f32w(ta_vcol_rg[v][0]);
			}
			continue;
		}
		p[3] = f32w(1.0f);
		p[4] = f32w(0.25f), p[5] = f32w(0.5f), p[6] = f32w(0.75f), p[7] = f32w(1.0f);
	}
	ib = (uint16_t *)(ta_vb.cpu + TA_DRAW_IB_OFF);
	{
		static const uint16_t idx[TA_DRAW_IB_HALFWORDS] = { 1, 0, 2, 0, 0, 0 };

		memcpy(ib, idx, sizeof(idx));
	}

	/* the vertex task and its fetch program */
	k = ta_draw_vtask(w);
	put(&ta_use, ta_use.va + TA_DRAW_VTASK_OFF, w, k);
	upload(&ta_use, ta_use.va + TA_DRAW_VTASK_OFF, k * 4);
	printf("--ta draw: vertex task 0x%08x", ta_use.va + TA_DRAW_VTASK_OFF);
	print_words(w, k);
	k = ta_draw_vpds(w, ta_vbva ? ta_vbva : ta_vb.va, (10 + (vo >> 23)) | ((vo & 0x7fffff) >> 3) << 4);
	put(&ta_pds, vp, w, k);
	rows = 2;	/* two 16-byte data rows */
	printf("--ta draw: vertex program 0x%08x", vp);
	print_words(w, k);

	b[n++] = ta_dw0_set ? ta_dw0 : VDM_DRAW_W0_TRI_RAW | TA_DRAW_INDEX_COUNT;
	b[n++] = ta_ibva ? ta_ibva : ta_vb.va + TA_DRAW_IB_OFF;
	b[n++] = VDM_DRAW_W2_BATCH8_RAW;
	b[n++] = VDM_DRAW_W3_MAXINDEX_RAW;
	b[n++] = (ta_vpt - 1) << VDM_DRAW_VPT_SHIFT | vp >> VDM_PDS_ADDR_SHIFT;
	b[n++] = ta_dinfo_set ? ta_dinfo : ta_vfmt ? TA_DRAW_VFMT1_INFO_RAW :
		 TA_DRAW_VTX_DWORDS << VDM_DRAW_INFO_OUT_SHIFT | VDM_DRAW_INFO_B22_VAL << VDM_DRAW_INFO_B22_SHIFT |
		 TA_DRAW_VTX_DWORDS << VDM_DRAW_INFO_IN_SHIFT | rows << VDM_DRAW_INFO_ROWS_SHIFT;
	printf("--ta draw: vertices 0x%08x, indices 0x%08x, triangle (%g,%g) (%g,%g) (%g,%g) z %g\n",
	       ta_vb.va, ta_vb.va + TA_DRAW_IB_OFF, ta_tri[0], ta_tri[1], ta_tri[2], ta_tri[3],
	       ta_tri[4], ta_tri[5], ta_vz);
	return n;
}

/*
 * --ta: the TA's memory and programs, and the probe_xfer_regs that runs the pass before the
 * job (sgx544-a31.md, "A TA pass"). Layout: a block of four pages (region headers for 0x021c,
 * tail pointers for 0x0220, the VDM stream, spare), a DPM state page (0x062c), a 0x222-page
 * parameter buffer and its free list as --rgn dpm, the terminate's PDS program in the PDS
 * vertex heap and its task in the USSE vertex heap (code base 10).
 */
static void ta_build(void)
{
	uint32_t base = X.bg & 0xfff00000u, pages = 0x222, first, last, *fl, *b, t[96], d[64] = { 0 };
	uint32_t use_off, doutu0, rows, n, vdm, c = 12, pdsn;
	uint32_t pre_rows = 0;
	char *s = malloc(4096);
	int k = 0;

	if (!s)
		die("malloc", ENOMEM);
	if (!ta_pa1_set)	/* the region bound follows the tile count, so the TA's last-region mark
				 * lands on the last entry that has a stream (sgx544-a31.md, "The region
				 * bound (pa1)"): (32-pixel columns - 1) << 16 | (32-pixel rows - 1) */
		ta_pa1 = (ta_nx - 1) << 16 | (ta_ny - 1);
	ta_blk = bo(DRM_POWERVR_SGX_HEAP_GENERAL, 0x5000);
	ta_st = bo(DRM_POWERVR_SGX_HEAP_GENERAL, 0x1000);
	ta_pb = bo(DRM_POWERVR_SGX_HEAP_GENERAL, pages * 0x1000);
	first = (ta_pb.va - base) >> 12;
	last = first + pages - 1;
	ta_fl = bo(DRM_POWERVR_SGX_HEAP_GENERAL, (last + 1) * 4);
	if (ta_pb.va < base || last > 0xfffe)
		die("--ta: the PB is out of the DPM's reach", ERANGE);
	fl = (uint32_t *)ta_fl.cpu;
	for (uint32_t i = first; i <= last; i++)
		fl[i] = (i == first ? 0xffffu : i - 1) << 16 | (i == last ? 0xffffu : i + 1);
	if (ta_fill) {
		for (uint32_t i = 0; i < 0x2000 / 4; i++)
			((uint32_t *)ta_blk.cpu)[i] = TA_FILL_WORD;
		for (uint32_t i = 0; i < 0x1000 / 4; i++)
			((uint32_t *)ta_st.cpu)[i] = TA_FILL_WORD;
		for (uint32_t i = 0; i < 16 * 0x400; i++)
			((uint32_t *)ta_pb.cpu)[i] = TA_FILL_WORD;
	}
	if (ta_tp) {	/* tp: the tail-pointer page (0x0220) as a working TA leaves it, 0x8040xxxx
			 * (STATE.md "Region headers and tail pointers"); overrides fill=1 there */
		uint32_t *tp = (uint32_t *)(ta_blk.cpu + 0x1000);

		for (uint32_t i = 0; i < 0x1000 / 4; i++)
			tp[i] = 0x80400000u | i;
	}

	if (ta_arr) {	/* the working render's region array (sgx544-a31.md, "A render before the transfer") */
		uint32_t *h = (uint32_t *)ta_blk.cpu, last = 0;
		uint32_t soff = ta_blk.va + 0x3800 - base;
		uint32_t stride = ta_st_form ? 64 : 0;	/* a working render's per-tile stream slots are 64
							 * bytes apart, every stream offset on a 64-byte
							 * boundary (sgx544-a31.md, "RT9-RT12") */

		memset(h, 0, 64 * 12);
		for (uint32_t i = 0; i < 64; i++) {
			uint32_t xh = i >> 5, j = i & 31, x = (j & 3) + 4 * xh, y = j >> 2, *e = h + 3 * i;

			e[0] = 2 * x << 16 | 2 * y | (y >= 4) << 12 | xh << 13;
			if (x >= ta_nx || y >= ta_ny) {
				e[0] |= 0x200;
			} else {
				e[1] = ta_hw1z ? 0 : soff;	/* every inside tile its own stream, as the SGX530's and
						 * the stock render's are (sgx530-host-tiling.md) */
				soff += stride;
				last = i;
			}
		}
		if (ta_arr == 2)
			h[0] |= 0x04000000, h[3 * last] |= 0x90000000;
		((uint32_t *)ta_blk.cpu)[0x3800 / 4] = 0xc0000000;
	}

	/* the state task, at the start of the USSE vertex heap's first code window */
	ta_mark_addr = ta_blk.va + 0x3000;
	ta_use = bo(DRM_POWERVR_SGX_HEAP_USSE_VERTEX, 0x1000);
	n = ta_task(t);
	put(&ta_use, ta_use.va, t, n);
	if (ta_pre || ta_wk) {	/* the empty update's task at +0x200: phas.i, nop [end]; wk: phas.i [end] */
		static const uint32_t pre_task[] = { 0x00000000, 0xfa440700, 0x00000000, 0xf8040140 };
		static const uint32_t wk_task[] = { 0x00000000, 0xfa4c0700, 0x00000000, 0xf8040140 };

		put(&ta_use, ta_use.va + 0x200, ta_wk ? wk_task : pre_task, 4);
		upload(&ta_use, ta_use.va, 0x200 + 16);
	} else {
		upload(&ta_use, ta_use.va, n * 4);
	}
	use_off = ta_use.va - (uint32_t)heap_base[DRM_POWERVR_SGX_HEAP_USSE_VERTEX];
	ta_state_use = ta_use.va + 0x200;	/* the working frame's state update (wk) */
	if ((ta_mark || ta_mark2) && ta_temps < 4)	/* the markers write r0-r3 */
		ta_temps = 4;
	doutu0 = ((ta_temps + 3) >> 2) << 24 | (10 + (use_off >> 23)) | ((use_off & 0x7fffff) >> 3) << 4;
	if (10 + (use_off >> 23) > 13)
		die("--ta: the task is past code base 13", ERANGE);

	/*
	 * The terminate's PDS program, as the SGX545's VDM type-6 program: DOUTA (pa0, register
	 * 0), reps x DOUTA (pa1, register 1), DOUTU the task. Data in rows of DS0 DS0 DS1 DS1:
	 * row 0 the DOUTU's words (w0, 0 | 0, 0), row 1 (pa0, 0), row 2 (pa1, 0x100).
	 */
	d[0] = doutu0;
	d[4] = ta_pa0;
	d[5] = ta_actl0;
	d[8] = ta_pa1;
	d[9] = ta_actl;
	if (ta_dsym)	/* the same pairs in DS1, for a DOUTA that reads src2's pair */
		d[6] = ta_pa0, d[7] = ta_actl0, d[10] = ta_pa1, d[11] = ta_actl;
	n = 0;
	d[c + n++] = PE_MOVS(1, ta_dsym ? 1 : 0, 0, 1, 0, 0, PE_DOUTA);
	for (uint32_t i = 0; i < ta_reps; i++)
		d[c + n++] = PE_MOVS(2, ta_dsym ? 2 : 0, 0, 1, 0, 0, PE_DOUTA);
	d[c + n++] = PE_DOUTU_W(0, 2);
	d[c + n++] = PDS_HALT_WORD;
	ta_pds = bo(DRM_POWERVR_SGX_HEAP_PDS_VERTEX, 0x1000);
	rows = put_pds(&ta_pds, ta_pds.va, d, 3, n);
	pdsn = n;
	if (ta_pre) {	/* the empty update: DOUTU (row 0) the task at +0x200, HALT, at +0x100 */
		uint32_t e[16] = { 0 }, off = use_off + 0x200;

		e[0] = (10 + (off >> 23)) | ((off & 0x7fffff) >> 3) << 4;
		e[4] = PE_DOUTU_W(0, 2);
		e[5] = PDS_HALT_WORD;
		pre_rows = put_pds(&ta_pds, ta_pds.va + 0x100, e, 1, 2);
	}

	/* the VDM stream: the terminate's state program (vdm=1), then the stream's end */
	b = (uint32_t *)(ta_blk.cpu + 0x2000);
	vdm = ta_blk.va + 0x2000;
	ta_vdm_va = vdm;	/* the address the kernel's TA pass gives 0x0238 */
	n = 0;
	if (ta_vdm && ta_pre)
		b[n++] = 4u << 28 | (ta_pds.va + 0x100) >> 4, b[n++] = pre_rows << 26 | 0xe100;
	if (ta_vdm && ta_st3)	/* three type-4 entries naming the same program, index 2-4 in b13-15 */
		for (uint32_t i = 2; i <= 4; i++)
			b[n++] = 4u << 28 | (ta_pdsva ? ta_pdsva : ta_pds.va) >> 4,
			b[n++] = rows << 26 | (ta_tinfo & ~0xe000u) | i << 13;
	if (ta_vdm)
		b[n++] = ta_type << 28 | (ta_pdsva ? ta_pdsva : ta_pds.va) >> 4, b[n++] = rows << 26 | ta_tinfo;
	if (ta_wk) {	/* the working frame's shape (see ta_wk_pds()) */
		uint32_t p = ta_pds.va + 0x200, off = use_off + 0x200;
		uint32_t task = ((ta_temps + 3) >> 2) << 24 | (10 + (use_off >> 23)) | ((use_off & 0x7fffff) >> 3) << 4;

		ta_wk_pds(p, ta_pa0, 0, ta_pa1, 0x100, task);		/* the terminate */
		ta_wk_pds(p + 0x40, 0x800, 0, 0, 0x100, task);		/* the state update */
		ta_wk_pds(p + 0x80, 0, 0, 0, 0, (10 + (off >> 23)) | ((off & 0x7fffff) >> 3) << 4);	/* the empty one */
		n = 0;
		if (ta_draw)	/* the draw's state update and draw, ahead of the terminate frame */
			n += ta_draw_stream(b + n, use_off);
		if (ta_wk != 2) {	/* the empty update */
			b[n++] = 4u << 28 | (p + 0x80) >> 4;
			b[n++] = 0x0800e100;
		}
		if (ta_wk == 1)	/* three state updates, index 2-4 */
			for (uint32_t i = 2; i <= 4; i++)
				b[n++] = 4u << 28 | (p + 0x40) >> 4, b[n++] = 0x1a020201 | i << 13;
		b[n++] = 6u << 28 | p >> 4;
		b[n++] = 0x1a022201;
		b[n++] = 0xc0000000;
		printf("--ta wk: terminate 0x%08x", p);
		print_words((uint32_t *)(ta_pds.cpu + 0x200), 16);
		printf("--ta wk: state update 0x%08x", p + 0x40);
		print_words((uint32_t *)(ta_pds.cpu + 0x240), 16);
		printf("--ta wk: empty update 0x%08x", p + 0x80);
		print_words((uint32_t *)(ta_pds.cpu + 0x280), 6);
	}

	b[n++] = 0xc0000000;

	printf("--ta: region headers 0x%08x (0x021c), tail pointers 0x%08x (0x0220), VDM 0x%08x "
	       "(%u words), state page 0x%08x (0x062c), PB 0x%08x pages 0x%x-0x%x, free list 0x%08x, "
	       "PDS 0x%08x (%u data rows), task 0x%08x (DOUTU 0x%08x), request base 0x%08x\n",
	       ta_blk.va, ta_blk.va + 0x1000, vdm, n, ta_st.va, ta_pb.va, first, last, ta_fl.va,
	       ta_pds.va, rows, ta_use.va, doutu0, base);
	printf("--ta: stream");
	print_words(b, n);
	printf("--ta: PDS program");
	print_words((uint32_t *)ta_pds.cpu, rows * 4 + pdsn);
	if (ta_pre) {
		printf("--ta: empty update 0x%08x", ta_pds.va + 0x100);
		print_words((uint32_t *)(ta_pds.cpu + 0x100), pre_rows * 4 + 2);
	}
	printf("--ta: task");
	print_words((uint32_t *)ta_use.cpu, ta_task(t));

	if (ta_arr)
		printf("--ta arr: %u x %u tiles inside, region bound (pa1) 0x%08x, the first of %u "
		       "streams at 0x%08x (offset 0x%x)\n", ta_nx, ta_ny, ta_pa1, ta_nx * ta_ny,
		       ta_blk.va + 0x3800, ta_blk.va + 0x3800 - base);
	memcpy(ta_blk0, ta_blk.cpu, sizeof(ta_blk0));
	if (!ta_notA) {	/* the kernel runs the TA pass: the transfer's extensions carry its
				 * addresses, and the kernel owns the PB, the free list, the state
				 * page and the tail pointers (sgx544-a31.md, step 4b) */
		printf("--ta: the kernel runs it; VDM stream 0x%08x (%u words), region headers "
		       "0x%08x, tail pointers 0x%08x\n", vdm, n, ta_blk.va, ta_blk.va + 0x1000);
		free(s);
		return;
	}

	if (ta_reset)	/* SOFT_RESET TA b17 (K), pulsed as the SGX545's first kick does b2 */
		k = ta_ap(s, k, "0x0080,0x20000,0x0080,0,");
	k = ta_ap(s, k, "0x0618,0x%x,0x061c,0x%x,0x0648,0x%x,0x0638,0,0x0620,0x%x,0x0624,0x%x,"
		  "0x0628,0x%x,0x0614,0x100,0x0664,3,0x0684,1,0x10118,1,", ta_fl.va,
		  last << 16 | first, (last - 1) << 16, pages + 0x10, pages - 0x22,
		  (pages - 0x22) | 0x10000);
	if (ta_dpm >= 2)
		k = ta_ap(s, k, "0x0630,%u,0x062c,0x%x,", ta_slot, ta_st.va);
	if (ta_dpm >= 3)
		k = ta_ap(s, k, "0x0694,2,0x0698,2,0x1012c,0x240,");
	if (ta_otpm)
		k = ta_ap(s, k, "0x%04x,9,0x1012c,0x100000,", ta_otpm);
	k = ta_ap(s, k, "0x0c90,0x%x,0x0204,0,0x0208,0x1004004,0x020c,0x1004004,0x0210,0x1001,"
		  "0x0214,0x10,0x0218,0x1400000,0x021c,0x%x,0x0220,0x%x,0x0238,0x%x,0x023c,0xa2,"
		  "0x0240,0x358637bd,0x0244,0x358637bd,0x0248,0x3f03f,0x0250,0x88,0x0254,0xc0000000,"
		  "0x0258,0x100000,0x0274,0x10000,0x029c,1,", base, ta_blk.va, ta_blk.va + 0x1000,
		  vdm | ta_vdmlo);
	if (!ta_notA)	/* notA: no TA pass before the 3D, so no kick and no wait for the TA; the
			 * tiling set, the free list and the r3d hand-over below still go, as the 3D
			 * needs them */
		k = ta_ap(s, k, "0x%04x,1,0x1012c,0x%x,", ta_kick, ta_wait);
	k = ta_ap(s, k, "0x20008,1,0x24008,1,0x20118,1,0x2012c,1,"
		  "0x20200,32,0x20600,28,0x20700,16,");
	if (ta_3d) {
		/*
		 * The kernel writes the 3D's own registers for a render that names the region
		 * extension (pvrsgx_transfer_sgx544_setup()), so nothing else of the render's
		 * set-up is printed. a510= is the one override left: the array the core walks
		 * at 0x0510, which probe_xfer_regs writes after the kernel's.
		 */
		if (ta_a510)
			k = ta_ap(s, k, "0x0510,0x%x,", ta_a510 == 0 ? ta_blk.va :
				  ta_a510 == 1 ? ta_blk.va + 0x1000 : ta_a510);
	}
	if (k > 0)
		s[k - 1] = 0;
	printf("--ta: probe_xfer_regs=%s\n", s);
	free(s);
}

/* What the TA wrote: each area's words that differ from what was put there (0, or fill=1's). */
static void ta_area(const char *name, const struct buf *b, uint32_t off, uint32_t bytes)
{
	const volatile uint32_t *p = (const volatile uint32_t *)(b->cpu + off);
	const uint32_t *w0 = b == &ta_blk ? ta_blk0 + off / 4 : NULL;
	uint32_t want = ta_fill ? TA_FILL_WORD : 0, cnt = 0, lim = w0 ? 96 : 24;

	for (uint32_t i = 0; i < bytes / 4; i++)
		cnt += p[i] != (w0 ? w0[i] : want);
	printf("--ta %s 0x%08x: %u words written%s", name, b->va + off, cnt, cnt ? ":" : "\n");
	for (uint32_t i = 0, shown = 0; i < bytes / 4 && shown < lim; i++)
		if (p[i] != (w0 ? w0[i] : want)) {
			if (w0 && w0[i] != want)
				printf(" +0x%x 0x%08x (was 0x%08x)", 4 * i, p[i], w0[i]);
			else
				printf(" +0x%x 0x%08x", 4 * i, p[i]);
			shown++;
		}
	if (cnt)
		printf("%s\n", cnt > lim ? " ..." : "");
}

static void ta_report(void)
{
	const volatile uint32_t *fl = (const volatile uint32_t *)ta_fl.cpu;
	uint32_t first = (ta_pb.va - (X.bg & 0xfff00000u)) >> 12, moved = 0;

	ta_area("region headers", &ta_blk, 0, 0x1000);
	ta_area("tail pointers", &ta_blk, 0x1000, 0x1000);
	ta_area("state page", &ta_st, 0, 0x1000);
	if (ta_mark || ta_mark2) {
		const volatile uint32_t *m = (const volatile uint32_t *)(ta_blk.cpu + 0x3000);

		printf("--ta mark 0x%08x: 0x%08x (%s), pa0 0x%08x, pa1 0x%08x, pa2 0x%08x, pa3 0x%08x\n",
		       ta_mark_addr, m[0], m[0] == TA_MARK_WORD ? "the task ran" : "no marker", m[0x10],
		       m[0x20], m[0x30], m[0x40]);
		if (ta_mark2)
			printf("--ta mark2: after emit.t3 0x%08x (0xe2e2e2e2 if reached; only with emit=3), "
			       "after the last emit 0x%08x (0xe3e3e3e3; only with tail=1)\n", m[0x80], m[0x90]);
		ta_area("marks page", &ta_blk, 0x3000, 0x400);
	}
	ta_area("PB first 16 pages", &ta_pb, 0, 0x10000);
	for (uint32_t i = first; i < first + 0x222; i++) {
		uint32_t want = (i == first ? 0xffffu : i - 1) << 16 | (i == first + 0x221 ? 0xffffu : i + 1);

		if (fl[i] != want && moved++ < 8)
			printf("--ta free list page 0x%x: 0x%08x\n", i, fl[i]);
	}
	printf("--ta free list: %u entries changed\n", moved);
}

/*
 * The core's words for sgxtex: an SGX530 (core id 0x0112) has 8-word PDS data,
 * 16-pixel-wide tiles, and the DOUTU form and code window DEV_QUERY reports.
 */
static void set_core(const struct drm_powervr_sgx_heap *use)
{
	struct drm_powervr_sgx_dev_query_gpu_info gi = {};
	struct drm_powervr_sgx_dev_query_limits lim = {};
	struct drm_powervr_sgx_ioctl_dev_query_args q = {
		.type = DRM_POWERVR_SGX_DEV_QUERY_GPU_INFO_GET, .size = sizeof(gi), .pointer = (uintptr_t)&gi,
	};
	struct sgxtex_core c = {
		.pds_base = (uint32_t)heap_base[DRM_POWERVR_SGX_HEAP_PDS_PIXEL],
		.use_base = (uint32_t)heap_base[DRM_POWERVR_SGX_HEAP_USSE_PIXEL],
		.use_window_log2 = use->usse_window_log2, .tile_w_log2 = 5,
	};
	int e;

	if ((e = xioctl(DRM_IOCTL_POWERVR_SGX_DEV_QUERY, &q)))
		die("DEV_QUERY gpu info", e);
	q = (struct drm_powervr_sgx_ioctl_dev_query_args){
		.type = DRM_POWERVR_SGX_DEV_QUERY_LIMITS_GET, .size = sizeof(lim), .pointer = (uintptr_t)&lim,
	};
	if ((e = xioctl(DRM_IOCTL_POWERVR_SGX_DEV_QUERY, &q)))
		die("DEV_QUERY limits", e);
	c.doutu_offset_bytes = !!(lim.caps & DRM_POWERVR_SGX_CAP_DOUTU_OFFSET_BYTES);
	if (FIELD_GET(CORE_ID_CORE_MASK, gi.core_id) == CORE_ID_SGX530_TEXT) {
		c.pds_8word = 1;
		c.tile_w_log2 = 4;
		c.sgx530 = 1;
	}
	/* SGX544: 8-word PDS data (K); the tile width is open: 16 unless -l says */
	if (FIELD_GET(CORE_ID_CORE_MASK, gi.core_id) == CORE_ID_SGX544_TEXT) {
		c.pds_8word = !pds2_mode;
		c.tile_w_log2 = 4;
		c.usse2 = 1;
		/* full addresses, no rows (C, docs/porting/cores/sgx544-a31.md "First transfers") */
		c.bg_pds_full = 1;
		c.bg_rows_shift = bg_rows_shift;
		/* -r n,sec,pri and -b: forms to test */
		c.bg_rows_set = bg_rows_set;
		memcpy(c.bg_rows, bg_rows, sizeof(bg_rows));
		c.bg_pctl = cand & CAND_pctl_flag ? cand_pctl : 0;
		c.bg_object = !!(cand & CAND_obj_flag);
	}
	if (tile_log2_set)
		c.tile_w_log2 = tile_log2;
	c.pe_tile535 = pe_tile535;
	memcpy(c.pe_tile, pe_tile, sizeof(pe_tile));
	c.pe_ptoff_mask = ptoff_mask;
	c.pe_ptoff_eot = ptoff_eot;
	c.pe_eot_w0_or = eot_w0_or;
	if (verbose)
		printf("core id 0x%08x: PDS %s, code window 2^%u, DOUTU offset in %s, tiles %u wide%s\n",
		       gi.core_id, c.pds_8word ? "8-word" : "2-dword", c.use_window_log2,
		       c.doutu_offset_bytes ? "bytes" : "instructions", 1u << c.tile_w_log2,
		       c.usse2 ? (no_end_word ? ", USSE2, nop [end] alone" : ", USSE2, fa440700 before nop [end]") :
				 "");
	core_cfg = c;
	sgxtex_set_core(&c);
}

/* i=v,... into p (i below limit); 0, or -1 for a malformed list */
static int parse_pokes(char *arg, struct poke *p, int *n, uint32_t limit)
{
	for (char *t = strtok(arg, ","); t; t = strtok(NULL, ",")) {
		char *eq;
		uint32_t i = strtoul(t, &eq, 0);

		if (*eq != '=' || i >= limit || *n >= MAX_POKES)
			return -1;
		p[*n].i = i;
		p[(*n)++].v = strtoul(eq + 1, NULL, 0);
	}
	return 0;
}

/* -b name[=v],...: the CAND_* bits; 0, or -1 for a name not known */
static int parse_cand(char *arg)
{
	for (char *t = strtok(arg, ","); t; t = strtok(NULL, ",")) {
		char *eq = strchr(t, '=');
		unsigned int k;

		if (eq)
			*eq++ = 0;
		if (!strcmp(t, "all")) {
			cand |= (1u << (sizeof(cand_names) / sizeof(cand_names[0]))) - 1;
			continue;
		}
		for (k = 0; k < sizeof(cand_names) / sizeof(cand_names[0]); k++)
			if (!strcmp(t, cand_names[k]))
				break;
		if (k == sizeof(cand_names) / sizeof(cand_names[0]))
			return -1;
		cand |= 1u << k;
		if (eq && (1u << k) == CAND_pctl_flag)
			cand_pctl = strtoul(eq, NULL, 0);
		else if (eq && (1u << k) == CAND_pri_flag)
			cand_pri_w4 = strtoul(eq, NULL, 0);
		else if (eq)
			return -1;
	}
	return 0;
}

/* --pe3 key=value,...: 0, or -1 for a key not known */
static int parse_pe3(char *arg)
{
	for (char *t = strtok(arg, ","); t; t = strtok(NULL, ",")) {
		char *v = strchr(t, '=');
		uint32_t x;

		if (!v)
			return -1;
		*v++ = 0;
		x = strtoul(v, NULL, 0);
		if (!strcmp(t, "force"))
			pe3c.force = *v == 'a' || *v == 'b' || *v == 'c' ? *v : 0;
		else if (!strcmp(t, "cc0") || !strcmp(t, "cc1"))
			pe3c.cc[t[2] - '0'] = x & 7;
		else if (!strcmp(t, "inv0") || !strcmp(t, "inv1"))
			pe3c.inv[t[3] - '0'] = !!x;
		else if (!strcmp(t, "tb"))
			pe3c.tb = x;
		else if (!strcmp(t, "w1a") || !strcmp(t, "w1b"))
			pe3c.w1[t[2] - 'a'] = x, pe3c.w1_task[t[2] - 'a'] = !strcmp(v, "task");
		else if (!strcmp(t, "w2a") || !strcmp(t, "w2b"))
			pe3c.w2[t[2] - 'a'] = x, pe3c.w2_task[t[2] - 'a'] = !strcmp(v, "task");
		else if (!strcmp(t, "s1"))
			pe3c.probe_s1 = (int)x, pe3c.probe_s2 = -1;
		else if (!strcmp(t, "s2"))
			pe3c.probe_s2 = (int)x, pe3c.probe_s1 = -1;
		else if (!strcmp(t, "fill"))
			pe3c.fill = x & 0xfff;
		else if (!strcmp(t, "m"))
			pe3c.m = x;
		else if (!strcmp(t, "c") && !strcmp(v, "task"))
			pe3c.c_task = 1;
		else if (!strcmp(t, "c"))
			pe3c.c = x, pe3c.c_task = 0;
		else if (!strcmp(t, "w2c"))
			pe3c.w2c = x;
		else if (!strcmp(t, "douta"))
			pe3c.douta = x & 3;
		else if (!strcmp(t, "dump"))
			pe3c.dump = !!x;
		else if (t[0] == 'r' && t[1] >= '0' && t[1] <= '5' && t[2] >= 'a' && t[2] <= 'c' && !t[3]) {
			int i = t[1] - '0', j = t[2] - 'a';

			pe3c.rk[j][i] = *v == 's' ? 2 : *v == 'e' ? 3 : *v == 'x' ? 4 : *v == 'p' ? 5 : 1;
			pe3c.rkv[j][i] = x;
		} else if (!strcmp(t, "c2"))
			pe3c.c2 = !!x;
		else if (!strcmp(t, "count"))
			pe3c.count = !!x;
		else if (!strcmp(t, "temps"))
			pe3c.temps = x;
		else if (!strcmp(t, "r4a") || !strcmp(t, "r4b") || !strcmp(t, "r4c"))
			pe3c.r4[t[2] - 'a'] = x;
		else if (!strcmp(t, "emit"))
			pe3c.emit = x & 7;
		else if (!strcmp(t, "seq"))
			pe3c.seq = !!x;
		else if (!strcmp(t, "ain0"))
			pe3c.ain0 = !!x;
		else if (!strcmp(t, "bare"))
			pe3c.bare = !!x;
		else if (!strcmp(t, "emit2"))
			pe3c.emit2 = !!x;
		else if (!strcmp(t, "cin"))
			pe3c.cin = x & 3;
		else if (!strcmp(t, "shl") || !strcmp(t, "shr"))
			pe3c.sh = t[2] == 'l' ? (int)(x & 31) : -(int)(x & 31);
		else if ((!strncmp(t, "lo", 2) || !strncmp(t, "hi", 2) || !strncmp(t, "nr", 2)) &&
			 t[2] >= 'a' && t[2] <= 'c' && !t[3])	/* task t's emit words, limm count */
			(t[0] == 'l' ? pe3c.tlo : t[0] == 'h' ? pe3c.thi : pe3c.nr)[t[2] - 'a'] = x;
		else if (!strcmp(t, "lo") || !strcmp(t, "hi"))	/* the emit's two words (--eot lo, hi) */
			eot_hw_set[t[0] == 'h'] = 1, eot_hw[t[0] == 'h'] = x;
		else
			return -1;
	}
	return 0;
}

/*
 * --copy (SGX544; the default there when no other mode is given): the copy that completes.
 * --tex's sampled source, and the pixel-event program copy_program() builds. Data (2-dword
 * rows): words 0 and 4 the end-of-tile task (A), word 2 the end-of-render task (B), words
 * 6-11 the in0 path's constants. Code, from its first word:
 *   0  not cc3: to 3
 *   1  DOUTU A: src1 row 0, src2 field 32 (the input registers), selects (0, 0, 3, 0)
 *   2  halt
 *   3  cc4: to 6
 *   4  DOUTU B: src1 row 1, selects (0, 0, 3, 0)
 *   5  halt
 *   6  the in0 path: the in1 b8 test into p0; word 1 = (in0 & word 7) | word 10; if p0 the
 *      task word (data word 0) to the temporaries; DOUTU from the temporaries (row 24); halt
 * The end-of-tile DOUTU must take src2 from the input registers, or the PBE holds after its
 * first strip; the first branch and the in0 path's conditional move give core 0 its end of
 * render. A: r0 EOT_R0_COPY (the copy's layout bits with the channel order the render uses),
 * r1 the destination, r2 0x1f, r3 0, r4 0x22000000 (a 16-row strip), r5 the extents, emit
 * 0x01200082 0xfb240000. B: r0 = r1 = 0, emit 0x81200000 0xfb260000. --pe3 and --pe-raw keys
 * given after --copy override these.
 */
#define PE_CMOV(s1, s2, dst) (0x10000000u | (s1) << 16 | (s2) << 9 | (dst))	/* if p0: dst = s1 */
#define COPY_A 0xa0a0a0a0u	/* stand-ins for the tasks' DOUTU words 0 */
#define COPY_B 0xb0b0b0b0u
static const uint32_t copy_words[] = {
	COPY_A, 0, COPY_B, 0, COPY_A, 0, 0x00020000, 0xfffeffff, 0x00000100, 0x00030000, 0x00020000, 0,
	PE_BRA(3, 1, 3),
	PE_MOVS(0, 32, 0, 0, 3, 0, PE_DOUTU),
	PDS_HALT_WORD,
	PE_BRA(4, 0, 6),
	PE_MOVS(1, 0, 0, 0, 3, 0, PE_DOUTU),
	PDS_HALT_WORD,
	PE_ALU(0xc, 1, 0x08, 0x41, 0x30),	/* word 8 with in1 */
	PE_ALU(0x8, 0, 0x60, 0, 0),		/* the test: p0 */
	PE_ALU(0xc, 1, 0x80, 3, 0x30),		/* in0 & word 7 */
	PE_ALU(0xc, 0, 0x60, 4, 0x30),		/* | word 10 */
	PE_CMOV(0, 5, 0x60),			/* if p0: the task word */
	PE_MOVS(24, 0, 1, 1, 2, 0, PE_DOUTU),
	PDS_HALT_WORD,
};
/* The copy's two tasks' keys; %08x is task A's r0, EOT_R0_COPY from copy_defaults(). */
#define COPY_TASKS_MAX 192
#define COPY_TASKS_KEYS \
	"bare=1,r0a=0x%08x,r1a=s,r2a=0x1f,r3a=0,r4a=0x22000000,r5a=e,nra=6," \
	"loa=0x01200082,hia=0xfb240000,r0b=0,r1b=0,nrb=2,lob=0x81200000,hib=0xfb260000"
static void parse_pe_raw(char *arg)
{
	pe3 = 1;
	pe3c.raw_n = 0;
	for (char *t = strtok(arg, ","); t && pe3c.raw_n < 40; t = strtok(NULL, ",")) {
		pe3c.raw_tok[pe3c.raw_n] = *t == 'A' ? 1 : *t == 'B' ? 2 : *t == 'C' ? 3 : 0;
		pe3c.raw[pe3c.raw_n++] = strtoul(t, NULL, 16);
	}
}

static void copy_defaults(void)
{
	char buf[COPY_TASKS_MAX];

	copy_mode = tex_mode = pe3 = 1;
	pe3c.raw_n = 0;
	for (unsigned i = 0; i < sizeof(copy_words) / sizeof(copy_words[0]); i++) {
		uint32_t w = copy_words[i];

		pe3c.raw_tok[i] = i < 12 && w == COPY_A ? 1 : i < 12 && w == COPY_B ? 2 : 0;
		pe3c.raw[i] = pe3c.raw_tok[i] ? 0 : w;
		pe3c.raw_n++;
	}
	/* Task A's r0 carries the channel order the render uses, so the copy writes it as it is. */
	snprintf(buf, sizeof(buf), COPY_TASKS_KEYS, EOT_R0_COPY);
	parse_pe3(buf);
}

/* --tex, --copy: the copy's want is the source texel */
static uint32_t tex_texel(uint32_t x, uint32_t y)
{
	(void)x, (void)y;
	return tex_col;
}

/*
 * A primary PDS program's DOUTU word 0, read back to the code address it launches: the slot
 * field (b4-21, the code window's offset >> 3, or the offset in bytes), then the window (b0-3,
 * 2^use_window_log2 bytes).
 */
static uint32_t pds_launch(uint32_t w0)
{
	uint32_t in = w0 >> 4 & (1u << core_cfg.use_window_log2) - 1, off = (w0 >> 16 & 0xff) << 3;

	return core_cfg.doutu_offset_bytes ? off | (in & ~7u) : off | in;
}

/* Buffer b's words at va (a program, or the task a DOUTU launches): its CPU copy, or NULL. */
static const uint32_t *words_at(const struct buf *b, uint32_t va)
{
	return b->cpu && va >= b->va && va < b->va + b->size ? (const uint32_t *)b->cpu + (va - b->va) / 4 : NULL;
}

/*
 * The words the jobs run, read from the CPU copies of the buffers: the primary PDS program's
 * DOUTU word 0 and the task at the address it launches, each a word the job names as it runs.
 */
static void probe_check(void)
{
	const volatile uint32_t *w0 = (const volatile uint32_t *)pdsp.cpu, *w1 = (const volatile uint32_t *)pdse.cpu;
	uint32_t use = (uint32_t)heap_base[DRM_POWERVR_SGX_HEAP_USSE_PIXEL] + pds_launch(*w0);
	uint32_t copy_w0 = sgxtex_doutu(X.copy_use, 0);
	uint32_t cuse = (uint32_t)heap_base[DRM_POWERVR_SGX_HEAP_USSE_PIXEL] + pds_launch(copy_w0);
	const uint32_t *task = words_at(&usse, use), *ctask = words_at(&usse, cuse);
	const char *task_state = use >= probec.va && use < probec.va + probec.size ? "the probe's code" :
				 use >= usse.va && use < usse.va + usse.size ? "programs()'s code" : "no buffer's";
	const char *copy_state = cuse >= probec.va && cuse < probec.va + probec.size ? "the probe's code" :
				 cuse >= usse.va && cuse < usse.va + usse.size ? "programs()'s code" : "no buffer's";

	__sync_synchronize();
	printf("--probe: its code at 0x%08x (its first word 0x%08x); the clear round's program at 0x%08x, DOUTU "
	       "0x%08x, the task at 0x%08x (first word 0x%08x, %s: %s the probe's first)\n", probec.va,
	       *(const volatile uint32_t *)probec.cpu, X.pds_primary, *w0, use, task ? task[0] : 0, task_state,
	       task && task[0] == probe_prog[0] ? "is" : "is NOT");
	if (copy_mode)	/* --copy: the copy round's program, as submit() wrote it */
		printf("--probe: the copy's program at 0x%08x, DOUTU 0x%08x, the task at 0x%08x (first word 0x%08x, %s: %s "
		       "the probe's first)\n", X.pds_primary_copy, *w1, cuse, ctask ? ctask[0] : 0, copy_state,
		       ctask && ctask[0] == probe_prog[0] ? "is" : "is NOT");
}

/* --tex, --copy: which channel order the destination holds, against the source texel */
static void tex_order(const struct buf *b, uint32_t n)
{
	const uint32_t *p = (const uint32_t *)b->cpu;
	uint32_t s = tex_col, rb = (s & 0xff00ff00) | (s & 0xff) << 16 | (s >> 16 & 0xff);
	uint32_t rot = s >> 8 | s << 24, k[4] = {};

	for (uint32_t i = 0; i < n; i++)
		k[p[i] == s ? 0 : p[i] == rb ? 1 : p[i] == rot ? 2 : 3]++;
	printf("--tex order: %u as the source %08x, %u R/B swapped %08x, %u rotated %08x, %u other\n",
	       k[0], s, k[1], rb, k[2], rot, k[3]);
}

/* --each: back to the base settings, then round r's keys (0, or -1 for a key not known) */
static int each_apply(unsigned r)
{
	char buf[512];

	pe3c = pe3_base;
	memcpy(eot_hw_set, eot_hw_set_base, sizeof(eot_hw_set));
	memcpy(eot_hw, eot_hw_base, sizeof(eot_hw));
	snprintf(buf, sizeof(buf), "%s", each_spec[r % each_n]);
	return *buf ? parse_pe3(buf) : 0;
}

/* --eot r0=..,..,r5=..,lo=..,hi=..: 0, or -1 for a key not known */
static int parse_eot(char *arg)
{
	for (char *t = strtok(arg, ","); t; t = strtok(NULL, ",")) {
		char *v = strchr(t, '=');

		if (!v)
			return -1;
		*v++ = 0;
		if (t[0] == 'r' && t[1] >= '0' && t[1] <= '5' && !t[2]) {
			eot_r_set[t[1] - '0'] = 1;
			eot_r_val[t[1] - '0'] = strtoul(v, NULL, 0);
		} else if (!strcmp(t, "lo") || !strcmp(t, "hi")) {
			eot_hw_set[t[0] == 'h'] = 1;
			eot_hw[t[0] == 'h'] = strtoul(v, NULL, 0);
		} else {
			return -1;
		}
	}
	return 0;
}

/* --pe3's reports, from each task's area of pe3b */
static void pe3_report(void)
{
	if (pe3c.bare) {
		printf("--pe3 bare: no task report (the destination, b18 and done tell)\n");
		return;
	}
	if (pe3c.seq) {
		const volatile uint32_t *g = (const volatile uint32_t *)(pe3b.cpu + 0xc00);

		printf("--pe3 run order (%u):", g[3]);
		for (uint32_t i = 0; i < g[3] && i < 100; i++)
			printf(" %c", g[4 + 2 * i] == PE3_MARK(0) ? 'A' : g[4 + 2 * i] == PE3_MARK(1) ? 'B' :
			       g[4 + 2 * i] == PE3_MARK(2) ? 'C' : '?');
		printf("\n");
	}
	for (int k = 0; k < 3; k++) {
		const volatile uint32_t *p = (const volatile uint32_t *)(pe3b.cpu + 0x1000 * k);
		uint32_t cnt = p[3];

		printf("--pe3 task %c: %s (0x%08x), count %u", 'A' + k,
		       p[0] == PE3_MARK(k) ? "ran" : "no marker", p[0], cnt);
		if (pe3c.dump)
			printf(", at entry r0-r3 %08x %08x %08x %08x pa0-pa3 %08x %08x %08x %08x",
			       p[0x200], p[0x201], p[0x202], p[0x203], p[0x204], p[0x205], p[0x206], p[0x207]);
		if (pe3c.douta && !pe3c.dump) {
			printf(", last pa0 %08x pa1 %08x; log (pa0 pa1):", p[1], p[2]);
			for (uint32_t i = 0; i < cnt && i < 64; i++)
				printf(" %08x/%08x", p[4 + 2 * i], p[5 + 2 * i]);
		}
		printf("\n");
	}
}

/* The powervr_sgx render node, found by driver name: a rebind can give it a new minor. */
static int open_render_node(void)
{
	DIR *dir = opendir("/dev/dri");
	struct dirent *e;
	int fd = -1;

	if (!dir)
		return -1;
	while (fd < 0 && (e = readdir(dir))) {
		char path[300], name[16] = "";
		struct drm_version v = { .name_len = sizeof(name) - 1, .name = name };

		if (strncmp(e->d_name, "renderD", 7))
			continue;
		snprintf(path, sizeof(path), "/dev/dri/%s", e->d_name);
		fd = open(path, O_RDWR | O_CLOEXEC);
		if (fd >= 0 && (ioctl(fd, DRM_IOCTL_VERSION, &v) || strcmp(name, "powervr_sgx"))) {
			close(fd);
			fd = -1;
		}
	}
	closedir(dir);
	if (fd < 0)
		errno = ENOENT;
	return fd;
}

int main(int argc, char **argv)
{
	struct drm_powervr_sgx_heap h[DRM_POWERVR_SGX_HEAP_COUNT];
	struct drm_powervr_sgx_dev_query_heap_info info = {
		.heaps = { .stride = sizeof(h[0]), .count = DRM_POWERVR_SGX_HEAP_COUNT, .array = (uintptr_t)h },
	};
	struct drm_powervr_sgx_ioctl_dev_query_args q = {
		.type = DRM_POWERVR_SGX_DEV_QUERY_HEAP_INFO_GET, .size = sizeof(info), .pointer = (uintptr_t)&info,
	};
	struct drm_powervr_sgx_ioctl_create_vm_context_args cv = {};
	struct drm_powervr_sgx_ioctl_create_context_args cc = { .type = DRM_POWERVR_SGX_CTX_TYPE_TRANSFER };
	struct drm_syncobj_create sc = {};
	struct buf src, sb, tw, lin, mip;
	struct sgxtex_surface s_src = { 0, 64, 64, 64, SGXTEX_LAYOUT_STRIDED, SGXTEX_FMT_BGRA8888,
					SGXPBE_FMT_BGRA8888 };
	struct sgxtex_surface s_copy = s_src, s_tw = s_src, s_lin = s_src, s_mip = s_src, s_clr;
	unsigned rounds = 1;
	int opt, e, bad = 0, two = 0, clear_only = 0, copy_only = 0;
	uint32_t pad = 0;
	int r_given = 0;

	static const char *opts =
		"35::6::7::vn:T2cCp:EB:w:ZKS:P:X:t:QV:W:O:A:a:1:GDg:R:k:M:jYU:HI:J:F:o:Ly:q:x:zu:e:h:i:l:Nr:s:b:f:d:m:";

	static const struct option lopts[] = {
		{ "pe3", optional_argument, NULL, 0x100 },
		{ "eot", required_argument, NULL, 0x101 },
		{ "pix", optional_argument, NULL, 0x102 },
		{ "pe-raw", required_argument, NULL, 0x103 },
		{ "each", required_argument, NULL, 0x104 },
		{ "fill", required_argument, NULL, 0x105 },
		{ "tex", optional_argument, NULL, 0x106 },
		{ "rgn", optional_argument, NULL, 0x107 },
		{ "ta", optional_argument, NULL, 0x108 },
		{ "pds2", no_argument, NULL, 0x109 },
		{ "pds8", no_argument, NULL, 0x10a },
		{ "dsel-old", no_argument, NULL, 0x10b },
		{ "copy", no_argument, NULL, 0x10c },
		{ "probe", required_argument, NULL, 0x10d },
		{ "probe-dump", no_argument, NULL, 0x10e },
		{ "dst-tex", no_argument, NULL, 0x10f },
		{ "sec-probe", required_argument, NULL, 0x110 },
		{ "probe-page-sa", required_argument, NULL, 0x111 },
		{ "probe-reps", required_argument, NULL, 0x112 },
		{ "probe-target", required_argument, NULL, 0x113 },
		{ "probe-times", required_argument, NULL, 0x114 },
		{ "probe-page-reg", required_argument, NULL, 0x115 },
		{ "probe-page-keep", no_argument, NULL, 0x116 },
		{ "probe-page-reg2", required_argument, NULL, 0x117 },
		{ "probe-dump-file", required_argument, NULL, 0x118 },
		{ "probe-page-align", required_argument, NULL, 0x119 },
		{ "probe-doutu-units", required_argument, NULL, 0x11a },
		{ 0 },
	};

	while ((opt = getopt_long(argc, argv, opts, lopts, NULL)) != -1) {
		switch (opt) {
		case 0x100:
			pe3 = 1;
			if (optarg && parse_pe3(optarg)) {
				fprintf(stderr, "powervr_sgx_blit: --pe3 takes force=a|b|c, cc0, cc1, inv0, inv1, tb, "
						"w1a, w2a, w1b, w2b (each =task too), m, c (or c=task), w2c, douta, c2, s1, s2, fill, count, temps, "
						"r4a, r4b, r4c, r<i><t>, lo<t>, hi<t>, nr<t>, emit, emit2, seq, ain0, bare, dump, shl, shr, lo, hi\n");
				return 2;
			}
			break;
		case 0x101:
			if (parse_eot(optarg)) {
				fprintf(stderr, "powervr_sgx_blit: --eot takes r0..r5, lo, hi\n");
				return 2;
			}
			break;
		case 0x103:	/* --pe-raw: hex words, or A, B, C for the tasks' words 0; implies --pe3 */
			parse_pe_raw(optarg);
			break;
		case 0x10c: copy_defaults(); break;
		case 0x10d: {	/* --probe=FILE[,init=FILE2] */
			char *in = strstr(optarg, ",init=");

			probe_file = optarg;
			if (in)
				*in = 0, probe_init_file = in + strlen(",init=");
			if (!*probe_file || strchr(probe_file, ',') || (in && (!*probe_init_file ||
									       strchr(probe_init_file, ','))))
				return fprintf(stderr, "powervr_sgx_blit: --probe takes FILE or FILE,init=FILE2\n"), 2;
			break;
		}
		case 0x10e: probe_dump = 1; break;
		case 0x10f: dst_heap = DRM_POWERVR_SGX_HEAP_TEXTURE; break;
		case 0x110:	/* --sec-probe=FILE */
			sec_probe_file = optarg;
			if (sec_probe_load())
				return 2;
			break;
		case 0x111:	/* --probe-page-sa=N */
			probe_page_sa = (int)strtoul(optarg, NULL, 0);
			if (probe_page_sa > (int)PROBE_SA_MAX) {
				fprintf(stderr, "powervr_sgx_blit: --probe-page-sa takes sa0-sa%u\n", PROBE_SA_MAX);
				return 2;
			}
			break;
		case 0x112:	/* --probe-reps=N */
			probe_reps = (unsigned)strtoul(optarg, NULL, 0);
			if (!probe_reps || probe_reps > PROBE_REPS_MAX) {
				fprintf(stderr, "powervr_sgx_blit: --probe-reps takes 1-%u\n", PROBE_REPS_MAX);
				return 2;
			}
			break;
		case 0x113:	/* --probe-target=W, checked against the mode after the options */
			probe_target_px = (uint32_t)strtoul(optarg, NULL, 0);
			break;
		case 0x114: probe_times_file = optarg; break;
		case 0x116: probe_page_keep = 1; break;
		case 0x118: probe_dump_file = optarg; break;
		case 0x11a:	/* --probe-doutu-units=N */
			probe_doutu_units = (uint32_t)strtoul(optarg, NULL, 0);
			if (probe_doutu_units > FIELD_GET(DOUTU_W0_UNITS_MASK, DOUTU_W0_UNITS_MASK)) {
				fprintf(stderr, "powervr_sgx_blit: --probe-doutu-units takes 0-%u\n",
					(unsigned)FIELD_GET(DOUTU_W0_UNITS_MASK, DOUTU_W0_UNITS_MASK));
				return 2;
			}
			probe_doutu_units_set = 1;
			break;
		case 0x119:	/* --probe-page-align=BYTES */
			probe_page_align_bytes = (uint32_t)strtoul(optarg, NULL, 0);
			if (probe_page_align_bytes & (probe_page_align_bytes - 1) ||
			    probe_page_align_bytes > PROBE_PAGE_BYTES / 2) {
				fprintf(stderr, "powervr_sgx_blit: --probe-page-align takes a power of two up to 0x%x\n",
					PROBE_PAGE_BYTES / 2);
				return 2;
			}
			break;
		case 0x117: {	/* --probe-page-reg2=M:OFF */
			char *e;

			probe_page_reg2 = (int)strtoul(optarg, &e, 0);
			probe_page_reg2_off_bytes = *e == ':' ? (uint32_t)strtoul(e + 1, &e, 0) : 0;
			if (*e || probe_page_reg2 > (int)PROBE_PAGE_REG_MAX || probe_page_reg2_off_bytes >= PROBE_PAGE_BYTES) {
				fprintf(stderr, "powervr_sgx_blit: --probe-page-reg2 takes M:OFF, r0-r%u, OFF below 0x%x\n",
					PROBE_PAGE_REG_MAX, PROBE_PAGE_BYTES);
				return 2;
			}
			break;
		}
		case 0x115:	/* --probe-page-reg=N */
			probe_page_reg = (int)strtoul(optarg, NULL, 0);
			if (probe_page_reg > (int)PROBE_PAGE_REG_MAX) {
				fprintf(stderr, "powervr_sgx_blit: --probe-page-reg takes r0-r%u\n", PROBE_PAGE_REG_MAX);
				return 2;
			}
			break;
		case 0x104:	/* --each=keys/keys/...: round r takes keys r (mod their number) */
			pe3 = 1;
			for (char *t = optarg, *e2; t && each_n < 64; t = e2 ? e2 + 1 : NULL) {
				e2 = strchr(t, '/');
				if (e2)
					*e2 = 0;
				each_spec[each_n++] = strdup(t);
			}
			break;
		case 0x105: dst_fill = (uint32_t)strtoul(optarg, NULL, 0); break;
		case 0x106:
			tex_mode = 1;
			if (optarg && parse_tex(optarg)) {
				fprintf(stderr, "powervr_sgx_blit: --tex takes col, rb, dw, w0..w23, c0..c7\n");
				return 2;
			}
			break;
		case 0x107:
			rgn_mode = 1;
			if (optarg && parse_rgn(optarg)) {
				fprintf(stderr, "powervr_sgx_blit: --rgn takes n, w1, last\n");
				return 2;
			}
			break;
		case 0x108:
			ta_mode = 1;
			if (optarg && parse_ta(optarg)) {
				fprintf(stderr, "powervr_sgx_blit: --ta takes vdm, pa0, pa1, reps, kick, wait, r3d, fill, vdmlo, reset, otpm, emit, type, a510, temps, dpm, slot, mark, pdsva, lim, tgt, tail, mark2, pre, dsym, tinfo, st3, actl0, actl, wk, notA, tp\n");
				return 2;
			}
			break;
		case 0x102: pix_mode = optarg ? (int)strtoul(optarg, NULL, 0) & 63 : 0; break;
		case 0x109: pds2_mode = 1; break;
		case 0x10a: pds2_mode = 0; break;
		case 0x10b: dsel_old = 1; break;
		case 'v': verbose = 1; break;
		case 'T': src_heap = DRM_POWERVR_SGX_HEAP_TEXTURE; break;
		case 'n': rounds = (unsigned)strtoul(optarg, NULL, 0); break;
		case '2': two = 1; break;
		case 'c': clear_only = 1; break;
		case 'C': copy_only = 1; break;
		case 'E': eot_nop++; break;
		case 'Z': event_at_0 = 1; break;
		case 'S': /* (bring-up) the clear shader as hex words, low word first, or @file of them (whitespace-separated) */
			clear_words = 0;
			clear_user = 1;
			clear_s = 1;
			if (*optarg == '@') {
				FILE *f = fopen(optarg + 1, "r");
				unsigned int v;

				if (!f)
					die("clear shader file", -errno);
				while (clear_words < 4096 && fscanf(f, " %x", &v) == 1)
					clear_shader[clear_words++] = v;
				fclose(f);
				break;
			}
			for (char *t = strtok(optarg, ","); t && clear_words < 16; t = strtok(NULL, ","))
				clear_shader[clear_words++] = (uint32_t)strtoul(t, NULL, 16);
			break;
		case 'a': clear_bo_off = (uint32_t)strtoul(optarg, NULL, 0) & 0xff8; break;
		case '3': pds_alias = 1; break;
		case '7':
			pe_in0 = 1;
			if (optarg) {
				char *t = strtok(optarg, ",");

				pe_in0_m = strtoul(t, NULL, 0);
				t = strtok(NULL, ",");
				if (t)
					pe_in0_c = strtoul(t, NULL, 0);
			}
			break;
		case '6':
			eot_mark = eot_emit = 1;
			eot_mark_mode = optarg ? (int)strtoul(optarg, NULL, 0) : 0;
			break;
		case '5':
			eot_emit = 1;
			if (optarg) {
				char *t = strtok(optarg, ",");

				if (t && *t == 's')
					eot_emit_r3_dst = 1;
				else if (t)
					eot_emit_r3 = strtoul(t, NULL, 0);
				t = strtok(NULL, ",");
				if (t)
					eot_emit_r4 = strtoul(t, NULL, 0);
				t = strtok(NULL, ",");
				if (t)
					eot_emit_r5_zero = !strtoul(t, NULL, 0);
			}
			break;
		case 'A': clear_off = (uint32_t)strtoul(optarg, NULL, 0) & 0x1f8; break;
		case '1': clear_w1 = (uint32_t)strtoul(optarg, NULL, 0); clear_w1_set = 1; break;
		case 'W': clear_w2 = (uint32_t)strtoul(optarg, NULL, 0); break;
		case 'O': clear_w0_or = (uint32_t)strtoul(optarg, NULL, 0); break;
		case 'V':
			event_simple = 1;
			event_w1 = (uint32_t)strtoul(optarg, NULL, 0);
			break;
		case 'Q': pbe_ptr = 1; break;
		case 'G': pe_tile535 = 1; break;
		case 'L': hpb_all_tiles = 1; break;
		case 'z': obj_dummy_tex = 1; break;
		case 'h':
			eot_npre = 0;
			for (char *t = strtok(optarg, ","); t && eot_npre < 16;
			     t = strtok(NULL, ","))
				eot_pre[eot_npre++] = strtoul(t, NULL, 16);
			eot_npre &= ~1u;	/* whole instructions */
			break;
		case 'e':
			for (char *t = strtok(optarg, ","); t && eot_nxor < 8; t = strtok(NULL, ",")) {
				char *eq = strchr(t, '=');

				if (!eq || strtoul(t, NULL, 0) >= SGXPBE_EOT_WORDS)
					continue;
				eot_xor[eot_nxor][0] = strtoul(t, NULL, 0);
				eot_xor[eot_nxor++][1] = strtoul(eq + 1, NULL, 0);
			}
			break;
		case 'u': obj_in_usse = strtoul(optarg, NULL, 0); break;
		case 'x': tex_douti = strtoul(optarg, NULL, 0); tex_douti_set = 1; break;
		case 'q': hpb_tsp = strtoul(optarg, NULL, 0); break;
		case 'y': {
			char *e;

			obj_iter = strtoul(optarg, &e, 0);
			obj_iter_set = 1;
			if (*e == ':')
				obj_w0_or = strtoul(e + 1, &e, 0);
			if (*e == ':')
				obj_iter_first = !!strtoul(e + 1, &e, 0);
			break;
		}
		case 'o':
			obj_words = 0;
			for (char *t = strtok(optarg, ","); t && obj_words < 64; t = strtok(NULL, ","))
				obj_shader[obj_words++] = strtoul(t, NULL, 16);
			break;
		case 'D': dump_nonzero = 1; break;
		case 'l': tile_log2 = strtoul(optarg, NULL, 0) & 7; tile_log2_set = 1; break;
		case 'N': no_end_word = 1; break;
		case 'r': {
			char *e;

			bg_rows_shift = strtoul(optarg, &e, 0) & 31;
			r_given = 1;
			if (*e == ',') {
				bg_rows[0] = strtoul(e + 1, &e, 0);
				bg_rows[1] = *e == ',' ? strtoul(e + 1, NULL, 0) : 0;
				bg_rows_set = 1;
			}
			break;
		}
		case 'b':
			if (parse_cand(optarg)) {
				fprintf(stderr, "powervr_sgx_blit: -b takes %s, %s, %s, %s, %s, %s, %s, %s or all\n",
					cand_names[0], cand_names[1], cand_names[2], cand_names[3], cand_names[4],
					cand_names[5], cand_names[6], cand_names[7]);
				return 2;
			}
			break;
		case 'f':
		case 'd':
		case 'm':
			if (opt == 'f' ? parse_pokes(optarg, pri_poke, &n_pri_poke, 32) :
			    opt == 'd' ? parse_pokes(optarg, sec_poke, &n_sec_poke, 16) :
					 parse_pokes(optarg, bg_poke, &n_bg_poke, SGXTEX_BLIT_BG_WORDS)) {
				fprintf(stderr, "powervr_sgx_blit: -%c takes i=v,... (i below %u)\n", opt,
					opt == 'f' ? 32 : opt == 'd' ? 16 : SGXTEX_BLIT_BG_WORDS);
				return 2;
			}
			break;
		case 's': probe_set = 1; probe_addr = strtoul(optarg, NULL, 0); break;
		case 'j': ptoff_eot = 1; break;
		case 'Y': per_tile_jobs = 1; break;
		case 'U': eot_w0_or = strtoul(optarg, NULL, 0); break;
		case 'H': host_pb = 1; break;
		case 'F': prefill_set = 1; prefill = strtoul(optarg, NULL, 0); break;
		case 'I': hpb_ra_low = strtoul(optarg, NULL, 0); break;
		case 'J':
			for (char *t = strtok(optarg, ","); t && hpb_npoke < 128; t = strtok(NULL, ",")) {
				char *eq = strchr(t, '=');

				if (!eq)
					continue;
				hpb_poke[hpb_npoke][0] = strtoul(t, NULL, 0);
				hpb_poke[hpb_npoke++][1] = strtoul(eq + 1, NULL, 0);
			}
			break;
		case 'k': ptoff_mask = strtoul(optarg, NULL, 0); break;
		case 'M':
			sscanf(optarg, "%i,%i,%i,%i,%i", (int *)&pe_words[0], (int *)&pe_words[1], (int *)&pe_words[2],
			       (int *)&pe_words[3], (int *)&pe_words[4]);
			pe_dma_on = 1;
			break;
		case 'R':
			sscanf(optarg, "%d,%d,%d,%d", &tile_range[0], &tile_range[1], &tile_range[2], &tile_range[3]);
			break;
		case 'g':
			sscanf(optarg, "%i,%i,%i,%i,%i", (int *)&pe_tile[0], (int *)&pe_tile[1], (int *)&pe_tile[2],
			       (int *)&pe_tile[3], (int *)&pe_tile[4]);
			break;
		case 'i':
			ev_temps = strtoul(optarg, NULL, 0) & 0xff;
			ev_temps_set = 1;
			break;
		case 't':
			temps_set = 1;
			temps_field = (uint32_t)strtoul(optarg, NULL, 0) & 0xff;
			break;
		case 'X': /* -T is taken by the texture heap */
			eot_n = 0;
			for (char *t = strtok(optarg, ","); t && eot_n < 32; t = strtok(NULL, ","))
				eot_words[eot_n++] = (uint32_t)strtoul(t, NULL, 16);
			break;
		case 'P': {
			unsigned int i = (unsigned int)strtoul(optarg, &optarg, 0);

			if (i < 5 && *optarg == '=') {
				pbe_set[i] = 1;
				pbe_val[i] = (uint32_t)strtoul(optarg + 1, NULL, 0);
			}
			break;
		}
		case 'K':
			CLEAR_COLOUR = 0x12345678;
			memcpy(clear_shader, clear_shader_k, sizeof(clear_shader_k));
			clear_user = 1;
			break;
		case 'w': clear_w = (uint32_t)strtoul(optarg, NULL, 0); break;
		case 'B': bg_pad = (uint32_t)strtoul(optarg, NULL, 0); break;
		case 'p': pad = (uint32_t)strtoul(optarg, NULL, 0); break;
		default:
			fprintf(stderr, "usage: powervr_sgx_blit [-v] [-n rounds] [-T] [-2] [-c] [-C] [-p bytes]\n");
			return 2;
		}
	}
	if (probe_target_px) {	/* --probe-target: --copy's transfer to PROBE_TARGET_PX_MAX, --ta's to TGT_PX_MAX */
		const uint32_t max = ta_mode ? TGT_PX_MAX : PROBE_TARGET_PX_MAX;

		if (probe_target_px < TA_TILE_PX || probe_target_px > max || probe_target_px % TA_TILE_PX) {
			fprintf(stderr, "powervr_sgx_blit: --probe-target takes %u-%u in steps of %u\n",
				TA_TILE_PX, max, TA_TILE_PX);
			return 2;
		}
		tgt_px = probe_target_px;
		if (ta_mode)
			ta_nx = ta_ny = tgt_px / TA_TILE_PX;
	}
	/* -b: the forms to test (sgxtex takes pctl and obj from set_core) */
	if ((cand & CAND_rows28_flag) && !r_given) {
		bg_rows_shift = 28;
		bg_rows_set = 1;
		bg_rows[0] = 0;
		bg_rows[1] = 1;
	}
	if ((cand & CAND_doutu_flag) && !clear_w1_set)
		clear_w1 = 0xa;
	if (cand & (CAND_doutu_flag | CAND_sec_flag)) {
		sec_w1_set = 1;
		sec_w1 = 2;
	}
	if (two) {
		char *args[] = { argv[0], "-n", "1",
				 src_heap == DRM_POWERVR_SGX_HEAP_TEXTURE ? "-T" : NULL, NULL };
		pid_t pid = fork();
		int status;

		if (pid < 0)
			die("fork", -errno);
		if (!pid) {
			execv("/proc/self/exe", args);
			_exit(127);
		}
		if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
			die("first client", -1);
		if (WEXITSTATUS(status) == 77)
			return 77;
		printf("first client: %s\n", WEXITSTATUS(status) ? "FAILED" : "all blits right");
		bad |= WEXITSTATUS(status) != 0;
	}
	fd = open_render_node();
	if (fd < 0 || xioctl(DRM_IOCTL_POWERVR_SGX_DEV_QUERY, &q))
		return 77;
	for (int i = 0; i < DRM_POWERVR_SGX_HEAP_COUNT; i++)
		heap_base[i] = h[i].base;
	set_core(&h[DRM_POWERVR_SGX_HEAP_USSE_PIXEL]);
	if ((e = xioctl(DRM_IOCTL_POWERVR_SGX_CREATE_VM_CONTEXT, &cv)))
		die("CREATE_VM_CONTEXT", e);
	vm = cc.vm_context_handle = cv.handle;
	if (ta_rj_set)	/* rj=: a render context, which on the SGX544 has a transfer's ring too */
		cc.type = DRM_POWERVR_SGX_CTX_TYPE_RENDER;
	if ((e = xioctl(DRM_IOCTL_POWERVR_SGX_CREATE_CONTEXT, &cc)) ||
	    (e = xioctl(DRM_IOCTL_SYNCOBJ_CREATE, &sc)))
		die("CREATE_CONTEXT", e);
	ctx = cc.handle;
	syncobj = sc.handle;
	if (ta_rj_set) {	/* rj=: the render job's dataset, the target's size */
		struct drm_powervr_sgx_ioctl_create_rt_dataset_args rd = {
			.context_handle = ctx, .width = tgt_px, .height = tgt_px,
		};

		if ((e = xioctl(DRM_IOCTL_POWERVR_SGX_CREATE_RT_DATASET, &rd)))
			die("CREATE_RT_DATASET", e);
		rtds = rd.handle;
	}
	/* The SGX530's clear: `limm o0, #c [skipinv end]`, no phas (docs/log 2026-11-30) */
	if (core_cfg.sgx530 && !clear_user) {
		clear_shader[0] = clear_shader[2];
		clear_shader[1] = clear_shader[3] | 0x00800000;
		clear_words = 2;
	}
	if (core_cfg.usse2) {
		if (!clear_only) {
			fprintf(stderr, "powervr_sgx_blit: the SGX544 runs only -c: the copies need the PBE, "
					"and sgx2.xml has no USSE2 emit to it\n");
			return 2;
		}
		eot_nop = eot_nop ? eot_nop : 1;	/* the end-of-tile task ends at once */
		if (!event_simple) {			/* one DOUTU: no PDS form but DOUTU and HALT has run */
			event_simple = 1;
			event_w1 = 0;
		}
		if (!clear_s)				/* -K: the colour only */
			clear_user = 0;
		if (!temps_set) {			/* r0-r3 for the clear of stores */
			temps_set = 1;
			temps_field = 1;
		}
	}
	if ((cand & CAND_rows3_flag) && !event_simple)
		die("-b rows3 is for the one-DOUTU pixel-event program (-V)", EINVAL);
	/*
	 * --copy --probe: the copy's pixel PDS names X.copy_use, which programs() fills from
	 * probe_prog and uploads with the static programs (0x000-0x200, once: a later upload
	 * below that end is refused). So the probe is read and built before programs().
	 */
	if (probe_page_sa >= 0 || probe_page_reg >= 0 || probe_page_reg2 >= 0) {
		/* before the probe's build (--probe-page-reg's limm) and programs() (the secondary) */
		if (!core_cfg.usse2)
			die("--probe-page-sa and --probe-page-reg are for the SGX544", EINVAL);
		pageb = bo(DRM_POWERVR_SGX_HEAP_GENERAL, PROBE_PAGE_BYTES);
		memset(pageb.cpu, 0, PROBE_PAGE_BYTES);
		printf("probe page at 0x%08x, its address in %s%d\n", pageb.va,
		       probe_page_sa >= 0 ? "sa" : "r", probe_page_sa >= 0 ? probe_page_sa : probe_page_reg);
		if (probe_page_align_bytes)
			printf("probe page: the registers get 0x%08x, page dword %u (aligned to 0x%x)\n", probe_page_addr(),
			       (probe_page_addr() - pageb.va) / 4u, probe_page_align_bytes);
	}
	probe_early = probe_file && (copy_mode || (ta_mode && tex_mode));
	if (probe_early) {	/* --ta --tex --probe too: usse2_clear() splices it into the --tex task */
		if (probe_load())
			return 2;
		probe_build();
	}
	programs();
	if (cand) {
		uint32_t off = (X.bg & 0xfffffu) >> 4;

		printf("-b:");
		for (unsigned int k = 0; k < sizeof(cand_names) / sizeof(cand_names[0]); k++)
			if (cand & 1u << k)
				printf(" %s", cand_names[k]);
		/* the transfer words the client doesn't send, for the driver's probe_xfer (to test) */
		printf("\ndriver's words to test: probe_xfer=43,0x200,44,0xc; word 5 (0x414) "
		       "would be the background block's offset >> 4 = 0x%x%s\n", off,
		       off == 0x100 ? ", the 0x100 the driver writes" : "");
	}
	if (pbe_ptr)
		pbeblk = bo(DRM_POWERVR_SGX_HEAP_GENERAL, 0x1000);

	src = bo(src_heap, 64 * 64 * 4);
	tex_src_va = src.va;
	if (pad)
		bo(DRM_POWERVR_SGX_HEAP_GENERAL, pad);
	sb = bo(dst_heap, tgt_px * tgt_px * 4);
	if (verbose)
		printf("clear/copy destination at 0x%08x\n", sb.va);
	if (core_cfg.usse2 && probe_set && !probe_addr) {
		probeb = bo(DRM_POWERVR_SGX_HEAP_GENERAL, 0x1000);
		probe_addr = probeb.va;
	}
	if (eot_mark && !probeb.cpu)
		die("-6 needs -s 0", EINVAL);
	if (core_cfg.usse2 && (probe_file ? !ta_mode && !copy_mode :
			       !ta_mode && !copy_mode && !tex_mode && !pe3 && !rgn_mode &&
			       pix_mode < 0 && !clear_user && !eot_emit))
		ta_mode = 1, ta_3d = 1;	/* --probe alone: the 3D-only render, its region array as --ta
				   * builds it (with --copy the copy's rounds run the probe instead);
				   * otherwise the SGX544's default, the copy that completes */
	if (pe3 && !core_cfg.usse2)
		die("--pe3 is for the SGX544", EINVAL);
	if (pix_mode >= 0 && (!core_cfg.usse2 || clear_user))
		die("--pix is for the SGX544's own clear", EINVAL);
	if (pix_mode >= 0 && pix_mode & 16 && !probe_set)
		die("--pix b4 needs -s 0", EINVAL);
	if (tex_mode && (!core_cfg.usse2 || clear_user || pix_mode >= 0))
		die("--tex is for the SGX544's own clear, without --pix", EINVAL);
	if (tex_rb && !probe_set)
		die("--tex rb=1 needs -s 0", EINVAL);
	if (probe_file && !core_cfg.usse2)
		die("--probe is for the SGX544's 3D-only render (--ta r3d=1)", EINVAL);
	if (probe_file && ta_mode)
		ta_3d = 1;	/* the render --probe's report is about, r3d=1 or not; --tex keeps it, the
				   * clear whose pixel task probes splice into */
	/* --pe3 and --pe-raw are the pixel-event (end-of-tile) tasks, apart from the pixel task */
	if (probe_file && (rgn_mode || pix_mode >= 0 || clear_user))
		die("--probe takes the render's own pixel task: not with --rgn, --pix or -S", EINVAL);
	if (probe_file && tex_mode && !ta_3d && !copy_mode)
		die("--probe with --tex takes the 3D-only render: --ta r3d=1", EINVAL);
	if (pe3)		/* the tasks' report areas: A, B, C a page each */
		pe3b = bo(DRM_POWERVR_SGX_HEAP_GENERAL, 0x3000);
	eot_mark_addr = probe_addr + 0x100;
	if (probe_set && verbose)
		printf("probe store: 0x%08x to 0x%08x first\n", PROBE_WORD, probe_addr);
	if (core_cfg.usse2 && !clear_user)
		usse2_clear(sb.va);
	else if (probe_set)
		die("-s is for the SGX544's own clear", EINVAL);
	if (probe_file) {	/* the pixel task's code, before programs() names its slot and after
				   * the image's kinds settle the clear it follows */
		if (!probe_early && probe_load())	/* --copy and --ta --tex read it before programs() */
			return 2;
		probe_upload(probe_build());
	}
	if (probe_file)
		probe_check();
	tw = bo(DRM_POWERVR_SGX_HEAP_TEXTURE, 64 * 64 * 4);
	lin = bo(DRM_POWERVR_SGX_HEAP_GENERAL, 64 * 64 * 4);
	mip = bo(DRM_POWERVR_SGX_HEAP_GENERAL, 32 * 32 * 4);

	eot_dma = core_cfg.sgx530 && !pe_dma_on && !pbe_ptr && !event_simple && !eot_nop &&
		  !(pbe_set[0] | pbe_set[1] | pbe_set[2] | pbe_set[3] | pbe_set[4]);
	if (eot_dma)		/* after the others, so their addresses don't move */
		pbeb = bo(DRM_POWERVR_SGX_HEAP_GENERAL, 0x8000);
	if (pe_dma_on) {	/* after the others, so their addresses don't move */
		peblk = bo(DRM_POWERVR_SGX_HEAP_GENERAL, 0x1000);
		put(&peblk, peblk.va, pe_words, 4);
		core_cfg.pe_dma[0] = peblk.va;
		core_cfg.pe_dma[1] = pe_words[4];
		sgxtex_set_core(&core_cfg);
	}
	if (rgn_mode) {		/* last, so the others' addresses don't move */
		uint32_t h[0x1000 / 4] = { 0 };

		if (!core_cfg.usse2)
			die("--rgn is for the SGX544", EINVAL);
		rgnb = bo(DRM_POWERVR_SGX_HEAP_GENERAL, 0x2000);
		for (uint32_t i = 0; i < rgn_n; i++) {
			uint32_t half = i >> 4 & 1, x = i & 3, y = (i >> 2 & 3) + 4 * half;

			h[3 * i] = (0x8 + 2 * x) << 16 | 0x2200 | half << 12 | 2 * y;
			h[3 * i + 1] = rgn_w1;
		}
		h[3 * (rgn_n - 1)] |= rgn_last;
		h[0x800 / 4] = 0xc0000000;	/* a stream of only its terminator */
		if (rgn_arr) {	/* the stock render's array at 0x050c: 8x8 entries, x fastest in halves */
			uint32_t last = 0;

			memset(h, 0, 0x800);
			for (uint32_t i = 0; i < 64; i++) {
				uint32_t xh = i >> 5, j = i & 31, x = (j & 3) + 4 * xh, y = j >> 2;
				uint32_t *e = h + 3 * i;

				e[0] = 2 * x << 16 | 2 * y | (y >= 4) << 12 | xh << 13;
				if (x >= rgn_nx || y >= rgn_ny)
					e[0] |= 0x200;
				else {
					e[1] = rgn_w1 ? rgn_w1 : rgnb.va + 0x800 - (X.bg & 0xfff00000);
					last = i;
				}
			}
			h[0] |= 0x04000000;		/* the first entry (O) */
			h[3 * last] |= rgn_last ? rgn_last : 0x90000000;	/* the last with content (O) */
		}
		if (rgn_term)		/* word 1: that stream, from the 3D request base */
			for (uint32_t i = 0; i < rgn_n; i++)
				h[3 * i + 1] = rgnb.va + 0x800 - (X.bg & 0xfff00000);
		put(&rgnb, rgnb.va, h, 0x1000 / 4);
		if (rgn_arr && rgn_dpm) {
			/*
			 * The DPM's parameter buffer as the stock render's: 0x222 pages, the
			 * thresholds pages + 0x10 (TA), pages - 0x22 (ZLS, and the global list
			 * with b16), min - 0x100 (PDS); the free list a word per page from the
			 * 3D request base, prev << 16 | next, 0xffff at both ends.
			 */
			uint32_t base = X.bg & 0xfff00000u, pages = 0x222, first, last, *fl;
			char dpm[1024];
			int k;

			dpm_pb = bo(DRM_POWERVR_SGX_HEAP_GENERAL, pages * 0x1000);
			first = (dpm_pb.va - base) >> 12;
			last = first + pages - 1;
			dpm_fl = bo(DRM_POWERVR_SGX_HEAP_GENERAL, (last + 1) * 4);
			dpm_st = bo(DRM_POWERVR_SGX_HEAP_GENERAL, 0x1000);
			if (dpm_pb.va < base || last > 0xfffe)
				die("--rgn dpm: the PB is out of the DPM's reach", ERANGE);
			fl = (uint32_t *)dpm_fl.cpu;
			for (uint32_t i = first; i <= last; i++)
				fl[i] = (i == first ? 0xffffu : i - 1) << 16 | (i == last ? 0xffffu : i + 1);
			k = snprintf(dpm, sizeof(dpm),
				     "0x0618,0x%x,0x061c,0x%x,0x0648,0x%x,0x0638,0,0x0620,0x%x,"
				     "0x0624,0x%x,0x0628,0x%x,0x0614,0x100,0x0664,3,0x0684,1,0x10118,1,"
				     "0x0600,0x%x,0x0604,0x%x,0x064c,0x%x,0x0660,0,0x0664,5,0x0680,1,"
				     "0x10118,2,", dpm_fl.va, last << 16 | first, (last - 1) << 16,
				     pages + 0x10, pages - 0x22, (pages - 0x22) | 0x10000, dpm_fl.va,
				     last << 16 | first, (last - 1) << 16);
			if (rgn_dpm >= 2)
				k += snprintf(dpm + k, sizeof(dpm) - k, "0x0630,8,0x062c,0x%x,", dpm_st.va);
			if (rgn_dpm >= 3)
				snprintf(dpm + k, sizeof(dpm) - k, "0x0694,2,0x0698,2,0x1012c,0x240,");
			printf("--rgn dpm: PB 0x%08x pages 0x%x-0x%x, free list 0x%08x, state 0x%08x\n"
			       "the render: probe_xfer=7,0,1,0x300,3,0,4,0x%x,5,0xf0000,12,0,"
			       "13,0 probe_xfer_regs=%s0x050c,0x%x,0x063c,3,0x048c,1,0x0490,1,0x04cc,"
			       "0x188,0x04dc,0x400,0x0520,0x1004004,0x0524,0x1004004,0x0528,0x10 (the "
			       "dropconst image)\n", dpm_pb.va, first, last, dpm_fl.va, dpm_st.va,
			       rgnb.va + 32 * 12, dpm, rgnb.va);
		}
		if (rgn_arr)
			printf("--rgn arr: 64 entries at 0x%08x (0x050c), the second half at 0x%08x "
			       "(0x0408), stream +0x800; the render: probe_xfer=7,0,1,0x300,3,0,"
			       "4,0x%x,5,0xf0000,12,0,13,0 probe_xfer_regs=0x050c,0x%x,0x063c,3,0x048c,1,"
			       "0x0490,1,0x04cc,0x188,0x04dc,0x400,0x0520,0x1004004,0x0524,0x1004004,"
			       "0x0528,0x10 (0x063c with the dropconst image)\n", rgnb.va, rgnb.va + 32 * 12,
			       rgnb.va + 32 * 12, rgnb.va);
		else
			printf("--rgn: %u region headers at 0x%08x; the render: probe_xfer=7,0,"
			       "1,0x300,3,0,4,0x%x,5,0xf0000,12,0,13,0\n", rgn_n, rgnb.va, rgnb.va);
	}
	if (ta_mode) {		/* after the others, so their addresses don't move */
		if (!core_cfg.usse2 || rgn_mode)
			die("--ta is for the SGX544, without --rgn", EINVAL);
		if (ta_opri && (obj_words || !tex_mode))
			die("--ta opri=1 is for --tex, without -o (its program's place)", EINVAL);
		ta_build();
	}
	for (uint32_t y = 0; y < 64; y++)
		for (uint32_t x = 0; x < 64; x++)
			((uint32_t *)src.cpu)[y * 64 + x] = tex_mode ? tex_col : pattern(x, y);
	s_src.addr = src.va;
	s_copy.addr = sb.va;
	s_copy.w = s_copy.h = s_copy.pitch = tgt_px;
	if (tgt_px != TGT_PX_DEFAULT)	/* px=: the render's check covers the whole target */
		clear_w = tgt_px;
	s_tw.addr = tw.va;
	s_tw.layout = SGXTEX_LAYOUT_TWIDDLED;
	s_lin.addr = lin.va;
	s_lin.layout = SGXTEX_LAYOUT_LINEAR;
	s_mip.addr = mip.va;
	s_mip.w = s_mip.h = s_mip.pitch = 32;

	if (each_n) {		/* the base settings are what --pe3 and --eot gave */
		pe3_base = pe3c;
		memcpy(eot_hw_set_base, eot_hw_set, sizeof(eot_hw_set));
		memcpy(eot_hw_base, eot_hw, sizeof(eot_hw));
		for (unsigned i = 0; i < each_n; i++)
			if (each_apply(i)) {
				fprintf(stderr, "powervr_sgx_blit: --each: a key not known in \"%s\"\n", each_spec[i]);
				return 2;
			}
		if (rounds < each_n)
			rounds = each_n;
	}
	for (unsigned r = 0; r < rounds; r++) {
		if (each_n) {
			each_apply(r);
			printf("--each round %u: %s\n", r, each_spec[r % each_n]);
		}
		for (uint32_t i = 0; i < tgt_px * tgt_px; i++)
			((uint32_t *)sb.cpu)[i] = dst_fill;
		if (prefill_set)
			for (uint32_t y = 0; y < 16; y++)
				for (uint32_t x = 0; x < 16; x++)
					((uint32_t *)sb.cpu)[y * 64 + x] = prefill;
		s_clr = s_copy;
		s_clr.w = s_clr.h = clear_w;
		if (!copy_only) {
			if (probeb.cpu)
				*(volatile uint32_t *)probeb.cpu = 0, ((volatile uint32_t *)probeb.cpu)[2] = 0;
			if (eot_mark)
				((volatile uint32_t *)probeb.cpu)[0x40] = 0;
			if (pe3)
				memset(pe3b.cpu, 0, 0x3000);
			__sync_synchronize();
			if (probe_file)	/* the render's own task, before every round's render */
				probe_upload(probe_build());
			if (pageb.cpu && !probe_page_keep)
				memset(pageb.cpu, 0, PROBE_PAGE_BYTES);
			e = probe_reps ? probe_timed(&s_clr) : clear(&s_clr);
			if (pageb.cpu)
				probe_page_report();
			if (ta_mode)
				ta_report();
			if (pe3)
				pe3_report();
			if (eot_mark)
				printf("end-of-tile marker 0x%08x: 0x%08x (%s)\n", eot_mark_addr,
				       ((volatile uint32_t *)probeb.cpu)[0x40],
				       ((volatile uint32_t *)probeb.cpu)[0x40] == EOT_MARK_WORD ?
				       "the end-of-tile task ran" : "no store from the end-of-tile task");
			if (probeb.cpu && tex_rb)
				printf("--tex pa0 read back: 0x%08x (%s)\n", ((volatile uint32_t *)probeb.cpu)[2],
				       ((volatile uint32_t *)probeb.cpu)[2] == tex_col ? "the source's colour" :
				       "not the source's colour");
			if (probeb.cpu && pix_mode >= 0 && pix_mode & 16)
				printf("--pix o0 read back: 0x%08x (%s)\n", ((volatile uint32_t *)probeb.cpu)[2],
				       ((volatile uint32_t *)probeb.cpu)[2] == CLEAR_COLOUR ? "o0 holds the colour" :
				       "not the colour");
			if (probeb.cpu)
				printf("probe 0x%08x: 0x%08x (%s)\n", probe_addr, *(volatile uint32_t *)probeb.cpu,
				       *(volatile uint32_t *)probeb.cpu == PROBE_WORD ? "the pixel task ran" :
				       "no store from the pixel task");
			if (probeb.cpu && probe_file && copy_mode)
				printf("probe r1: 0x%08x (stored at the probe page + %u)\n",
				       ((volatile uint32_t *)probeb.cpu)[PROBE_R1_OFF_BYTES / 4], PROBE_R1_OFF_BYTES);
			if (tex_mode)
				tex_order(&sb, tgt_px * tgt_px);
			bad |= check("clear", e, &sb, clear_w, clear_w, tgt_px,
				     tex_mode ? tex_texel : clear_colour);
		if (probe_file && (ta_3d || copy_mode))
			probe_report(&sb);
		}
		if (clear_only)
			continue;
		memset(sb.cpu, 0, 64 * 64 * 4);
		memset(tw.cpu, 0, 64 * 64 * 4);
		memset(lin.cpu, 0, 64 * 64 * 4);
		memset(mip.cpu, 0, 32 * 32 * 4);
		e = blit(&s_src, &s_copy, SGXTEX_FILTER_NEAREST);
		bad |= check("copy", e, &sb, 64, 64, 64, pattern);
		if (probe_file) {	/* --copy --probe: what the copy's pixels took, as the render's */
			if (tex_mode)
				tex_order(&sb, 64 * 64);
			if (verbose || dump_nonzero || bad)
				probe_check();
			probe_report(&sb);
		}
		if (copy_only)
			continue;
		if (core_cfg.sgx530) {
			/* the upload twiddled on the CPU: no PBE twiddled write found here yet */
			sgxtex_encode_level(tw.cpu, src.cpu, 64 * 4, 64, 64, 4);
			if (verbose)
				printf("up    on the CPU\n");
			e = blit(&s_tw, &s_lin, SGXTEX_FILTER_NEAREST);
			bad |= check("down", e, &lin, 64, 64, sgxtex_pitch(64), pattern);
			e = blit(&s_tw, &s_mip, SGXTEX_FILTER_LINEAR);
			bad |= check("mipl", e, &mip, 32, 32, 32, box);
			continue;
		}
		e = blit(&s_src, &s_tw, SGXTEX_FILTER_NEAREST);
		e |= blit(&s_tw, &s_lin, SGXTEX_FILTER_NEAREST);
		bad |= check("down", e, &lin, 64, 64, sgxtex_pitch(64), pattern);
		e = blit(&s_tw, &s_mip, SGXTEX_FILTER_LINEAR);
		bad |= check("mipl", e, &mip, 32, 32, 32, box);
	}
	printf("%s\n", bad ? "FAILED" : "all blits right");
	return bad ? 1 : 0;
}
