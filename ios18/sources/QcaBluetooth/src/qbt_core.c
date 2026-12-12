/* SPDX-License-Identifier: GPL-2.0-only */
/* H4 framing and Qualcomm IBS, following Linux hci_qca and h4_recv_buf.
 * Byte storage is bounded. The executor sleeps on actual work/deadline events. */
#include "qbt_internal.h"
#include <stdarg.h>
#define SLEEP_IND 0xfe
#define WAKE_IND 0xfd
#define WAKE_ACK 0xfc
static uint64_t now(const struct qbt *q) { return q->ops.now_ns(q->ops.context); }
static bool drained(struct qbt *q) { return q->ops.uart_drained(q->ops.context); }
static int clock_on(struct qbt *q) {
    if (q->clock_on) return 0;
    int e = q->ops.clock(q->ops.context, true);
    if (!e) q->clock_on = true;
    return e;
}
static bool flush(struct qbt *q) {
    while (q->forward_offset < q->forward_length) {
        size_t n = q->ops.receive(q->ops.context, q->forward + q->forward_offset,
                                q->forward_length - q->forward_offset);
        if (!n) { q->stats.backpressure++; return false; }
        if (n > q->forward_length - q->forward_offset) n = q->forward_length - q->forward_offset;
        q->forward_offset += (unsigned)n; q->stats.delivered_bytes += n;
    }
    q->forward_offset = q->forward_length = 0;
    return true;
}
/* An idle UART that takes nothing is not running (stopped engine, clock off below this layer). No completion will
 * announce when it runs again, so the write is tried again at the poll interval. */
static size_t uart_write(struct qbt *q, uint64_t t, const uint8_t *p, size_t n) {
    bool idle = drained(q);
    size_t used = q->ops.uart_write(q->ops.context, p, n);
    if (used) q->write_retry_at = 0;
    else if (idle) { q->write_retry_at = t + QBT_TX_POLL; q->stats.tx_refused++; }
    return used;
}
static void control(struct qbt *q, uint8_t b) {
    if (q->control_length < sizeof(q->control)) q->control[q->control_length++] = b;
    else q->stats.malformed++;
}
static int discovery_command(unsigned opcode)
{
    switch (opcode) {
    case 0x0401: return QBT_INQUIRY;
    case 0x200b: return QBT_LE_SCAN_PARAMS;
    case 0x200c: return QBT_LE_SCAN_ENABLE;
    case 0x2041: return QBT_LE_EXT_SCAN_PARAMS;
    case 0x2042: return QBT_LE_EXT_SCAN_ENABLE;
    default: return -1;
    }
}

static bool trace_command(unsigned opcode)
{
    return discovery_command(opcode) >= 0 || opcode == 0x0402 ||
        (opcode >= 0x0c00 && opcode < 0x2100) || (opcode & 0xfc00) == 0xfc00 ||
        opcode == 0x0c01 || opcode == 0x0c03 || opcode == 0x0c45 || opcode == 0x2001 ||
        opcode == 0x0405 || opcode == 0x0406 || opcode == 0x0408 ||
        opcode == 0x0409 || opcode == 0x040a || opcode == 0x0411 ||
        opcode == 0x0413 || opcode == 0x0419 || opcode == 0x041b ||
        opcode == 0x041c || opcode == 0x041d || opcode == 0x041f ||
        opcode == 0x042b || opcode == 0x0434 || opcode == 0x042c || opcode == 0x042d ||
        opcode == 0x200d || opcode == 0x2043 || opcode == 0x200e;
}

