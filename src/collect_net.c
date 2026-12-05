#define WIN32_LEAN_AND_MEAN
#include "collect.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <string.h>

#define NET_RESCAN_TICKS 15u // Refresh physical NIC LUID list every ~30s for hot-plugged adapters.

typedef NETIO_STATUS (NETIOAPI_API_ *FnGetIfTable2)(PMIB_IF_TABLE2 *);
typedef NETIO_STATUS (NETIOAPI_API_ *FnGetIfEntry2)(PMIB_IF_ROW2);
typedef VOID         (NETIOAPI_API_ *FnFreeMibTable)(PVOID);

static uint64_t bytes_per_sec(uint64_t delta_bytes, uint64_t dt_ms) {
    // Split division avoids uint64_t overflow on very large multi-GiB counter deltas.
    return (delta_bytes / dt_ms) * 1000ull + ((delta_bytes % dt_ms) * 1000ull) / dt_ms;
}

static uint64_t sat_add(uint64_t a, uint64_t b) {
    return (a > UINT64_MAX - b) ? UINT64_MAX : (a + b);
}

static bool ensure_iphlp_loaded(NetCollector *n) {
    if (n->iphlp_mod) {
        return true;
    }
    HMODULE mod = LoadLibraryW(L"iphlpapi.dll");
    if (!mod) {
        return false;
    }
    GenericFn f_table = (GenericFn)GetProcAddress(mod, "GetIfTable2");
    GenericFn f_entry = (GenericFn)GetProcAddress(mod, "GetIfEntry2");
    GenericFn f_free  = (GenericFn)GetProcAddress(mod, "FreeMibTable");
    if (!f_table || !f_entry || !f_free) {
        FreeLibrary(mod);
        return false;
    }
    n->iphlp_mod = mod;
    n->fn_get_if_table2 = f_table;
    n->fn_get_if_entry2 = f_entry;
    n->fn_free_mib_table = f_free;
    n->rescan_countdown = 0;
    return true;
}

static bool is_physical_nic(const MIB_IF_ROW2 *row) {
    if (row->Type == IF_TYPE_SOFTWARE_LOOPBACK || row->Type == IF_TYPE_TUNNEL) {
        return false;
    }
    // HardwareInterface && !FilterInterface matches physical NICs without double-counting NDIS filters or VPN layers.
    return row->InterfaceAndOperStatusFlags.HardwareInterface &&
           !row->InterfaceAndOperStatusFlags.FilterInterface;
}

static bool scan_table_and_sum(NetCollector *n, uint64_t *out_in, uint64_t *out_out) {
    PMIB_IF_TABLE2 table = NULL;
    if (((FnGetIfTable2)n->fn_get_if_table2)(&table) != NO_ERROR || !table) {
        return false;
    }
    uint64_t in_bytes = 0;
    uint64_t out_bytes = 0;
    uint32_t count = 0;
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const MIB_IF_ROW2 *row = &table->Table[i];
        if (!is_physical_nic(row)) {
            continue;
        }
        if (count < MAX_NET_NICS) {
            n->nic_luids[count++] = row->InterfaceLuid.Value;
        }
        if (row->OperStatus == IfOperStatusUp) {
            in_bytes = sat_add(in_bytes, row->InOctets);
            out_bytes = sat_add(out_bytes, row->OutOctets);
        }
    }
    ((FnFreeMibTable)n->fn_free_mib_table)(table);
    n->nic_count = count;
    n->rescan_countdown = NET_RESCAN_TICKS;
    *out_in = in_bytes;
    *out_out = out_bytes;
    return true;
}

static bool poll_cached_nics(NetCollector *n, uint64_t *out_in, uint64_t *out_out) {
    FnGetIfEntry2 get_entry = (FnGetIfEntry2)n->fn_get_if_entry2;
    uint64_t in_bytes = 0;
    uint64_t out_bytes = 0;
    MIB_IF_ROW2 row;
    for (uint32_t i = 0; i < n->nic_count; ++i) {
        memset(&row, 0, sizeof(row));
        row.InterfaceLuid.Value = n->nic_luids[i];
        if (get_entry(&row) != NO_ERROR) {
            return false;
        }
        if (row.OperStatus == IfOperStatusUp) {
            in_bytes = sat_add(in_bytes, row.InOctets);
            out_bytes = sat_add(out_bytes, row.OutOctets);
        }
    }
    *out_in = in_bytes;
    *out_out = out_bytes;
    return true;
}

void net_collect_sample(NetCollector *n, uint64_t now_ms, Metrics *out) {
    if (!ensure_iphlp_loaded(n)) {
        return;
    }

    uint64_t in_bytes = 0;
    uint64_t out_bytes = 0;
    bool ok = false;
    if (n->rescan_countdown > 0) {
        --n->rescan_countdown;
        ok = poll_cached_nics(n, &in_bytes, &out_bytes);
    }
    if (!ok && !scan_table_and_sum(n, &in_bytes, &out_bytes)) {
        return;
    }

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

void net_collect_shutdown(NetCollector *n) {
    if (n->iphlp_mod) {
        FreeLibrary((HMODULE)n->iphlp_mod);
        n->iphlp_mod = NULL;
    }
    n->fn_get_if_table2 = NULL;
    n->fn_get_if_entry2 = NULL;
    n->fn_free_mib_table = NULL;
    n->nic_count = 0;
    n->rescan_countdown = 0;
    n->has_prev = false;
}
