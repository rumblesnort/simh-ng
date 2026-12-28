/* alpha_mmu.c - Alpha memory management simulator

   Copyright (c) 2003-2006, Robert M Supnik

   Permission is hereby granted, free of charge, to any person obtaining a
   copy of this software and associated documentation files (the "Software"),
   to deal in the Software without restriction, including without limitation
   the rights to use, copy, modify, merge, publish, distribute, sublicense,
   and/or sell copies of the Software, and to permit persons to whom the
   Software is furnished to do so, subject to the following conditions:

   The above copyright notice and this permission notice shall be included in
   all copies or substantial portions of the Software.

   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
   ROBERT M SUPNIK BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
   IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
   CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

   Except as contained in this notice, the name of Robert M Supnik shall not be
   used in advertising or otherwise to promote the sale, use or other dealings
   in this Software without prior written authorization from Robert M Supnik.

   This module contains the routines for

        ReadB,W,L,Q     -       read aligned virtual
        ReadAccL,Q      -       read aligned virtual, special access check
        ReadPB,W,L,Q    -       read aligned physical
        WriteB,W,L,Q    -       write aligned virtual
        WriteAccL,Q     -       write aligned virtual, special access check
        WritePB,W,L,Q   -       write aligned physical

   The TLB is organized for optimum lookups and is broken up into three fields:

        tag             VA<42:13> for an 8KB page system
        pte             PTE<31:0>, <31:16> are zero; FOE, FOR, FOW stored inverted
        pfn             PFN<31:0> left shifted by page size

   The inversion of FOE, FOR, FOW means that all checked bits must be one
   for a reference to proceed.

   All Alpha implementations provide support for a 43b superpage for Unix,
   and a 32b superpage for NT:

   43b superpage                0xFFFFFC0000000000:0xFFFFFDFFFFFFFFFF
   32b superpage                0xFFFFFFFF80000000:0xFFFFFFFFBFFFFFFF
*/

#include "alpha_defs.h"

extern t_uint64 trans_i (t_uint64 va);
extern t_uint64 trans_d (t_uint64 va, uint32 acc);

extern t_uint64 *M;
extern t_uint64 p1;
extern uint32 pal_mode, dmapen;
extern uint32 cm_eacc, cm_racc, cm_wacc;
extern uint32 itlb_asn, dtlb_asn, itlb_cm, dtlb_cm;
extern jmp_buf save_env;
extern UNIT cpu_unit;

/* PERF [Portable C: macOS ARM64, Linux ARM64, Linux x86_64]: 1024-entry
   direct-mapped micro-TLB + 8 KB ifetch_page cache with generation-counter
   invalidation and (asn, cm, ASM/KSEG) tagging in pad. */
ALPHA_UTLB_ENTRY alpha_utlb_ifetch[ALPHA_UTLB_SIZE];
ALPHA_UTLB_ENTRY alpha_utlb_read[ALPHA_UTLB_SIZE];
ALPHA_UTLB_ENTRY alpha_utlb_write[ALPHA_UTLB_SIZE];
ALPHA_IFETCH_PAGE alpha_ifetch_page;
uint32 alpha_utlb_igen = 1u;
uint32 alpha_utlb_dgen = 1u;
uint32 alpha_last_i_utlb_flags = 0u;
uint32 alpha_last_d_utlb_flags = 0u;

void alpha_utlb_flush_i (void)
{
alpha_utlb_igen++;
if (alpha_utlb_igen == 0u) {
    alpha_utlb_igen = 1u;
    memset (alpha_utlb_ifetch, 0, sizeof (alpha_utlb_ifetch));
    }
alpha_ifetch_page.valid = 0u;
}

void alpha_utlb_flush_d (void)
{
alpha_utlb_dgen++;
if (alpha_utlb_dgen == 0u) {
    alpha_utlb_dgen = 1u;
    memset (alpha_utlb_read, 0, sizeof (alpha_utlb_read));
    memset (alpha_utlb_write, 0, sizeof (alpha_utlb_write));
    }
}

void alpha_utlb_flush (void)
{
alpha_utlb_flush_i ();
alpha_utlb_flush_d ();
}

/* Targeted GH-aware invalidation: walks 1 << (3 * gh) pages for GH 0..2
   (1/8/64 entries); falls back to generation bump for GH=3 (512 pages / 4 MB). */
