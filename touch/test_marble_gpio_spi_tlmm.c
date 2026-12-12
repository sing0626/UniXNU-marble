/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "marble_gpio_spi_tlmm.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { WORDS = 0x6000u / sizeof(uint32_t), MAX_WRITES = 64u };

typedef struct {
	uint32_t words[WORDS];
	uint32_t write_offsets[MAX_WRITES];
	unsigned writes;
	unsigned fail_write_number;
	unsigned fail_write_number2;
	unsigned drop_write_number;
	unsigned acquire_count;
	unsigned release_count;
	unsigned delay_count;
	int fail_release;
} mock_t;

static int
mock_read(void *context, uint32_t offset, uint32_t *value)
{
	mock_t *mock = context;
	if (offset >= sizeof(mock->words) || (offset & 3u) != 0u || value == NULL)
		return -1;
	*value = mock->words[offset / 4u];
	return 0;
}

static int
mock_write(void *context, uint32_t offset, uint32_t value)
{
	mock_t *mock = context;
	if (offset >= sizeof(mock->words) || (offset & 3u) != 0u ||
	    mock->writes >= MAX_WRITES)
		return -1;
	mock->write_offsets[mock->writes++] = offset;
	if (mock->fail_write_number == mock->writes ||
	    mock->fail_write_number2 == mock->writes)
		return -1;
	if (mock->drop_write_number == mock->writes)
		return 0;
	mock->words[offset / 4u] = value;
	return 0;
}

static int
mock_delay(void *context, unsigned us)
{
	mock_t *mock = context;
	(void)us;
	mock->delay_count++;
	return 0;
}

static int
mock_acquire(void *context)
{
	((mock_t *)context)->acquire_count++;
	return 0;
}

static int
mock_release(void *context)
{
	mock_t *mock = context;
	mock->release_count++;
	return mock->fail_release ? -1 : 0;
}

static const marble_gpio_spi_tlmm_callbacks callbacks = {
	mock_read, mock_write, mock_delay, mock_acquire, mock_release
};

static uint32_t *
word(mock_t *mock, uint32_t offset)
{
	assert(offset < sizeof(mock->words));
	return &mock->words[offset / 4u];
}

static void
init_mock(mock_t *mock)
{
	memset(mock, 0, sizeof(*mock));
	for (unsigned pin = 16; pin <= 21; ++pin) {
		uint32_t cfg = MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(pin);
		uint32_t io = MARBLE_GPIO_SPI_TLMM_IO_OFFSET(pin);
		*word(mock, cfg) = 0xa5c30000u | ((pin & 0xfu) << 8) |
		    (1u << 2) | (1u << 6); /* unrelated bits, qup4 mux, drive. */
		*word(mock, io) = 0x5a5a0000u | 1u; /* preserve input and reserved bits. */
	}
	/* Reset is already GPIO output high and the sampled pin is high. */
	*word(mock, MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(20)) = 0x81c00003u | 0x200u;
	*word(mock, MARBLE_GPIO_SPI_TLMM_IO_OFFSET(20)) = 0x40000003u;
	/* IRQ is already GPIO input with DTS active-state pull-up. */
	*word(mock, MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(21)) = 0x82d00003u;
	*word(mock, MARBLE_GPIO_SPI_TLMM_IO_OFFSET(21)) = 0x30000001u;
}

static void
assert_only_bus_pins_written(const mock_t *mock)
{
	for (unsigned i = 0; i < mock->writes; ++i) {
		int found = 0;
		for (unsigned pin = 16; pin <= 19; ++pin) {
			if (mock->write_offsets[i] == MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(pin) ||
			    mock->write_offsets[i] == MARBLE_GPIO_SPI_TLMM_IO_OFFSET(pin))
				found = 1;
		}
		assert(found);
	}
}

static void
assert_restored(const mock_t *mock, const uint32_t original_cfg[4],
	const uint32_t original_latch[4])
{
	for (unsigned i = 0; i < 4; ++i) {
		unsigned pin = 16u + i;
		uint32_t cfg = *word((mock_t *)mock,
		    MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(pin));
		uint32_t io = *word((mock_t *)mock,
		    MARBLE_GPIO_SPI_TLMM_IO_OFFSET(pin));
		assert((cfg & 0x23cu) == (original_cfg[i] & 0x23cu));
		assert((cfg & ~0x23cu) == (original_cfg[i] & ~0x23cu));
		assert((io & 2u) == original_latch[i]);
		assert((io & ~2u) == 0x5a5a0001u);
	}
}

