/* SPDX-License-Identifier: MIT */
#include "marble_gpio_spi.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { TRACE_CAP = 12000 };
typedef struct {
    char kind[TRACE_CAP];
    int value[TRACE_CAP];
    size_t count;
    const uint8_t *tx;
    size_t tx_length;
    size_t sample_index;
    int fail_begin;
    int fail_at;
    int calls;
    int end_calls;
    int cleanup_cs_high_calls;
    int cleanup_clk_low_calls;
} mock;

static int record(mock *m, char kind, int value)
{
    ++m->calls;
    if (m->fail_at != 0 && m->calls == m->fail_at) return -1;
    assert(m->count < TRACE_CAP);
    m->kind[m->count] = kind;
    m->value[m->count++] = value;
    return 0;
}

static int begin(void *p)
{
    mock *m = p;
    if (m->fail_begin) return -1;
    return record(m, 'B', 0);
}
static int set_output(void *p, marble_gpio_spi_pin pin, int high)
{
    mock *m = p;
    if (pin == MARBLE_GPIO_SPI_CS && high) ++m->cleanup_cs_high_calls;
    if (pin == MARBLE_GPIO_SPI_CLK && !high) ++m->cleanup_clk_low_calls;
    return record(m, "CXM"[pin], high);
}
static int sample_miso(void *p, unsigned *bit)
{
    mock *m = p;
    int rc = record(m, 'S', 0);
    if (rc != 0) return rc;
    size_t byte = m->sample_index / 8u;
    unsigned bitno = 7u - (unsigned)(m->sample_index % 8u);
    *bit = byte < m->tx_length ? (unsigned)((m->tx[byte] >> bitno) & 1u) : 0u;
    ++m->sample_index;
    return 0;
}
static int delay_us(void *p, unsigned us)
{ assert(us == MARBLE_GPIO_SPI_HALF_PERIOD_US); return record((mock *)p, 'D', (int)us); }
static int end(void *p) { ++((mock *)p)->end_calls; return record((mock *)p, 'E', 0); }

static const marble_gpio_spi_ops ops = { begin, set_output, sample_miso, delay_us, end };

static void make_frame(uint8_t *tx, size_t length, uint32_t address)
{
    tx[0] = 0xf1u;
    tx[1] = (uint8_t)(address >> 24);
    tx[2] = (uint8_t)(address >> 16);
    tx[3] = (uint8_t)(address >> 8);
    tx[4] = (uint8_t)address;
    memset(tx + 5, 0xff, length - 5u);
}

static size_t find_after(const mock *m, size_t from, char kind, int value)
{
    for (size_t i = from; i < m->count; ++i) {
        if (m->kind[i] == kind && m->value[i] == value) return i;
    }
    return m->count;
}

static void test_waveform_and_rx(void)
{
    uint8_t tx[9], rx[9];
    mock m = {0};
    marble_gpio_spi_bus bus = { &ops, &m };
    make_frame(tx, sizeof(tx), 0x12345678u);
    m.tx = tx; m.tx_length = sizeof(tx);
    memset(rx, 0xa5, sizeof(rx));
    assert(marble_gpio_spi_transfer(&bus, tx, rx, sizeof(tx)) == 9);
    assert(memcmp(rx, tx, sizeof(tx)) == 0);
    assert(m.kind[0] == 'B');
    /* Initial inactive levels, then CS assertion. */
    assert(m.kind[1] == 'C' && m.value[1] == 1);
    assert(m.kind[2] == 'X' && m.value[2] == 0);
    assert(m.kind[3] == 'M' && m.value[3] == 0);
    assert(m.kind[4] == 'C' && m.value[4] == 0);
    size_t setup_delay = find_after(&m, 5, 'D', 1);
    size_t first_rise = find_after(&m, setup_delay + 1, 'X', 1);
    assert(setup_delay < first_rise);
    /* First transmitted bit of F1 is high: CLK low, MOSI high, rise, sample. */
    size_t clk_low = find_after(&m, 5, 'X', 0);
    size_t mosi_high = find_after(&m, clk_low + 1, 'M', 1);
    size_t clk_high = find_after(&m, mosi_high + 1, 'X', 1);
    size_t sample = find_after(&m, clk_high + 1, 'S', 0);
    assert(clk_low < mosi_high && mosi_high < clk_high && clk_high < sample);
    /* CS remains asserted during every clock transition and sample. */
    int cs_low = 0;
    size_t final_clk_low = m.count;
    size_t cs_rise = m.count;
    for (size_t i = 0; i < m.count; ++i) {
        if (m.kind[i] == 'C' && m.value[i] == 0) cs_low = 1;
        if (m.kind[i] == 'X' && m.value[i] == 0) final_clk_low = i;
        if (m.kind[i] == 'C' && m.value[i] == 1 && cs_low) {
            cs_rise = i;
            break;
        }
        if (cs_low && (m.kind[i] == 'X' || m.kind[i] == 'S')) {
            assert(cs_rise == m.count);
        }
    }
    assert(final_clk_low < cs_rise && cs_rise < m.count);
    /* The last clock-low transition is followed by the low-hold delay. */
    assert(m.kind[final_clk_low + 1] == 'D');
    assert(m.kind[m.count - 3] == 'C' && m.value[m.count - 3] == 1);
    assert(m.kind[m.count - 2] == 'X' && m.value[m.count - 2] == 0);
    assert(m.kind[m.count - 1] == 'E');
}