void alpha_utlb_inval_i_va (t_uint64 va, uint32 gh_mask)
{
t_uint64 base;
uint32 count = gh_mask + 1u;
uint32 k;

if ((va & 0xFFFFF80000000000ULL) == 0ULL && (va & (1ULL << 42)) != 0ULL)
    va |= 0xFFFFF80000000000ULL;
base = (va >> ALPHA_PAGE_SHIFT) & ~((t_uint64) gh_mask);
if (count >= 512u || count >= ALPHA_UTLB_SIZE) {
    alpha_utlb_flush_i ();
    return;
    }
for (k = 0; k < count; k++) {
    t_uint64 vp = (base + (t_uint64) k) << ALPHA_PAGE_SHIFT;
    uint32 idx = (uint32) ((base + (t_uint64) k) & ALPHA_UTLB_MASK);
    if (alpha_utlb_ifetch[idx].vpn_tag == vp)
        alpha_utlb_ifetch[idx].gen = 0u;
    if (alpha_ifetch_page.valid && (alpha_ifetch_page.vpage_base == vp))
        alpha_ifetch_page.valid = 0u;
    }
}

void alpha_utlb_inval_d_va (t_uint64 va, uint32 gh_mask)
{
t_uint64 base;
uint32 count = gh_mask + 1u;
uint32 k;

if ((va & 0xFFFFF80000000000ULL) == 0ULL && (va & (1ULL << 42)) != 0ULL)
    va |= 0xFFFFF80000000000ULL;
base = (va >> ALPHA_PAGE_SHIFT) & ~((t_uint64) gh_mask);
if (count >= 512u || count >= ALPHA_UTLB_SIZE) {
    alpha_utlb_flush_d ();
    return;
    }
for (k = 0; k < count; k++) {
    t_uint64 vp = (base + (t_uint64) k) << ALPHA_PAGE_SHIFT;
    uint32 idx = (uint32) ((base + (t_uint64) k) & ALPHA_UTLB_MASK);
    if (alpha_utlb_read[idx].vpn_tag == vp)
        alpha_utlb_read[idx].gen = 0u;
    if (alpha_utlb_write[idx].vpn_tag == vp)
        alpha_utlb_write[idx].gen = 0u;
    }
}

static inline t_uint64 alpha_utlb_translate_d (t_uint64 va, uint32 acc,
                                               ALPHA_UTLB_ENTRY *tbl)
{
t_uint64 vpage = va & ~ALPHA_PAGE_MASK;
uint32 idx = (uint32) ((va >> ALPHA_PAGE_SHIFT) & ALPHA_UTLB_MASK);
ALPHA_UTLB_ENTRY *e = &tbl[idx];
t_uint64 pa, ppage;

if (ALPHA_UTLB_MATCH (e, alpha_utlb_dgen, dtlb_asn, dtlb_cm, vpage))
    return e->phys_page | (va & ALPHA_PAGE_MASK);

alpha_last_d_utlb_flags = 0u;
pa = trans_d (va, acc);
ppage = pa & ~ALPHA_PAGE_MASK;
e->vpn_tag = vpage;
e->phys_page = ppage;
if (ADDR_IS_MEM (ppage) && ((ppage + ALPHA_PAGE_SIZE) <= MEMSIZE) &&
    !((tbl == alpha_utlb_write) && alpha_jit_is_code_page (ppage)))
    e->host_page = (uint8 *) M + ppage;
else
    e->host_page = NULL;
e->pad = ALPHA_UTLB_TAG (dtlb_asn, dtlb_cm, alpha_last_d_utlb_flags);
e->gen = alpha_utlb_dgen;
return pa;
}

/* Read virtual aligned

   Inputs:
        va      =       virtual address
   Output:
        returned data, right justified
*/

t_uint64 ReadB (t_uint64 va)
{
t_uint64 pa;

if (dmapen) pa = alpha_utlb_translate_d (va, cm_racc, alpha_utlb_read);
else pa = va;
return ReadPB (pa);
}

t_uint64 ReadW (t_uint64 va)
{
t_uint64 pa;

if (va & 1) ABORT1 (va, EXC_ALIGN);                     /* must be W aligned */
if (dmapen) pa = alpha_utlb_translate_d (va, cm_racc, alpha_utlb_read);
else pa = va;
return ReadPW (pa);
}

t_uint64 ReadL (t_uint64 va)
{
t_uint64 pa;

if (va & 3) ABORT1 (va, EXC_ALIGN);                     /* must be L aligned */
if (dmapen) pa = alpha_utlb_translate_d (va, cm_racc, alpha_utlb_read);
else pa = va;
return ReadPL (pa);
}

t_uint64 ReadQ (t_uint64 va)
{
t_uint64 pa;

if (va & 7) ABORT1 (va, EXC_ALIGN);                     /* must be Q aligned */
if (dmapen) pa = alpha_utlb_translate_d (va, cm_racc, alpha_utlb_read);
else pa = va;
return ReadPQ (pa);
}

/* Read with generalized access controls - used by PALcode */

t_uint64 ReadAccL (t_uint64 va, uint32 acc)
{
t_uint64 pa;

if (va & 3) ABORT1 (va, EXC_ALIGN);                     /* must be L aligned */
if (dmapen) pa = trans_d (va, acc);                     /* mapping on? */
else pa = va;
return ReadPL (pa);
}

