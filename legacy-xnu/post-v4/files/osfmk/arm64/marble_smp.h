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
#define MARBLE_PSCI_ALREADY_ON    (-4)

__BEGIN_DECLS
/* Clean what the MMU-off reset path reads, then PSCI CPU_ON at LowResetVectorBase; returns the PSCI status. */
int32_t marble_psci_cpu_on(uint64_t mpidr);
int32_t marble_psci_version(void);
__END_DECLS

#endif /* _ARM64_MARBLE_SMP_H_ */
