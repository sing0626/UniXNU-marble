/*
 * marble secondary CPU start through PSCI CPU_ON (post-v4 0008).
 *
 * A started core enters LowResetVectorBase with the MMU and caches off, so
 * every structure the reset vector and start_cpu read before enabling the MMU
 * is cleaned to the point of coherency first. cpu_start() already cleans the
 * target's cpu_data and CpuDataEntries slot; this cleans ResetHandlerData, the
 * whole CpuDataEntries table and every registered cpu_data (the reset vector
 * scans all of them), const_boot_args (BootArgs), and sysreg_restore and
 * cpu_ttep, which common_start reads for TCR and TTBR1. Page-table walks start only once
 * SCTLR.M and SCTLR.C are set together, so they are cacheable and coherent.
 */
#include <pexpert/arm64/board_config.h>

#if defined(MARBLE)
#include <arm64/marble_smp.h>
#include <arm/cpu_data_internal.h>
#include <arm/caches_internal.h>
#include <arm/machine_routines.h>
#include <arm/pmap.h>
#include <kern/misc_protos.h>

static uint64_t
marble_smc(uint64_t fn, uint64_t a1, uint64_t a2, uint64_t a3)
{
	register uint64_t x0 __asm__("x0") = fn;
	register uint64_t x1 __asm__("x1") = a1;
	register uint64_t x2 __asm__("x2") = a2;
	register uint64_t x3 __asm__("x3") = a3;
	__asm__ volatile ("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) :: "memory");
	return x0;
}

int32_t
marble_psci_version(void)
{
	return (int32_t)marble_smc(MARBLE_PSCI_VERSION, 0, 0, 0);
}

int32_t
marble_psci_affinity_info(uint64_t mpidr)
{
	return (int32_t)marble_smc(MARBLE_PSCI_AFFINITY_INFO_64, mpidr, 0, 0);
}

int32_t
marble_psci_cpu_on(uint64_t mpidr)
{
	flush_dcache((vm_offset_t)&ResetHandlerData, sizeof(ResetHandlerData), FALSE);
	flush_dcache((vm_offset_t)CpuDataEntries, sizeof(CpuDataEntries), FALSE);
	for (unsigned i = 0; i < MAX_CPUS; i++) {
		if (CpuDataEntries[i].cpu_data_vaddr != NULL) {
			flush_dcache((vm_offset_t)CpuDataEntries[i].cpu_data_vaddr, sizeof(cpu_data_t), FALSE);
		}
	}
	flush_dcache((vm_offset_t)BootArgs, sizeof(*BootArgs), FALSE);
	flush_dcache((vm_offset_t)&sysreg_restore, sizeof(sysreg_restore), FALSE);
	flush_dcache((vm_offset_t)&cpu_ttep, sizeof(cpu_ttep), FALSE);
	__asm__ volatile ("dsb sy" ::: "memory");

	uint64_t entry = ml_static_vtop((vm_offset_t)&LowResetVectorBase);
	int32_t status = (int32_t)marble_smc(MARBLE_PSCI_CPU_ON_64, mpidr, entry, 0);
	printf("MARBLE SMP: CPU_ON mpidr 0x%llx entry 0x%llx -> %d\n",
	    (unsigned long long)mpidr, (unsigned long long)entry, status);
	return status;
}
#endif /* MARBLE */