t_uint64 ReadAccQ (t_uint64 va, uint32 acc)
{
t_uint64 pa;

if (va & 7) ABORT1 (va, EXC_ALIGN);                     /* must be Q aligned */
if (dmapen) pa = trans_d (va, acc);                     /* mapping on? */
else pa = va;
return ReadPQ (pa);
}

/* Read instruction (slow path; populates 8 KB ifetch_page cache) */

uint32 ReadI_slow (t_uint64 va)
{
t_uint64 pa, vpage, ppage;

va &= ~((t_uint64) 3);

if (!pal_mode) {
    vpage = va & ~ALPHA_PAGE_MASK;
    uint32 idx = (uint32) ((va >> ALPHA_PAGE_SHIFT) & ALPHA_UTLB_MASK);
    ALPHA_UTLB_ENTRY *e = &alpha_utlb_ifetch[idx];
    if (ALPHA_UTLB_MATCH (e, alpha_utlb_igen, itlb_asn, itlb_cm, vpage)) {
        ppage = e->phys_page;
        pa = ppage | (va & ALPHA_PAGE_MASK);
        }
    else {
        alpha_last_i_utlb_flags = 0u;
        pa = trans_i (va);
        ppage = pa & ~ALPHA_PAGE_MASK;
        e->vpn_tag = vpage;
        e->phys_page = ppage;
        e->host_page = (ADDR_IS_MEM (ppage) && ((ppage + ALPHA_PAGE_SIZE) <= MEMSIZE))
            ? ((uint8 *) M + ppage) : NULL;
        e->pad = ALPHA_UTLB_TAG (itlb_asn, itlb_cm, alpha_last_i_utlb_flags);
        e->gen = alpha_utlb_igen;
        }
    }
else {
    vpage = va & ~ALPHA_PAGE_MASK;
    pa = va;
    ppage = pa & ~ALPHA_PAGE_MASK;
    }

if (ADDR_IS_MEM (ppage) && ((ppage + ALPHA_PAGE_SIZE) <= MEMSIZE)) {
    alpha_ifetch_page.vpage_base = vpage;
    alpha_ifetch_page.ppage_base = ppage;
    alpha_ifetch_page.host_page = (const uint8 *) M + ppage;
    alpha_ifetch_page.gen = alpha_utlb_igen;
    alpha_ifetch_page.valid = 1u;
    }
return (uint32) ReadPL (pa);
}

/* Write virtual aligned

   Inputs:
        va      =       virtual address
        val     =       data to be written, right justified in 32b or 64b
   Output:
        none
*/

void WriteB (t_uint64 va, t_uint64 dat)
{
t_uint64 pa;

if (dmapen) pa = alpha_utlb_translate_d (va, cm_wacc, alpha_utlb_write);
else pa = va;
WritePB (pa, dat);
return;
}

void WriteW (t_uint64 va, t_uint64 dat)
{
t_uint64 pa;

if (va & 1) ABORT1 (va, EXC_ALIGN);                     /* must be W aligned */
if (dmapen) pa = alpha_utlb_translate_d (va, cm_wacc, alpha_utlb_write);
else pa = va;
WritePW (pa, dat);
return;
}

void WriteL (t_uint64 va, t_uint64 dat)
{
t_uint64 pa;

if (va & 3) ABORT1 (va, EXC_ALIGN);                     /* must be L aligned */
if (dmapen) pa = alpha_utlb_translate_d (va, cm_wacc, alpha_utlb_write);
else pa = va;
WritePL (pa, dat);
return;
}

void WriteQ (t_uint64 va, t_uint64 dat)
{
t_uint64 pa;

if (va & 7) ABORT1 (va, EXC_ALIGN);                     /* must be Q aligned */
if (dmapen) pa = alpha_utlb_translate_d (va, cm_wacc, alpha_utlb_write);
else pa = va;
WritePQ (pa, dat);
return;
}

/* Write with generalized access controls - used by PALcode */

void WriteAccL (t_uint64 va, t_uint64 dat, uint32 acc)
{
t_uint64 pa;

if (va & 3) ABORT1 (va, EXC_ALIGN);                     /* must be L aligned */
if (dmapen) pa = trans_d (va, acc);                     /* mapping on? */
else pa = va;
WritePL (pa, dat);
return;
}

void WriteAccQ (t_uint64 va, t_uint64 dat, uint32 acc)
{
t_uint64 pa;

if (va & 7) ABORT1 (va, EXC_ALIGN);                     /* must be Q aligned */
if (dmapen) pa = trans_d (va, acc);                     /* mapping on? */
else pa = va;
WritePQ (pa, dat);
return;
}

/* ReadPB..WritePQ are static inline in alpha_defs.h */

