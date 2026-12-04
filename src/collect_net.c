#define WIN32_LEAN_AND_MEAN
#include "collect.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

static uint64_t bytes_per_sec(uint64_t delta_bytes, uint64_t dt_ms) {
    // Split division avoids uint64_t overflow on very large multi-GiB counter deltas.
    return (delta_bytes / dt_ms) * 1000ull + ((delta_bytes % dt_ms) * 1000ull) / dt_ms;
}

void net_collect_sample(NetCollector *n, uint64_t now_ms, Metrics *out) {
    PMIB_IF_TABLE2 table = NULL;
    if (GetIfTable2(&table) != NO_ERROR || !table) {
        return;
    }

    uint64_t in_bytes = 0;
    uint64_t out_bytes = 0;
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const MIB_IF_ROW2 *row = &table->Table[i];
        if (row->OperStatus != IfOperStatusUp) {
            continue;
        }
        if (row->Type == IF_TYPE_SOFTWARE_LOOPBACK || row->Type == IF_TYPE_TUNNEL) {
            continue;
        }
        // HardwareInterface && !FilterInterface matches physical NICs without double-counting NDIS filters or VPN layers.
        if (!row->InterfaceAndOperStatusFlags.HardwareInterface ||
            row->InterfaceAndOperStatusFlags.FilterInterface) {
            continue;
        }
        in_bytes = (in_bytes > UINT64_MAX - row->InOctets)
                       ? UINT64_MAX
                       : (in_bytes + row->InOctets);
        out_bytes = (out_bytes > UINT64_MAX - row->OutOctets)
                        ? UINT64_MAX
                        : (out_bytes + row->OutOctets);
    }
    FreeMibTable(table);

    if (n->has_prev && now_ms > n->prev_ms) {
        uint64_t dt = now_ms - n->prev_ms;
        uint64_t d_in = (in_bytes >= n->prev_in) ? (in_bytes - n->prev_in) : 0;
        uint64_t d_out = (out_bytes >= n->prev_out) ? (out_bytes - n->prev_out) : 0;
        out->net_down_bps = bytes_per_sec(d_in, dt);
        out->net_up_bps = bytes_per_sec(d_out, dt);
    }

    n->prev_in = in_bytes;
    n->prev_out = out_bytes;
    n->prev_ms = now_ms;
    n->has_prev = true;
}
