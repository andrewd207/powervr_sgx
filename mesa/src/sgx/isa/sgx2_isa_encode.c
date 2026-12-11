/*
 * Copyright © 2026 Joseph Telaak
 * SPDX-License-Identifier: MIT
 */

/*
 * Glue for the encoder isaspec generates from sgx2.xml: the leaf selection
 * for each bitset hierarchy, and the helpers the XML's <map> expressions
 * use. Everything about bit positions lives in the XML.
 */

#include "sgx2_isa.h"

#include "util/macros.h"

/* gen is what the XML's expressions read as ISA_GPU_ID() (sgx2_isa_gpu_id()). */
struct encode_state {
   uint32_t gen;
};

static inline enum sgx2_isa_opc
__instruction_case(struct encode_state *s, const struct sgx2_isa_instr *instr)
{
   return instr->opc;
}

static inline enum sgx2_isa_case_dst
__dst_case(struct encode_state *s, const struct sgx2_isa_src *o)
{
   switch (o->file) {
   case SGX2_ISA_FILE_R:
      return SGX2_DST_R;
   case SGX2_ISA_FILE_O:
      return SGX2_DST_O;
   case SGX2_ISA_FILE_PA:
      return SGX2_DST_PA;
   case SGX2_ISA_FILE_SA:
      return SGX2_DST_SA;
   case SGX2_ISA_FILE_IX:
      return SGX2_DST_IX;
   case SGX2_ISA_FILE_C:
   case SGX2_ISA_FILE_G:
      return SGX2_DST_G;
   case SGX2_ISA_FILE_IDX:
      return SGX2_DST_IDX;
   case SGX2_ISA_FILE_I:
      return SGX2_DST_I;
   default:
      return SGX2_DST__NONE;
   }
}

static inline enum sgx2_isa_case_src
__src_case(struct encode_state *s, const struct sgx2_isa_src *o)
{
   switch (o->file) {
   case SGX2_ISA_FILE_R:
      return SGX2_SRC_R;
   case SGX2_ISA_FILE_O:
      return SGX2_SRC_O;
   case SGX2_ISA_FILE_PA:
      return SGX2_SRC_PA;
   case SGX2_ISA_FILE_SA:
      return SGX2_SRC_SA;
   case SGX2_ISA_FILE_IX:
      return SGX2_SRC_IX;
   case SGX2_ISA_FILE_C:
   case SGX2_ISA_FILE_G:
      return SGX2_SRC_C;
   case SGX2_ISA_FILE_IMM:
      return SGX2_SRC_IMM;
   case SGX2_ISA_FILE_I:
      return SGX2_SRC_I;
   default:
      return SGX2_SRC__NONE;
   }
}

/* src0 slots have no internal bank: i<n> is r(124 + n). */
static inline enum sgx2_isa_case_src0
__src0_case(struct encode_state *s, const struct sgx2_isa_src *o)
{
   switch (o->file) {
   case SGX2_ISA_FILE_R:
   case SGX2_ISA_FILE_I:
      return SGX2_SRC0_R;
   case SGX2_ISA_FILE_O:
      return SGX2_SRC0_O;
   case SGX2_ISA_FILE_PA:
      return SGX2_SRC0_PA;
   case SGX2_ISA_FILE_SA:
      return SGX2_SRC0_SA;
   default:
      return SGX2_SRC0__NONE;
   }
}

static inline enum sgx2_isa_case_dst1
__dst1_case(struct encode_state *s, const struct sgx2_isa_src *o)
{
   switch (o->file) {
   case SGX2_ISA_FILE_R:
   case SGX2_ISA_FILE_I:
      return SGX2_DST1_R;
   case SGX2_ISA_FILE_PA:
      return SGX2_DST1_PA;
   default:
      return SGX2_DST1__NONE;
   }
}

/*
 * The number field: g<n> is n + 0x40 on the c/g bank, a negative immediate
 * its 7-bit two's complement (the signed immediates of ima16, imae, ...).
 */
static inline uint32_t
sgx2_isa_opnd_num(const struct sgx2_isa_src *o)
{
   switch (o->file) {
   case SGX2_ISA_FILE_G:
      return o->num + 0x40;
   case SGX2_ISA_FILE_IMM:
      return (int32_t)o->num < 0 ? o->num & 0x7f : o->num;
   default:
      return o->num;
   }
}

