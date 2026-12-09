/*
 * Device paths. On the Tolino HP(p) is p itself. In the PC build
 * (TOLINO_HOST) every Tolino path (/sys, /run, /etc, /usr/local/share,
 * /var/lib) is moved below $TOLINO_SIM (default ~/.tolino-sim), so the
 * UI and tolino-carlink can run on a development machine.
 */
#ifndef TOLINO_HOSTPATH_H
#define TOLINO_HOSTPATH_H

#ifdef TOLINO_HOST
const char *host_path(const char *p);
#define HP(p) host_path(p)
#else
#define HP(p) (p)
#endif

#endif