static void test_begin_failure(void)
{
    uint8_t tx[9], rx[9]; mock m = {0}; marble_gpio_spi_bus bus = { &ops, &m };
    make_frame(tx, sizeof(tx), 0); m.fail_begin = 1; memset(rx, 0xa5, sizeof(rx));
    assert(marble_gpio_spi_transfer(&bus, tx, rx, sizeof(tx)) < 0);
    assert(m.count == 0 && rx[0] == 0xa5);
}

static void test_callback_failure_cleanup(void)
{
    uint8_t tx[9], rx[9];
    /* Fail each callback observed in the normal transaction, including final
     * clock hold and every cleanup callback. */
    mock baseline = {0}; marble_gpio_spi_bus baseline_bus = { &ops, &baseline };
    make_frame(tx, sizeof(tx), 0); baseline.tx = tx; baseline.tx_length = sizeof(tx);
    assert(marble_gpio_spi_transfer(&baseline_bus, tx, rx, sizeof(tx)) == 9);
    int normal_call_count = baseline.calls;
    for (int fail = 2; fail <= normal_call_count; ++fail) {
        mock m = {0}; marble_gpio_spi_bus bus = { &ops, &m };
        make_frame(tx, sizeof(tx), 0); m.tx = tx; m.tx_length = sizeof(tx); m.fail_at = fail;
        memset(rx, 0xa5, sizeof(rx));
        assert(marble_gpio_spi_transfer(&bus, tx, rx, sizeof(tx)) < 0);
        assert(rx[0] == 0xa5);
        assert(m.end_calls == 1);
        assert(m.cleanup_cs_high_calls >= 1);
        assert(m.cleanup_clk_low_calls >= 1);
    }
}

static void test_reject_before_begin(void)
{
    uint8_t tx[265], rx[265]; mock m = {0}; marble_gpio_spi_bus bus = { &ops, &m };
    make_frame(tx, sizeof(tx), 0x100u);
    assert(marble_gpio_spi_transfer(&bus, tx, rx, 8u) < 0);
    assert(m.count == 0);
    assert(marble_gpio_spi_transfer(&bus, tx, rx, sizeof(tx)) < 0);
    assert(m.count == 0);
    make_frame(tx, 9u, 0); tx[0] = 0xf0u;
    assert(marble_gpio_spi_transfer(&bus, tx, rx, 9u) < 0);
    assert(m.count == 0);
    make_frame(tx, 9u, 0); tx[8] = 0x00u;
    assert(marble_gpio_spi_transfer(&bus, tx, rx, 9u) < 0);
    assert(m.count == 0);
    make_frame(tx, 10u, UINT32_MAX);
    assert(marble_gpio_spi_transfer(&bus, tx, rx, 10u) < 0);
    assert(m.count == 0);
    make_frame(tx, 9u, 0);
    assert(marble_gpio_spi_transfer(&bus, tx, tx, 9u) < 0);
    assert(m.count == 0);
    make_frame(tx, 9u, 0);
    assert(marble_gpio_spi_transfer(&bus, NULL, rx, 9u) < 0);
    assert(m.count == 0);
}


static void test_ack_frame(void)
{
    mock m = {0}; marble_gpio_spi_bus bus = { &ops, &m };
    const uint8_t want[6] = {0xf0, 0x00, 0x01, 0x03, 0x08, 0x00};
    uint8_t got[6] = {0};
    unsigned bits = 0, mosi = 0;
    assert(marble_gpio_spi_ack(&bus, 0x00010308u) == 0);
    assert(m.kind[0] == 'B' && m.kind[m.count - 1] == 'E' && m.end_calls == 1);
    for (size_t i = 0; i < m.count; ++i) {
        if (m.kind[i] == 'M') mosi = (unsigned)m.value[i];
        if (m.kind[i] == 'X' && m.value[i] == 1) {
            got[bits / 8u] = (uint8_t)((got[bits / 8u] << 1) | mosi);
            ++bits;
        }
    }
    assert(bits == 48u && memcmp(got, want, sizeof(want)) == 0);
    mock n = {0}; marble_gpio_spi_bus bad = { NULL, &n };
    assert(marble_gpio_spi_ack(&bad, 0) < 0 && n.count == 0);
    mock f = {0}; marble_gpio_spi_bus failing = { &ops, &f };
    f.fail_at = 20;
    assert(marble_gpio_spi_ack(&failing, 0x10308u) < 0 && f.end_calls == 1);
}

int main(void)
{
    test_waveform_and_rx();
    test_begin_failure();
    test_callback_failure_cleanup();
    test_reject_before_begin();
    test_ack_frame();
    puts("marble GPIO SPI tests passed");
    return 0;
}
