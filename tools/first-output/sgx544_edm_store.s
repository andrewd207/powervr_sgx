# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
#
# SGX544 (USSE2), bring-up plan stage 4: the first EDM task stores one known
# word to the probe page. The first-output recipe's step 3 store test
# (docs/porting/first-output.md) in USSE2 (docs/porting/cores/usse2-isa.md),
# run by debugfs edm_task (drm/powervr_sgx/pvrsgx_edm_task.c).
#
# PROBE_ADDR is the probe page's device address: the "probe page" line of
# edm_task (0x32000000 with the SGX544's heaps). Assemble with sgx2-asm
# (sh ukernel/sgx-asm.sh DIR builds DIR/sgx2-asm), straight into edm_code:
#
#   sed s/PROBE_ADDR/0x32000000/ tools/first-output/sgx544_edm_store.s |
#       DIR/sgx2-asm > /sys/kernel/debug/dri/0/edm_code
#
# or as one edm_task line:
#
#   echo "code=$(sed s/PROBE_ADDR/0x32000000/ tools/first-output/sgx544_edm_store.s |
#       DIR/sgx2-asm | tr -s ' \n' ',' | sed 's/,$//') run" > /sys/kernel/debug/dri/0/edm_task
#
# Left out of the recipe's program: phas (no USSE2 form known; an EDM task
# has no phases to set up) and idf (not in usse2-isa.md or sgx2.xml); wdf
# waits for the store's data fence instead.
#
# The end flag is a guess (usse2-isa.md: h18, end_guess). To test it, run
# this once as it is and once with the last line's [end_guess] removed: only
# the first should end the task (edm_task's "edm_busy xor" line: 0 once the
# task has ended).
#
# On the SGX545 st.a.d with offset #i stores to base + 4 * (i + 1); on the
# SGX544 the rule is unknown (usse2-isa.md), so the word may land at +0x000 or
# +0x004: the report lists every probe word that changed.

	limm r0, #PROBE_ADDR
	limm r1, #0xcafef00d
	st.a.d r0, #0, r1 [moe]
	wdf
	nop [end_guess]
