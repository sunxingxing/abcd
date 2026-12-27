// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

.text
.macro function name
.global \name
.type \name,%function
\name:
.endm
function application_start
  sub sp,sp,#320
  mov x0,sp
  bl run
  mov x0,#1
  mov x1,sp
  mov x2,#320
  mov x8,#64
  svc #0
  cmp x0,#320
  cset x0,ne
  mov x8,#93
  svc #0
.size application_start,.-application_start

function allocate_pages
  mov x1,x0
  mov x0,#0
  mov x2,#3
  mov x3,#34
  mov x4,#-1
  mov x5,#0
  mov x8,#222
  svc #0
  cmp x0,#0
  csel x0,x0,xzr,ge
  ret
.size allocate_pages,.-allocate_pages

function release_pages
  mov x8,#215
  svc #0
  cbnz x0,1f
  ret
1:
  mov x0,#2
  mov x8,#93
  svc #0
.size release_pages,.-release_pages