static void trace_event(struct qbt *q, const uint8_t *p, unsigned n)
{
    if (!q->ops.trace_hci || n < 2) return;
    bool keep = p[0] == 0x01 || p[0] == 0x02 || p[0] == 0x07 ||
        p[0] == 0x10 || p[0] == 0x22 || p[0] == 0x2f ||
        p[0] == 0x03 || p[0] == 0x05 || p[0] == 0x06 || p[0] == 0x08 ||
        p[0] == 0x31 || p[0] == 0x32 || p[0] == 0x36 || p[0] == 0x59 ||
        (p[0] == 0x3e && n >= 4 && (p[2] == 0x01 || p[2] == 0x03 || p[2] == 0x05 ||
            p[2] == 0x0a || p[2] == 0x0c || p[2] == 0x29));
    if (n >= 6 && (p[0] == 0x0e || p[0] == 0x0f)) {
        unsigned at = p[0] == 0x0e ? 3 : 4;
        keep = trace_command(p[at] | (unsigned)p[at + 1] << 8);
    }
    if (keep) q->ops.trace_hci(q->ops.context, false, 4, p, n);
}

static size_t tx_advance(struct qbt_tx_frame *, const uint8_t *, size_t,
                         struct qbt_discovery_stats *);

/* Trace accepted command bytes and ACL headers across DMA submissions. */
static void trace_tx(struct qbt *q, const uint8_t *p, size_t n,
                     struct qbt_tx_frame before)
{
    if (!q->ops.trace_hci) return;
    for (size_t i = 0; i < n; ++i) {
        bool type = before.type == 1;
        bool acl_header_complete = before.type == 2 && before.need == 1;
        bool start = !before.type && p[i] == 1;
        (void)tx_advance(&before, p + i, 1, NULL);
        if (acl_header_complete) q->ops.trace_hci(q->ops.context, true, 2, before.header, 4);
        if (start) q->trace_command_length = 0;
        else if (type && q->trace_command_length < sizeof(q->trace_command))
            q->trace_command[q->trace_command_length++] = p[i];
        if (type && !before.type && q->trace_command_length >= 3) {
            const uint8_t *c = q->trace_command;
            if (trace_command(c[0] | (unsigned)c[1] << 8))
                q->ops.trace_hci(q->ops.context, true, 1, c, q->trace_command_length);
            q->trace_command_length = 0;
        }
    }
}

static void discovery_event(struct qbt_discovery_stats *stats, const uint8_t *e, unsigned length)
{
    if (length >= 6 && (e[0] == 0x0e || e[0] == 0x0f)) {
        const uint8_t *opcode = e + (e[0] == 0x0e ? 3 : 4);
        int command = discovery_command(opcode[0] | (uint16_t)opcode[1] << 8);
        if (command >= 0) {
            stats->replied[command]++;
            stats->status[command] = e[e[0] == 0x0e ? 5 : 2];
        }
    } else if (length >= 3 && (e[0] == 0x02 || e[0] == 0x22 || e[0] == 0x2f)) {
        stats->inquiry_results += e[2];
    } else if (length >= 4 && e[0] == 0x3e) {
        if (e[2] == 0x02) stats->le_reports += e[3];
        if (e[2] == 0x0d) stats->le_extended_reports += e[3];
    }
}

/* Stop each DMA chunk at a packet boundary. IBS bytes may never be inserted
 * into the middle of a command, ACL, SCO or ISO frame spanning several slots. */
static size_t tx_advance(struct qbt_tx_frame *f, const uint8_t *p, size_t n,
                         struct qbt_discovery_stats *stats) {
    size_t i=0;
    while(i<n) {
        if(!f->type) {
            uint8_t t=p[i++];if(t!=1 && t!=2 && t!=3 && t!=5)return 0;
            f->type=t;f->have=0;f->need=t==1||t==3?3:4;
        } else if(f->need) {
            f->header[f->have++]=p[i++];if(--f->need)continue;
            f->body=f->type==1||f->type==3?f->header[2]:
                (f->header[2]|(unsigned)f->header[3]<<8)&(f->type==5?0x3fff:0xffff);
            if (stats && f->type == 1) {
                int command = discovery_command(f->header[0] | (uint16_t)f->header[1] << 8);
                if (command >= 0) stats->sent[command]++;
            }
            if(!f->body){f->type=0;return i;}
        } else {
            size_t take=n-i;if(take>f->body)take=f->body;
            i+=take;f->body-=(unsigned)take;if(!f->body){f->type=0;return i;}
        }
    }
    return i;
}
/* Classic Connection Complete reports the peer's address even on Page Timeout.
 * A failed cached page may be retried with R2 scan repetition and no offset.
 * Do not change the initial page, packet types, role policy or other peers. */
