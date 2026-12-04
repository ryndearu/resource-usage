#define WIN32_LEAN_AND_MEAN
#include "collect.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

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
        in_bytes += row->InOctets;
        out_bytes += row->OutOctets;
    }
    FreeMibTable(table);

    if (n->has_prev && now_ms > n->prev_ms) {
        uint64_t dt = now_ms - n->prev_ms;
        uint64_t d_in = (in_bytes >= n->prev_in) ? (in_bytes - n->prev_in) : 0;
        uint64_t d_out = (out_bytes >= n->prev_out) ? (out_bytes - n->prev_out) : 0;
        out->net_down_bps = (d_in * 1000ull) / dt;
        out->net_up_bps = (d_out * 1000ull) / dt;
    }

    n->prev_in = in_bytes;
    n->prev_out = out_bytes;
    n->prev_ms = now_ms;
    n->has_prev = true;
}
