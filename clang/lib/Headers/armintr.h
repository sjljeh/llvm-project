/*===---- armintr.h - ARM Windows intrinsics -------------------------------===
 *
 * Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
 * See https://llvm.org/LICENSE.txt for license information.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 *===-----------------------------------------------------------------------===
 */

/* Only include this if we're compiling for the windows platform. */
#ifndef _MSC_VER
#include_next <armintr.h>
#else

#ifndef __ARMINTR_H
#define __ARMINTR_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
  _ARM_BARRIER_SY    = 0xF,
  _ARM_BARRIER_ST    = 0xE,
  _ARM_BARRIER_ISH   = 0xB,
  _ARM_BARRIER_ISHST = 0xA,
  _ARM_BARRIER_NSH   = 0x7,
  _ARM_BARRIER_NSHST = 0x6,
  _ARM_BARRIER_OSH   = 0x3,
  _ARM_BARRIER_OSHST = 0x2
} _ARMINTR_BARRIER_TYPE;

typedef enum
{
  _ARM_CPS_ENABLE_INTERRUPTS  = 1,
  _ARM_CPS_DISABLE_INTERRUPTS = 2
} _ARMINTR_CPS_OP;

typedef enum
{
  _ARM_CPS_INTERRUPT_FLAG_F = 1,
  _ARM_CPS_INTERRUPT_FLAG_I = 2,
  _ARM_CPS_INTERRUPT_FLAG_A = 4
} _ARMINTR_CPS_FLAG;

typedef enum
{
  _ARM_BANKED_R8_USR   = 0x00,
  _ARM_BANKED_R9_USR   = 0x01,
  _ARM_BANKED_R10_USR  = 0x02,
  _ARM_BANKED_R11_USR  = 0x03,
  _ARM_BANKED_R12_USR  = 0x04,
  _ARM_BANKED_SP_USR   = 0x05,
  _ARM_BANKED_LR_USR   = 0x06,
  _ARM_BANKED_R8_FIQ   = 0x08,
  _ARM_BANKED_R9_FIQ   = 0x09,
  _ARM_BANKED_R10_FIQ  = 0x0A,
  _ARM_BANKED_R11_FIQ  = 0x0B,
  _ARM_BANKED_R12_FIQ  = 0x0C,
  _ARM_BANKED_SP_FIQ   = 0x0D,
  _ARM_BANKED_LR_FIQ   = 0x0E,
  _ARM_BANKED_LR_IRQ   = 0x10,
  _ARM_BANKED_SP_IRQ   = 0x11,
  _ARM_BANKED_LR_SVC   = 0x12,
  _ARM_BANKED_SP_SVC   = 0x13,
  _ARM_BANKED_LR_ABT   = 0x14,
  _ARM_BANKED_SP_ABT   = 0x15,
  _ARM_BANKED_LR_UND   = 0x16,
  _ARM_BANKED_SP_UND   = 0x17,
  _ARM_BANKED_LR_MON   = 0x1C,
  _ARM_BANKED_SP_MON   = 0x1D,
  _ARM_BANKED_ELR_HYP  = 0x1E,
  _ARM_BANKED_SP_HYP   = 0x1F,
  _ARM_BANKED_SPSR_FIQ = 0x2E,
  _ARM_BANKED_SPSR_IRQ = 0x30,
  _ARM_BANKED_SPSR_SVC = 0x32,
  _ARM_BANKED_SPSR_ABT = 0x34,
  _ARM_BANKED_SPSR_UND = 0x36,
  _ARM_BANKED_SPSR_MON = 0x3C,
  _ARM_BANKED_SPSR_HYP = 0x3E
} _ARMINTR_BANKED_REG;

void __cps(unsigned int _Ops, unsigned int _Flags, unsigned int _Mode);
int _ReadBankedReg(int _Reg);
void _WriteBankedReg(int _Value, int _Reg);

static __inline__ unsigned int __attribute__((__always_inline__, __nodebug__))
_arm_rbit(unsigned int _Val) {
  return __builtin_arm_rbit(_Val);
}

static __inline__ unsigned int __attribute__((__always_inline__, __nodebug__))
_arm_clz(unsigned int _Val) {
  return __builtin_arm_clz(_Val);
}

static __inline__ unsigned int __attribute__((__always_inline__, __nodebug__))
_arm_rev(unsigned int _Val) {
  return __builtin_bswap32(_Val);
}

static __inline__ unsigned int __attribute__((__always_inline__, __nodebug__))
_arm_rev16(unsigned int _Val) {
  return ((_Val & 0x00FF00FFu) << 8) | ((_Val & 0xFF00FF00u) >> 8);
}

static __inline__ int __attribute__((__always_inline__, __nodebug__))
_arm_revsh(int _Val) {
  return (int)(short)__builtin_bswap16((unsigned short)_Val);
}

static __inline__ unsigned int __attribute__((__always_inline__, __nodebug__))
_arm_ubfx(unsigned int _Rn, unsigned int _Lsb, unsigned int _Width) {
  return (_Rn >> _Lsb) & ((_Width >= 32u) ? ~0u : ((1u << _Width) - 1u));
}

static __inline__ int __attribute__((__always_inline__, __nodebug__))
_arm_sbfx(int _Rn, unsigned int _Lsb, unsigned int _Width) {
  unsigned int _Shift = 32u - _Width;
  return (int)((unsigned int)_Rn << (_Shift - _Lsb)) >> _Shift;
}

static __inline__ unsigned int __attribute__((__always_inline__, __nodebug__))
_arm_bfc(unsigned int _Rd, unsigned int _Lsb, unsigned int _Width) {
  unsigned int _Mask = (_Width >= 32u) ? ~0u : (((1u << _Width) - 1u) << _Lsb);
  return _Rd & ~_Mask;
}

static __inline__ unsigned int __attribute__((__always_inline__, __nodebug__))
_arm_bfi(unsigned int _Rd, unsigned int _Rn, unsigned int _Lsb,
         unsigned int _Width) {
  unsigned int _Mask = (_Width >= 32u) ? ~0u : ((1u << _Width) - 1u);
  return (_Rd & ~(_Mask << _Lsb)) | ((_Rn & _Mask) << _Lsb);
}

#ifdef __cplusplus
}
#endif

#endif /* __ARMINTR_H */
#endif /* _MSC_VER */