static void note_page_result(struct qbt *q, const uint8_t *event, unsigned size)
{
    if (q->ops.controller_family != QBT_WCN6855 || size != 13 ||
        event[0] != 0x03 || event[1] != 11 || event[11] != 1)
        return;
    const uint8_t *peer = event + 5;
    struct qbt_page_timeout *slot = q->page_timeouts;
    for (unsigned i = 0; i < sizeof(q->page_timeouts) / sizeof(*slot); ++i) {
        struct qbt_page_timeout *entry = &q->page_timeouts[i];
        if (entry->until && !memcmp(entry->peer, peer, sizeof(entry->peer))) {
            if (!event[2]) entry->until = 0;
            slot = entry;
            break;
        }
        if (entry->until < slot->until) slot = entry;
    }
    if (event[2] == 0x04) {
        memcpy(slot->peer, peer, sizeof(slot->peer));
        slot->until = now(q) + 30000000000ULL;
    }
}

static unsigned tx_index(const struct qbt *q, unsigned offset)
{
    return (q->tx_head + offset) % QBT_TX_CAPACITY;
}

static void prepare_page_retry(struct qbt *q, uint64_t time)
{
    if (q->ops.controller_family != QBT_WCN6855 || q->tx_frame.type || q->tx_length < 17 ||
        q->tx[q->tx_head] != 1 || q->tx[tx_index(q, 1)] != 0x05 ||
        q->tx[tx_index(q, 2)] != 0x04 || q->tx[tx_index(q, 3)] != 13 ||
        !(q->tx[tx_index(q, 15)] & 0x80))
        return;
    uint8_t peer[6];
    for (unsigned i = 0; i < sizeof(peer); ++i) peer[i] = q->tx[tx_index(q, 4 + i)];
    for (unsigned i = 0; i < sizeof(q->page_timeouts) / sizeof(q->page_timeouts[0]); ++i) {
        const struct qbt_page_timeout *entry = &q->page_timeouts[i];
        if (time < entry->until && !memcmp(peer, entry->peer, sizeof(peer))) {
            q->tx[tx_index(q, 12)] = 2;
            q->tx[tx_index(q, 14)] = 0;
            q->tx[tx_index(q, 15)] = 0;
            break;
        }
    }
}

/* Wait for the complete H4 command before inspecting or changing its parameters. */
static bool controller_command_ready(const struct qbt *q)
{
    if (q->ops.controller_family != QBT_WCN6855 || q->tx_frame.type ||
        !q->tx_length || q->tx[q->tx_head] != 1)
        return true;
    if (q->tx_length < 4)
        return false;
    unsigned opcode = q->tx[tx_index(q, 1)] | (unsigned)q->tx[tx_index(q, 2)] << 8;
    unsigned length = q->tx[tx_index(q, 3)];
    const bool needs_parameters = (opcode == 0x2043 && length == 26) ||
        (opcode == 0x0c1a && length == 1) ||
        (opcode == 0x0405 && length == 13) ||
        (opcode == 0x0c6d && length == 2) ||
        (opcode == 0x2041 && (length == 8 || length == 13)) ||
        (opcode == 0x2042 && length == 6);
    return !needs_parameters || q->tx_length >= length + 4;
}