static void
test_offsets_and_success_restore(void)
{
	mock_t mock;
	marble_gpio_spi_tlmm tlmm;
	uint32_t original_cfg[4], original_latch[4];
	unsigned bit = 99;
	init_mock(&mock);
	for (unsigned i = 0; i < 4; ++i) {
		unsigned pin = 16u + i;
		original_cfg[i] = *word(&mock, MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(pin));
		original_latch[i] = *word(&mock,
		    MARBLE_GPIO_SPI_TLMM_IO_OFFSET(pin)) & 2u;
	}
	marble_gpio_spi_tlmm_init(&tlmm, &callbacks, &mock);
	assert(MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(16) == 0u);
	assert(MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(21) == 0x5000u);
	assert(marble_gpio_spi_tlmm_ops.begin(&tlmm) == 0);
	assert(mock.acquire_count == 1 && mock.release_count == 0);
	assert((*word(&mock, MARBLE_GPIO_SPI_TLMM_IO_OFFSET(19)) & 2u) != 0u);
	assert((*word(&mock, MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(19)) & 0x23cu) == 0x200u);
	assert((*word(&mock, MARBLE_GPIO_SPI_TLMM_IO_OFFSET(18)) & 2u) == 0u);
	assert((*word(&mock, MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(18)) & 0x23cu) == 0x200u);
	assert((*word(&mock, MARBLE_GPIO_SPI_TLMM_IO_OFFSET(17)) & 2u) == 0u);
	assert((*word(&mock, MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(17)) & 0x23cu) == 0x200u);
	assert((*word(&mock, MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(16)) & 0x23cu) == 0u);
	*word(&mock, MARBLE_GPIO_SPI_TLMM_IO_OFFSET(16)) |= 1u;
	assert(marble_gpio_spi_tlmm_ops.sample_miso(&tlmm, &bit) == 0 && bit == 1u);
	assert(marble_gpio_spi_tlmm_ops.delay_us(&tlmm, 2) == 0);
	assert(marble_gpio_spi_tlmm_ops.set_output(&tlmm, MARBLE_GPIO_SPI_CS, 0) == 0);
	assert(marble_gpio_spi_tlmm_ops.end(&tlmm) == 0);
	assert(mock.release_count == 1 && mock.delay_count == 1);
	assert_restored(&mock, original_cfg, original_latch);
	assert((*word(&mock, MARBLE_GPIO_SPI_TLMM_IO_OFFSET(16)) & 1u) != 0u);
	assert_only_bus_pins_written(&mock);
}

static void
test_bad_preflight_has_no_writes(void)
{
	for (unsigned scenario = 0; scenario < 2; ++scenario) {
		mock_t mock;
		marble_gpio_spi_tlmm tlmm;
		init_mock(&mock);
		if (scenario == 0)
			*word(&mock, MARBLE_GPIO_SPI_TLMM_IO_OFFSET(20)) &= ~1u;
		else
			*word(&mock, MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(21)) &= ~3u;
		marble_gpio_spi_tlmm_init(&tlmm, &callbacks, &mock);
		assert(marble_gpio_spi_tlmm_ops.begin(&tlmm) != 0);
		assert(mock.writes == 0);
		assert(mock.acquire_count == 1 && mock.release_count == 1);
		assert(tlmm.acquired == 0 && tlmm.snapshot_valid == 0);
	}
	{
		mock_t mock;
		marble_gpio_spi_tlmm tlmm;
		init_mock(&mock);
		*word(&mock, MARBLE_GPIO_SPI_TLMM_IO_OFFSET(18)) = UINT32_MAX;
		marble_gpio_spi_tlmm_init(&tlmm, &callbacks, &mock);
		assert(marble_gpio_spi_tlmm_ops.begin(&tlmm) != 0);
		assert(mock.writes == 0);
		assert(mock.release_count == 1);
		assert(tlmm.acquired == 0 && tlmm.snapshot_valid == 0);
	}
}