static inline uint32_t
sgx2_isa_reg_num(const struct sgx2_isa_src *o)
{
   return o->file == SGX2_ISA_FILE_I ? 124 + o->num : o->num;
}

static inline unsigned
sgx2_isa_rpt(const struct sgx2_isa_instr *instr)
{
   return instr->rpt ? instr->rpt - 1 : 0;
}

/*
 * Operand helpers for the <map>s: encode an operand through its slot's
 * hierarchy and return NUM | BANK << 7 | EXT << 9 (src0: EXT << 8).
 */
#define SGX2_OPND(root, m, o)                                                  \
   ((uint32_t)bitmask_to_uint64_t(                                             \
      encode_##root(s, &(struct bitset_params){.MODE = (m)}, (o))))
#define SGX2_DST(m)    SGX2_OPND(_dst, m, &src->dst)
#define SGX2_SRC(n, m) SGX2_OPND(_src, m, &src->src[n])
#define SGX2_SRC0()    SGX2_OPND(_src0, 0, &src->src[0])
#define SGX2_DST1()    SGX2_OPND(_dst1, 0, &src->dst)
#define SGX2_IS_IMM(n) (src->src[n].file == SGX2_ISA_FILE_IMM)
/* Without a destination, test's dst field holds nodst (default 0x280). */
#define SGX2_TDST(m)                                                           \
   (src->dst.file != SGX2_ISA_FILE_NONE                                        \
       ? SGX2_DST(m)                                                           \
       : (src->has_nodst ? src->nodst : 0x280))
/* A named <expr> of the #instruction hierarchy: SGX2_EXPR(__test_mode). */
#define SGX2_EXPR(n) __instruction_expr_##n(s, p, src)

#include "sgx2-isa-encode.h"

uint64_t
sgx2_isa_encode(const struct sgx2_isa_instr *instr, unsigned core)
{
   struct encode_state s = {
      .gen = sgx2_isa_gpu_id(core),
   };

   return bitmask_to_uint64_t(
      encode__instruction(&s, NULL, (struct sgx2_isa_instr *)instr));
}

bool
sgx2_isa_core_supported(unsigned core)
{
   return core == 0 || core == SGX2_ISA_CORE_SGX544;
}

uint32_t
sgx2_isa_gpu_id(unsigned core)
{
   return (core ? core : SGX2_ISA_CORE_SGX544) * 100;
}

enum sgx2_isa_opc
sgx2_isa_unknown_opc(unsigned cls)
{
   static const enum sgx2_isa_opc opc[32] = {
      [0x00] = SGX2_ISA_OPC_UNKNOWN_C00, [0x01] = SGX2_ISA_OPC_UNKNOWN_C01,
      [0x02] = SGX2_ISA_OPC_UNKNOWN_C02, [0x03] = SGX2_ISA_OPC_UNKNOWN_C03,
      [0x04] = SGX2_ISA_OPC_UNKNOWN_C04, [0x05] = SGX2_ISA_OPC_UNKNOWN_C05,
      [0x06] = SGX2_ISA_OPC_UNKNOWN_C06, [0x07] = SGX2_ISA_OPC_UNKNOWN_C07,
      [0x08] = SGX2_ISA_OPC_UNKNOWN_C08, [0x0e] = SGX2_ISA_OPC_UNKNOWN_C0E,
      [0x10] = SGX2_ISA_OPC_UNKNOWN_C10, [0x11] = SGX2_ISA_OPC_UNKNOWN_C11,
      [0x12] = SGX2_ISA_OPC_UNKNOWN_C12, [0x13] = SGX2_ISA_OPC_UNKNOWN_C13,
      [0x16] = SGX2_ISA_OPC_UNKNOWN_C16, [0x17] = SGX2_ISA_OPC_UNKNOWN_C17,
      [0x18] = SGX2_ISA_OPC_UNKNOWN_C18, [0x19] = SGX2_ISA_OPC_UNKNOWN_C19,
      [0x1b] = SGX2_ISA_OPC_UNKNOWN_C1B, [0x1c] = SGX2_ISA_OPC_UNKNOWN_C1C,
   };

   return cls < 32 ? opc[cls] : SGX2_ISA_OPC_NONE;
}