static void prepare_controller_command(struct qbt *q)
{
    if (q->ops.controller_family != QBT_WCN6855 || q->tx_frame.type ||
        q->tx_length < 4 || q->tx[q->tx_head] != 1)
        return;
    unsigned opcode = q->tx[tx_index(q, 1)] | (unsigned)q->tx[tx_index(q, 2)] << 8;
    unsigned length = q->tx[tx_index(q, 3)];
    if (q->tx_length < length + 4)
        return;
    /* WCN6855 loses the first data events with the 22H384 fast-start tuple.
     * Match the complete 1M timing request. Keep the peer, address policy,
     * scan window, and subsequent connection updates under host control. */
    if (opcode == 0x2043 && length == 26 && q->tx[tx_index(q, 13)] == 1) {
        static const uint8_t fast_start[] = {8, 0, 24, 0, 0, 0, 72, 0, 2, 0, 12, 0};
        static const uint8_t stable_start[] = {24, 0, 24, 0, 0, 0, 200, 0, 0, 0, 0, 0};
        for (unsigned i = 0; i < sizeof(fast_start); ++i) {
            if (q->tx[tx_index(q, 18 + i)] != fast_start[i]) return;
        }
        for (unsigned i = 0; i < sizeof(stable_start); ++i)
            q->tx[tx_index(q, 18 + i)] = stable_start[i];
        return;
    }
    // Bluetooth 5.3 repurposed Simultaneous_LE_Host as an unused field.
    // Keep LE_Supported_Host and clear the legacy second parameter.
    if (opcode == 0x0c6d && length == 2) {
        q->tx[tx_index(q, 5)] = 0;
        return;
    }
    if (opcode == 0x0c1a && length == 1) {
        q->discoverable_requested = (q->tx[tx_index(q, 4)] & 1) != 0;
        q->discoverable_pending = true;
        return;
    }
    // Let the host age repeated active-scan reports. Keep passive-scan filtering.
    if (opcode == 0x2041 && (length == 8 || length == 13)) {
        uint8_t phys = q->tx[tx_index(q, 6)];
        /* A general inquiry is a foreground discovery request. Collect 1M
         * scan responses as well, so scannable devices can supply their names.
         * Keep the original scan policy for filtered and background scans. */
        if ((q->classic_inquiry_active || q->discoverable) && q->tx[tx_index(q, 5)] == 0 &&
            ((phys == 1 && length == 8) || (phys == 5 && length == 13)) &&
            q->tx[tx_index(q, 7)] == 0)
            q->tx[tx_index(q, 7)] = 1;
        q->scan_params_pending = true;
        q->scan_pending_active =
            ((phys == 1 || phys == 4) && length == 8 && q->tx[tx_index(q, 7)] == 1) ||
            (phys == 5 && length == 13 &&
             (q->tx[tx_index(q, 7)] == 1 || q->tx[tx_index(q, 12)] == 1));
    } else if (opcode == 0x2042 && length == 6 && q->scan_active &&
               q->tx[tx_index(q, 4)] == 1 && q->tx[tx_index(q, 5)] == 1) {
        q->tx[tx_index(q, 5)] = 0;
    }
}

static void note_scan_result(struct qbt *q, const uint8_t *event, unsigned size)
{
    if (event[0] == 0x01 && size == 3) {
        q->classic_inquiry_active = false;
        return;
    }
    if (size == 6 && event[0] == 0x0f && event[4] == 0x01 && event[5] == 0x04) {
        if (!event[2]) q->classic_inquiry_active = true;
        return;
    }
    if (size != 6 || event[0] != 0x0e)
        return;
    if (event[3] == 0x1a && event[4] == 0x0c && q->discoverable_pending) {
        if (!event[5]) q->discoverable = q->discoverable_requested;
        q->discoverable_pending = false;
    } else if (event[3] == 0x02 && event[4] == 0x04 && !event[5]) {
        q->classic_inquiry_active = false;
    } else if (event[3] == 0x41 && event[4] == 0x20 && q->scan_params_pending) {
        if (!event[5])
            q->scan_active = q->scan_pending_active;
        q->scan_params_pending = false;
    } else if (event[3] == 0x03 && event[4] == 0x0c && !event[5]) {
        q->scan_params_pending = q->scan_active = q->classic_inquiry_active = false;
        q->discoverable_pending = q->discoverable = false;
    }
}

