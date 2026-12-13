/* Host check: EPSS LUT row decoding used by marble_cpufreq (post-v4 0010). */
#include <assert.h>
#include <stdio.h>
#include "marble_smp.h"

int
main(void)
{
	/* Source 1, L value 0x24: 36 x 19.2 MHz. Source 0 rows run from the 300 MHz alternate clock. */
	assert(marble_epss_khz(0x40000024u) == 691200u);
	assert(marble_epss_khz(0x00000024u) == 300000u);
	assert(marble_epss_khz(0xc00000ffu) == 4896000u);
	/* Core count 18:16: four cores is a normal row for domain 0, a boost row for the 1-core domain. */
	assert(!marble_epss_boost(0x40040024u, 4));
	assert(marble_epss_boost(0x40040024u, 1));
	assert(marble_epss_boost(0x40010024u, 4));
	puts("marble_smp: PASS");
	return 0;
}
