; REQUIRES: riscv-registered-target
; RUN: llc -mtriple=riscv32 -mattr=+gpr32v -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=riscv32 -mattr=+gpr32v -global-isel -global-isel-abort=1 -verify-machineinstrs < %s | FileCheck %s
;
; A broadcast which cannot fold into a generated instruction still needs a
; scalar fallback. Both selectors must handle byte and halfword GPR vectors.

define void @splat_byte(ptr %out, i32 %src) {
; CHECK-LABEL: splat_byte:
; CHECK: sw
; CHECK: ret
  %lane = trunc i32 %src to i8
  %one = insertelement <4 x i8> poison, i8 %lane, i32 0
  %all = shufflevector <4 x i8> %one, <4 x i8> poison, <4 x i32> zeroinitializer
  store <4 x i8> %all, ptr %out, align 4
  ret void
}

define void @splat_halfword(ptr %out, i32 %src) {
; CHECK-LABEL: splat_halfword:
; CHECK: sw
; CHECK: ret
  %lane = trunc i32 %src to i16
  %one = insertelement <2 x i16> poison, i16 %lane, i32 0
  %all = shufflevector <2 x i16> %one, <2 x i16> poison, <2 x i32> zeroinitializer
  store <2 x i16> %all, ptr %out, align 4
  ret void
}