static void event(struct qbt *q) {
    const uint8_t *e = q->event; unsigned n = q->event_length;
    trace_event(q, e, n);
    if (n >= 3 && e[0] == 0x10) { q->stats.hardware_errors++; q->stats.last_hardware_error = e[2]; }
    /* The speed change completes after the switch, at the new rate. */
    if (n >= 5 && e[0] == 0x0e && e[3] == 0x48 && e[4] == 0xfc) q->speed_reply = true;
    /* A nonzero TLV report describes an earlier segment; only status 0 answers a wait. */
    if (n >= 7 && e[0] == 0x0e && e[3] == 0x00 && e[4] == 0xfc && e[6] == 0x1e) {
        q->stats.tlv_acks++; q->stats.tlv_final_status = e[5];
        if (e[5]) return;
    }
    if (q->waiting && !q->complete) {
        bool match = false;
        if (!q->wait_event && n >= 5 && e[0] == 0x0e)
            match = (e[3] | (unsigned)e[4] << 8) == q->wait_opcode;
        else if (q->wait_event == e[0]) match = true;
        if (match) {
            /* Matching replies have independent storage from parser scratch. */
            memcpy(q->reply, e, n); q->reply_length = n; q->complete = true;
            return;
        }
        if (n >= 6 && e[0] == 0x0f && (e[4] | (unsigned)e[5] << 8) == q->wait_opcode && e[2]) {
            memcpy(q->reply, e, n); q->reply_length = n; q->complete = true;
            return;
        }
    }
    if (q->service && !q->drop) {
        discovery_event(&q->stats.discovery, e, n);
        note_page_result(q, e, n);
        note_scan_result(q, e, n);
        q->forward[0] = 4; memcpy(q->forward + 1, e, n);
        q->forward_length = n + 1;
    } else q->stats.unmatched_events++;
}
struct qbt *qbt_create(const struct qbt_platform *p) {
    if (!p || !p->allocate || !p->release || !p->now_ns || !p->uart_write ||
        !p->uart_drained || !p->uart_speed || !p->uart_flow || !p->clock ||
        !p->pump || !p->wait_until || !p->receive || !p->firmware_get || !p->firmware_put) return NULL;
    struct qbt *q = p->allocate(p->context, sizeof(*q));
    if (q) { memset(q, 0, sizeof(*q)); q->ops = *p; q->clock_on = true; q->info.baud = 115200; }
    return q;
}
void qbt_destroy(struct qbt *q) {
    if (!q) return;
    struct qbt_platform p = q->ops; memset(q, 0, sizeof(*q)); p.release(p.context, q, sizeof(*q));
}
size_t qbt_receive(struct qbt *q, const uint8_t *data, size_t length) {
    if (q->info.state == 3) return 0;
    size_t i = 0;
    while (i < length) {
        if (!flush(q)) break;
        if (!q->header_need && !q->body) {
            uint8_t b = data[i++];
            if (b == WAKE_IND) {
                int e = clock_on(q);
                if (e) { qbt_fail(q, e); break; }
                q->rx_awake = true; control(q, WAKE_ACK); q->stats.wake_ack++;
            } else if (b == WAKE_ACK) {
                if (q->tx_state == QBT_WAKING) { q->tx_state = QBT_AWAKE; q->retry_at = 0; q->idle_at = now(q) + QBT_TX_IDLE; }
            } else if (b == SLEEP_IND) q->rx_awake = false;
            else if (b >= 2 && b <= 5) {
                q->type = b; q->header_length = 0; q->header_need = b == 4 ? 2 : b == 3 ? 3 : 4;
                q->drop = !q->service;
            } else { q->stats.malformed++; i = length; }
            continue;
        }
        if (q->header_need) {
            q->header[q->header_length++] = data[i++];
            if (--q->header_need) continue;
            uint8_t t = q->type;
            q->body = t == 4 ? q->header[1] : t == 3 ? q->header[2] :
                (q->header[2] | (unsigned)q->header[3] << 8) & (t == 5 ? 0x3fff : 0xffff);
            q->drop = q->drop || !q->service || (t == 2 &&
                (q->header[0] | (unsigned)q->header[1] << 8) == 0x2edc);
            if (t == 2 && !q->drop && q->ops.trace_hci)
                q->ops.trace_hci(q->ops.context, false, 2, q->header, 4);
            if (t == 4) { memcpy(q->event, q->header, 2); q->event_length = 2; }
            else if (!q->drop) { q->forward[0] = t; memcpy(q->forward + 1, q->header, q->header_length); q->forward_length = q->header_length + 1; }
            if (!q->body && t == 4) event(q);
            continue;
        }
        size_t n = length - i;
        if (n > q->body) n = q->body;
        if (q->type == 4) {
            if (n > sizeof(q->event) - q->event_length) { q->stats.malformed++; break; }
            memcpy(q->event + q->event_length, data + i, n); q->event_length += (unsigned)n;
        } else if (!q->drop) {
            if (n > sizeof(q->forward)) n = sizeof(q->forward);
            memcpy(q->forward, data + i, n); q->forward_length = (unsigned)n;
        }
        i += n; q->body -= (unsigned)n;
        if (!q->body && q->type == 4) event(q);
    }
    q->stats.rx_bytes += i; (void)flush(q); return i;
}
int qbt_transmit(struct qbt *q, const uint8_t *p, size_t n) {
    if (!q->service || q->info.state != 2) return -ENETDOWN;
    if (!n || !p || n > QBT_TX_CAPACITY - q->tx_length) { q->stats.tx_rejected++; return -ENOBUFS; }
    unsigned tail = (q->tx_head + q->tx_length) % QBT_TX_CAPACITY;
    size_t first = QBT_TX_CAPACITY - tail; if (first > n) first = n;
    memcpy(q->tx + tail, p, first); memcpy(q->tx, p + first, n - first);
    q->tx_length += (unsigned)n; q->stats.host_bytes += n; return 0;
}
size_t qbt_transmit_capacity(const struct qbt *q) {
    return q->service && q->info.state==2?QBT_TX_CAPACITY-q->tx_length:0;
}
void qbt_step(struct qbt *q) {
    if (q->info.state == 3) return;
    (void)flush(q);
    uint64_t t = now(q);
    bool host_ready = q->service && q->tx_length && controller_command_ready(q);
    bool pending = q->command_length || host_ready;
    /* A control byte needs the UART clock as much as a packet does. */
    if (pending || q->control_length) {
        int e = clock_on(q);
        if (e) { qbt_fail(q, e); return; }
    }
    if (q->ibs && pending && q->tx_state == QBT_ASLEEP) {
        q->tx_state = QBT_WAKING; q->wake_attempts = 1; control(q, WAKE_IND);
        q->retry_at = t + QBT_WAKE_RETRY; q->stats.wake_ind++;
    } else if (q->ibs && q->tx_state == QBT_WAKING && t >= q->retry_at) {
        if (++q->wake_attempts > 10) {
            q->info.error = -ETIMEDOUT; q->info.state = 3; q->service = false;
            q->retry_at = 0; q->stats.timeouts++; return;
        }
        control(q, WAKE_IND); q->retry_at = t + QBT_WAKE_RETRY; q->stats.wake_retries++;
    }
    if (q->control_length && q->clock_on && !q->tx_frame.type) {
        size_t n = uart_write(q, t, q->control, q->control_length);
        if (n > q->control_length) n = q->control_length;
        memmove(q->control, q->control + n, q->control_length - n); q->control_length -= (unsigned)n;
        if (q->control_length) return;
    }
    if (!q->ibs || q->tx_state == QBT_AWAKE) {
        const uint8_t *p = NULL; size_t n = 0; bool cmd = q->command_length != 0;
        if (cmd) { p = q->command + q->command_offset; n = q->command_length - q->command_offset; }
        else if (host_ready) {
            prepare_page_retry(q, t);
            prepare_controller_command(q);
            p = q->tx + q->tx_head;
            n = QBT_TX_CAPACITY - q->tx_head;
            if (n > q->tx_length) n = q->tx_length;
        }
        if (n) {
            if (n > QBT_CHUNK) n = QBT_CHUNK;
            struct qbt_tx_frame preview=q->tx_frame;
            n=tx_advance(&preview,p,n,NULL);
            if(!n){q->info.error=-EPROTO;q->info.state=3;q->service=false;return;}
            size_t used = uart_write(q, t, p, n); if (used > n) used = n;
            if (used) trace_tx(q, p, used, q->tx_frame);
            if(used)(void)tx_advance(&q->tx_frame,p,used,cmd?NULL:&q->stats.discovery);
            q->stats.tx_bytes += used;
            if (cmd) { q->command_offset += (unsigned)used; if (q->command_offset == q->command_length) q->command_offset = q->command_length = 0; }
            else { q->tx_head = (q->tx_head + (unsigned)used) % QBT_TX_CAPACITY; q->tx_length -= (unsigned)used; }
            if (used) q->idle_at = t + QBT_TX_IDLE;
        }
        if (q->ibs && !pending && !q->control_length &&
            !q->tx_frame.type && q->tx_state == QBT_AWAKE && q->idle_at && t >= q->idle_at && drained(q)) {
            control(q, SLEEP_IND); q->tx_state = QBT_ASLEEP; q->idle_at = 0; q->stats.sleep_ind++;
        }
    }
    /* DMA may hand over only part of a frame. Keep the receiver available
     * until the remaining bytes arrive, even if the peer wake state is idle. */
    if (q->ibs && q->tx_state == QBT_ASLEEP && !q->rx_awake && !pending &&
        !q->header_need && !q->body && !q->command_length && !q->control_length &&
        !q->tx_frame.type && q->clock_on && drained(q)) {
        if (!q->ops.clock(q->ops.context, false)) {
            q->clock_on = false; q->stats.clock_sleeps++;
            /* The platform services the UART while it stops it and may hand over bytes through qbt_receive. A wake
             * indication among them leaves an acknowledgement to send and a peer that is awake: the clock goes back on. */
            if (q->info.state != 3 && (q->control_length || q->rx_awake || q->header_need || q->body)) {
                q->stats.clock_reverts++;
                int e = clock_on(q);
                if (e) qbt_fail(q, e);
            }
        }
    }
}
uint64_t qbt_deadline(const struct qbt *q) {
    if (q->info.state == 3) return UINT64_MAX;
    bool idle = q->ops.uart_drained(q->ops.context);
    /* Zero asks for another step at once, so it is given only while the UART takes bytes: after a refused write the
     * next attempt waits for write_retry_at. */
    if (q->control_length && !q->tx_frame.type && idle) return q->write_retry_at;
    uint64_t deadline = UINT64_MAX;
    if (idle && q->tx_state != QBT_WAKING) {
        if (q->command_length) return q->write_retry_at;
        if (q->service && q->tx_length && controller_command_ready(q)) {
            return q->write_retry_at;
        }
    }
    if (q->tx_state == QBT_WAKING && q->retry_at) return q->retry_at;
    if (q->ibs && !q->tx_frame.type && q->tx_state == QBT_AWAKE &&
        q->idle_at && idle && q->idle_at < deadline) return q->idle_at;
    return deadline;
}
void qbt_set_service(struct qbt *q, bool enabled) {
    q->service = enabled && q->info.state == 2;
    if (!q->service) {
        if(q->tx_frame.type){q->info.state=3;q->info.error=-ECANCELED;}
        q->drop = true;
        memset(q->page_timeouts, 0, sizeof(q->page_timeouts));
        q->scan_params_pending = q->scan_active = q->classic_inquiry_active = false;
        q->discoverable_pending = q->discoverable = false;
        q->tx_head = q->tx_length = 0; q->forward_length = q->forward_offset = 0;
    }
}
void qbt_rx_wake(struct qbt *q) {
    if (q->info.state == 3) return;
    int e = clock_on(q);
    if (e) qbt_fail(q, e);
}
void qbt_fail(struct qbt *q,int error) {
    q->info.state=3;q->info.error=error<0?error:-EIO;q->service=false;
    q->retry_at=q->idle_at=q->write_retry_at=0;
}
static int run(struct qbt *q, uint64_t deadline, unsigned predicate) {
    for (;;) {
        q->ops.pump(q->ops.context); qbt_step(q);
        if (q->info.error) return q->info.error;
        if ((predicate == 0 && !q->command_length) || (predicate == 1 && q->complete) ||
            (predicate == 2 && !q->command_length && drained(q))) return 0;
        uint64_t t = now(q); if (t >= deadline) { q->stats.timeouts++; return -ETIMEDOUT; }
        uint64_t next = qbt_deadline(q);
        /* Wire drain has no IRQ of its own: bytes waiting on it re-check here. */
        if (predicate == 2 || q->command_length || q->control_length) {
            if (!next || next > t + QBT_TX_POLL) next = t + QBT_TX_POLL;
        }
        if (!next || next > deadline) next = deadline;
        /* UART completion and ring-space producers signal this wait. */
        q->ops.wait_until(q->ops.context, next);
    }
}
int qbt_send_command(struct qbt *q, uint16_t op, const void *data, unsigned n) {
    if (n > 255 || (n && !data)) return -EINVAL;
    uint64_t deadline = now(q) + QBT_COMMAND_TIMEOUT;
    int e = run(q, deadline, 0); if (e) return e;
    q->command[0] = 1; q->command[1] = (uint8_t)op; q->command[2] = op >> 8; q->command[3] = (uint8_t)n;
    if (n) memcpy(q->command + 4, data, n);
    q->command_length = n + 4; q->command_offset = 0; q->stats.commands++;
    if (op == 0xfc00 && n && ((const uint8_t *)data)[0] == 0x1e) q->stats.tlv_sent++;
    return run(q, deadline, 0);
}
int qbt_command(struct qbt *q, uint16_t op, const void *data, unsigned n, uint8_t ev,
                uint8_t *reply, size_t *length) {
    if (q->waiting) return -EBUSY;
    q->wait_opcode = op; q->wait_event = ev; q->waiting = true; q->complete = false; q->reply_length = 0;
    uint64_t deadline = now(q) + QBT_COMMAND_TIMEOUT;
    int e = qbt_send_command(q, op, data, n);
    if (!e) e = run(q, deadline, 1);
    q->waiting = false;
    if (e) return e;
    unsigned skip = q->reply[0] == 0x0e ? 5 : 2;
    if (q->reply[0] == 0x0f) return -EIO;
    if (q->reply_length < skip || *length < q->reply_length - skip) return -EMSGSIZE;
    *length = q->reply_length - skip; memcpy(reply, q->reply + skip, *length); return 0;
}
int qbt_drain(struct qbt *q, uint64_t deadline) { return run(q, deadline, 2); }
void qbt_delay(struct qbt *q, unsigned ms) {
    uint64_t end = now(q) + (uint64_t)ms * 1000000;
    while (now(q) < end) { q->ops.pump(q->ops.context); qbt_step(q); q->ops.wait_until(q->ops.context, end); }
}
void qbt_get_info(const struct qbt *q, struct qbt_info *out) { *out = q->info; }
void qbt_get_stats(const struct qbt *q, struct qbt_stats *out) { *out = q->stats; }
void qbt_linux_log(struct qbt *q, int level, const char *format, ...) {
    if (!q->ops.log) return;
    char text[160]; va_list ap; va_start(ap, format); vsnprintf(text, sizeof(text), format, ap); va_end(ap);
    q->ops.log(q->ops.context, level, text);
}