static void
test_partial_begin_failure_restores_and_releases(void)
{
	mock_t mock;
	marble_gpio_spi_tlmm tlmm;
	uint32_t original_cfg[4], original_latch[4];
	init_mock(&mock);
	for (unsigned i = 0; i < 4; ++i) {
		unsigned pin = 16u + i;
		original_cfg[i] = *word(&mock, MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(pin));
		original_latch[i] = *word(&mock,
		    MARBLE_GPIO_SPI_TLMM_IO_OFFSET(pin)) & 2u;
	}
	/* Fail the CLK config write, after CS has changed, then allow cleanup. */
	mock.fail_write_number = 4;
	marble_gpio_spi_tlmm_init(&tlmm, &callbacks, &mock);
	assert(marble_gpio_spi_tlmm_ops.begin(&tlmm) != 0);
	assert(mock.release_count == 1);
	assert_restored(&mock, original_cfg, original_latch);
	assert_only_bus_pins_written(&mock);
}

static void
test_dropped_write_is_detected_and_restored(void)
{
	mock_t mock;
	marble_gpio_spi_tlmm tlmm;
	uint32_t original_cfg[4], original_latch[4];
	init_mock(&mock);
	for (unsigned i = 0; i < 4; ++i) {
		unsigned pin = 16u + i;
		original_cfg[i] = *word(&mock, MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(pin));
		original_latch[i] = *word(&mock,
		    MARBLE_GPIO_SPI_TLMM_IO_OFFSET(pin)) & 2u;
	}
	/* Pretend the write bus ACKed CS CFG but dropped it; readback must catch it. */
	mock.drop_write_number = 2;
	marble_gpio_spi_tlmm_init(&tlmm, &callbacks, &mock);
	assert(marble_gpio_spi_tlmm_ops.begin(&tlmm) != 0);
	assert(mock.release_count == 1);
	assert_restored(&mock, original_cfg, original_latch);
	assert_only_bus_pins_written(&mock);
}

static void
test_begin_restore_failure_retains_lease_until_retry(void)
{
	mock_t mock;
	marble_gpio_spi_tlmm tlmm;
	uint32_t original_cfg[4], original_latch[4];
	init_mock(&mock);
	for (unsigned i = 0; i < 4; ++i) {
		unsigned pin = 16u + i;
		original_cfg[i] = *word(&mock, MARBLE_GPIO_SPI_TLMM_CFG_OFFSET(pin));
		original_latch[i] = *word(&mock,
		    MARBLE_GPIO_SPI_TLMM_IO_OFFSET(pin)) & 2u;
	}
	/* Drop CS CFG programming, then fail restoring the CS latch. */
	mock.fail_write_number = 2;
	mock.fail_write_number2 = 3;
	marble_gpio_spi_tlmm_init(&tlmm, &callbacks, &mock);
	assert(marble_gpio_spi_tlmm_ops.begin(&tlmm) != 0);
	assert(tlmm.active == 0 && tlmm.acquired == 1 && tlmm.snapshot_valid == 1);
	assert(mock.release_count == 0);
	unsigned writes_after_failure = mock.writes;
	assert(marble_gpio_spi_tlmm_ops.begin(&tlmm) != 0);
	assert(mock.writes == writes_after_failure && mock.acquire_count == 1);
	assert(marble_gpio_spi_tlmm_ops.end(&tlmm) == 0);
	assert(tlmm.acquired == 0 && tlmm.snapshot_valid == 0);
	assert(mock.release_count == 1);
	assert_restored(&mock, original_cfg, original_latch);
}

static void
test_release_failure_retains_lease_until_retry(void)
{
	mock_t mock;
	marble_gpio_spi_tlmm tlmm;
	init_mock(&mock);
	marble_gpio_spi_tlmm_init(&tlmm, &callbacks, &mock);
	assert(marble_gpio_spi_tlmm_ops.begin(&tlmm) == 0);
	mock.fail_release = 1;
	assert(marble_gpio_spi_tlmm_ops.end(&tlmm) != 0);
	assert(tlmm.active == 0 && tlmm.acquired == 1 && tlmm.snapshot_valid == 0);
	unsigned acquires = mock.acquire_count;
	assert(marble_gpio_spi_tlmm_ops.begin(&tlmm) != 0);
	assert(mock.acquire_count == acquires);
	mock.fail_release = 0;
	assert(marble_gpio_spi_tlmm_ops.end(&tlmm) == 0);
	assert(tlmm.acquired == 0 && mock.release_count == 2);
}

int
main(void)
{
	test_offsets_and_success_restore();
	test_bad_preflight_has_no_writes();
	test_partial_begin_failure_restores_and_releases();
	test_dropped_write_is_detected_and_restored();
	test_begin_restore_failure_retains_lease_until_retry();
	test_release_failure_retains_lease_until_retry();
	puts("marble_gpio_spi_tlmm fixtures: PASS");
	return 0;
}
