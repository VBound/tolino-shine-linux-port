/* PC build: Tolino paths below $TOLINO_SIM (see hostpath.h) */
#include "hostpath.h"

#include <stdio.h>
#include <stdlib.h>

const char *host_path(const char *p)
{
	static char buf[8][512];
	static int i;
	const char *root = getenv("TOLINO_SIM"), *home = getenv("HOME");
	char *b = buf[i++ % 8];

	if (root && *root)
		snprintf(b, sizeof(buf[0]), "%s%s", root, p);
	else
		snprintf(b, sizeof(buf[0]), "%s/.tolino-sim%s", home ? home : ".", p);
	return b;
}
