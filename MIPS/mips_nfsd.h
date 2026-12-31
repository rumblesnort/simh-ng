/* mips_nfsd.h: Clean-room in-simulator SLiRP UDP NFSv2/MOUNTv1/PORTMAPv2
                responder backed by HOSTFS

   Copyright (c) 2026, rumblesnort (github.com/rumblesnort/simh-ng)
   SPDX-License-Identifier: BSD-3-Clause

   Redistribution and use in source and binary forms, with or without
   modification, are permitted provided that the following conditions are met:

   1. Redistributions of source code must retain the above copyright notice,
      this list of conditions and the following disclaimer.
   2. Redistributions in binary form must reproduce the above copyright notice,
      this list of conditions and the following disclaimer in the documentation
      and/or other materials provided with the distribution.
   3. Neither the name of the copyright holder nor the names of its
      contributors may be used to endorse or promote products derived from
      this software without specific prior written permission.

   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
   AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
   IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
   ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
   LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
   CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
   SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
   INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
   CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
   ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
   POSSIBILITY OF SUCH DAMAGE.

   Clean-Room Protocol Sources:
     [RFC1057]  Sun Microsystems, RPC: Remote Procedure Call Protocol Spec v2
     [RFC1014]  Sun Microsystems, XDR: External Data Representation Standard
     [RFC4506]  M. Eisler, XDR: External Data Representation Standard (updated)
     [RFC1094]  Sun Microsystems, NFS: Network File System Protocol Spec v2
                (incl. Appendix A: Mount Protocol Spec v1)
     [RFC1833]  R. Srinivasan, Binding Protocols for ONC RPC Version 2 (Portmap)
*/

#ifndef _MIPS_NFSD_H_
#define _MIPS_NFSD_H_ 0

#include "mips_defs.h"

/* Intercept outgoing guest Ethernet frame right before eth_write().
   Returns TRUE if the frame was an IPv4 UDP packet to 10.0.2.2 ports
   111 (Portmap v2), 2048 (MOUNT v1/v2), or 2049 (NFS v2) and was handled
   locally against the attached HOSTFS directory.
   The deliver_rx callback is always invoked without holding nfsd_lock. */
t_bool mips_nfsd_handle_tx(const uint8 *pkt, uint32 pkt_len,
                           void (*deliver_rx)(const uint8 *frame, uint32 flen));

#endif /* _MIPS_NFSD_H_ */
