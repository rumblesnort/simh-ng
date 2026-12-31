/*
 * Copyright (c) 2026 rumblesnort (github.com/rumblesnort/simh-ng)
 * SPDX-License-Identifier: BSD-3-Clause
 */

/* alpha_nfsd.h: Clean-room in-simulator SLiRP UDP NFSv2/MOUNTv1/PORTMAPv2
 * responder backed by HOSTFS (10.0.2.2:/hostfs, /host, /).
 *
 * Clean-Room Protocol Sources:
 *   [RFC1057]  Sun Microsystems, RPC: Remote Procedure Call Protocol Spec v2
 *   [RFC1014]  Sun Microsystems, XDR: External Data Representation Standard
 *   [RFC4506]  M. Eisler, XDR: External Data Representation Standard (updated)
 *   [RFC1094]  Sun Microsystems, NFS: Network File System Protocol Spec v2
 *              (incl. Appendix A: Mount Protocol Spec v1)
 *   [RFC1833]  R. Srinivasan, Binding Protocols for ONC RPC Version 2 (Portmap)
 */

#ifndef ALPHA_NFSD_H
#define ALPHA_NFSD_H

#include "alpha_defs.h"

typedef void (*alpha_nfsd_rx_fn) (void *ctx, const uint8 *frame, uint32 flen);

/* Intercept an outgoing guest Ethernet frame right before eth_write().
 * Returns TRUE if the frame was an IPv4 UDP packet to 10.0.2.2 on port
 * 111 (portmap), 2048 (mount), or 2049 (nfs) and was handled locally.
 * Internal leaf lock nfsd_lock is always released before deliver_rx() runs. */
t_bool alpha_nfsd_handle_tx (const uint8 *pkt, uint32 pkt_len,
                             alpha_nfsd_rx_fn deliver_rx, void *ctx);

#endif /* ALPHA_NFSD_H */
