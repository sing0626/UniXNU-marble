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
#include <kern/clock.h>
#include <arm/rtclock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>

uint32_t marble_irq_count[MARBLE_IRQSTAT_CPUS][2];

/* A deadline far in the past on an idle CPU means its timer interrupt did not arrive. */
void
marble_irqstat_log(void)
{
	const uint64_t now = mach_absolute_time();
	for (unsigned int i = 0; i < MARBLE_IRQSTAT_CPUS && i < ml_get_cpu_count(); i++) {
		cpu_data_t *cdp = cpu_datap((int)i);
		if (cdp == NULL) {
			continue;
		}
		const uint64_t pop = cdp->rtcPop;
		uint64_t ns = 0;
		if (pop != EndOfAllTime) {
			absolutetime_to_nanoseconds(pop >= now ? pop - now : now - pop, &ns);
		}
		printf("MARBLE IRQSTAT: cpu %u timer %u ipi %u next %s%llu ms\n", i, marble_irq_count[i][0], marble_irq_count[i][1],
		    pop == EndOfAllTime ? "none " : (pop >= now ? "+" : "-"), ns / 1000000ULL);
	}
}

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

/*
 * post-v4 0010: EPSS CPU frequency domains. Nothing in this kernel votes a CPU
 * performance state, so the cores run at whatever the boot firmware left.
 * Layout: live DT qcom,cpufreq-hw-epss (freq-domain0..2 at 0x17d91000 + 0x1000 * d,
 * pdmem-domain0..2 at 0x17d09804 + 4 * d, qcom,lut-row-size 4, xo = RPMh CXO);
 * offsets and LUT decoding from MiCode 48952ed drivers/cpufreq/qcom-cpufreq-hw.c
 * (epss_std_offsets, qcom_cpufreq_hw_read_lut, qcom_cpufreq_hw_target_index).
 * marble_cpufreq=1 logs each domain's table and current state; =2 also requests
 * the highest entry valid for all of the domain's cores (rows with a smaller
 * core count are boost entries, which the Linux driver leaves off by default).
 */
#define MARBLE_EPSS_DOMAIN(d)     (0x17d91000ULL + 0x1000ULL * (d))
#define MARBLE_EPSS_PDMEM         0x17d09804ULL
#define MARBLE_EPSS_DOMAIN_STATE  0x020
#define MARBLE_EPSS_FREQ_LUT      0x100
#define MARBLE_EPSS_PERF_STATE    0x320
#define MARBLE_EPSS_LUT_ROWS      40

void
marble_cpufreq_init(void)
{
	uint32_t mode = 0;
	if (!PE_parse_boot_argn("marble_cpufreq", &mode, sizeof(mode)) || mode == 0) {
		return;
	}
	static const uint32_t cores[3] = { 4, 3, 1 };  /* DT cpu freq-domain 0: cpu0-3, 1: cpu4-6, 2: cpu7 */
	volatile uint32_t *pdmem = mode >= 2 ? (volatile uint32_t *)ml_io_map(MARBLE_EPSS_PDMEM, 12) : NULL;
	for (unsigned d = 0; d < 3; d++) {
		volatile uint32_t *base = (volatile uint32_t *)ml_io_map(MARBLE_EPSS_DOMAIN(d), 0x1000);
		if (base == NULL) {
			printf("MARBLE CPUFREQ: domain %u map failed\n", d);
			continue;
		}
		char list[MARBLE_EPSS_LUT_ROWS * 7];
		size_t used = 0;
		uint32_t rows = 0, prev = 0, top = 0, top_khz = 0;
		for (unsigned i = 0; i < MARBLE_EPSS_LUT_ROWS; i++) {
			uint32_t lut = base[(MARBLE_EPSS_FREQ_LUT + 4 * i) / 4];
			uint32_t khz = marble_epss_khz(lut);
			if (i > 0 && khz == prev) {
				break;      /* two equal rows end the table */
			}
			bool boost = marble_epss_boost(lut, cores[d]);
			used += snprintf(list + used, sizeof(list) - used, " %u%s", khz / 1000, boost ? "b" : "");
			if (!boost) {
				top = i;
				top_khz = khz;
			}
			prev = khz;
			rows = i + 1;
		}
		uint32_t state = base[MARBLE_EPSS_DOMAIN_STATE / 4] & 0xff;
		printf("MARBLE CPUFREQ: domain %u now %u MHz perf_state %u, %u rows (MHz):%s\n",
		    d, state * MARBLE_EPSS_XO_KHZ / 1000, base[MARBLE_EPSS_PERF_STATE / 4], rows, list);
		if (pdmem != NULL && top_khz != 0) {
			pdmem[d] = top;
			base[MARBLE_EPSS_PERF_STATE / 4] = top;
			__asm__ volatile ("dsb sy" ::: "memory");
			delay(2000);
			printf("MARBLE CPUFREQ: domain %u requested index %u (%u MHz), now %u MHz\n",
			    d, top, top_khz / 1000, (base[MARBLE_EPSS_DOMAIN_STATE / 4] & 0xff) * MARBLE_EPSS_XO_KHZ / 1000);
		}
	}
}
#endif /* MARBLE */
