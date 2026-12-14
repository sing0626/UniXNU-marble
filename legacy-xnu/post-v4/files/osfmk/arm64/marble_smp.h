/*
 * marble secondary CPU start through PSCI (post-v4 0008).
 *
 * The ADT lists more than one CPU only when the packer's --cpus N asks for it,
 * and the cpus=N boot-arg limits the topology, so cpus=1 keeps the single-CPU
 * boot path unchanged.
 */
#ifndef _ARM64_MARBLE_SMP_H_
#define _ARM64_MARBLE_SMP_H_

#include <stdint.h>

#define MARBLE_PSCI_VERSION       0x84000000U
#define MARBLE_PSCI_CPU_ON_64     0xC4000003U
#define MARBLE_PSCI_AFFINITY_INFO_64 0xC4000004U
#define MARBLE_PSCI_ALREADY_ON    (-4)

/* EPSS frequency LUT row (post-v4 0010, MiCode 48952ed qcom-cpufreq-hw.c): source 31:30, core count 18:16, L value 7:0. */
#define MARBLE_EPSS_XO_KHZ        19200U    /* RPMh CXO */
#define MARBLE_EPSS_ALT_KHZ       300000U   /* GPLL0 600 MHz / 2 when the source is 0 */
static inline uint32_t
marble_epss_khz(uint32_t lut)
{
	return (lut >> 30) != 0 ? (lut & 0xff) * MARBLE_EPSS_XO_KHZ : MARBLE_EPSS_ALT_KHZ;
}
/* A row whose core count differs from the domain's cores is a boost entry. */
static inline int
marble_epss_boost(uint32_t lut, uint32_t cores)
{
	return ((lut >> 16) & 7) != cores;
}

__BEGIN_DECLS
/* Clean what the MMU-off reset path reads, then PSCI CPU_ON at LowResetVectorBase; returns the PSCI status. */
int32_t marble_psci_cpu_on(uint64_t mpidr);
int32_t marble_psci_version(void);
/* PSCI AFFINITY_INFO for one core: 0 on, 1 off, 2 on pending, negative error (post-v4 0009). */
int32_t marble_psci_affinity_info(uint64_t mpidr);
/* marble_autotest.c: blocking userdata log flush; 0 while the log is not writable yet (post-v4 0009). */
int marble_autotest_sync(void);
/* marble_cpufreq boot-arg: 1 logs the EPSS CPU frequency domains, 2 also requests their top entry (post-v4 0010). */
void marble_cpufreq_init(void);
/* post-v4 0014: timer and IPI interrupt counts per CPU, counted in sleh_irq. marble_irqstat=1 logs them
 * every 10 s (autotest flush) with each CPU's next programmed timer deadline relative to now. */
#define MARBLE_IRQSTAT_CPUS 8
extern uint32_t marble_irq_count[MARBLE_IRQSTAT_CPUS][2];
void marble_irqstat_log(void);
__END_DECLS

#endif /* _ARM64_MARBLE_SMP_H_ */
