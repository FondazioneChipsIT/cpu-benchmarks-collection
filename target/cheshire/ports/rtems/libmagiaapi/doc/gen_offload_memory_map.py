#!/usr/bin/env python3
"""
gen_offload_memory_map.py - draws offload_memory_map.pdf (A4 landscape, 3 pages):
  1. MAGIA v4 L2 memory map and detail of the offload region
  2. offload_layout.h symbols, ready handshake and mailbox protocol
  3. libopenmptargetmagia devices MAGIADEV_MEMCPY / MAGIADEV_SHMMEM

The values are written by hand from libmagiaapi/offload_layout.h,
ports/rtems/linkcmds.yml and libopenmptargetmagia/rtl.cpp: update this
script when they change.

Requires matplotlib. Usage (from this directory):
  python3 gen_offload_memory_map.py offload_memory_map.pdf
"""
import sys
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.backends.backend_pdf import PdfPages
from matplotlib.patches import Rectangle, Polygon

OUT = sys.argv[1]
A4L = (11.69, 8.27)

C_OFL = "#4C78A8"; C_MBX = "#59A14F"; C_DATA = "#F28E2B"; C_HEAP = "#B07AA1"
C_FREE = "#E8E8E8"; C_RES = "#E15759"; C_CTRL = "#EDC948"; C_SHM = "#2A9D8F"

def block(ax, x, y, w, h, color, title, sub=None, tc="black", hatch=None):
    ax.add_patch(Rectangle((x, y), w, h, facecolor=color, edgecolor="black", lw=0.8, hatch=hatch))
    if sub:
        ax.text(x + w / 2, y + h / 2 + 0.012, title, ha="center", va="center", fontsize=8.5, weight="bold", color=tc)
        ax.text(x + w / 2, y + h / 2 - 0.014, sub, ha="center", va="center", fontsize=7, color=tc)
    else:
        ax.text(x + w / 2, y + h / 2, title, ha="center", va="center", fontsize=8.5, weight="bold", color=tc)

def addr(ax, x, y, s, side="left"):
    ax.text(x - 0.006 if side == "left" else x + 0.006, y, s, ha="right" if side == "left" else "left",
            va="center", fontsize=7, family="monospace")

def stack(ax, x, w, y0, y1, items, side="left"):
    """items: list of (start_addr_str, end_addr_str|None, weight, color, title, sub, tc, hatch), bottom->top = high->low? we draw top=low addr."""
    total = sum(i[2] for i in items)
    H = y1 - y0
    y = y1
    rects = {}
    for (a0, a1, wgt, col, t, sub, tc, hatch, key) in items:
        h = H * wgt / total
        block(ax, x, y - h, w, h, col, t, sub, tc, hatch)
        addr(ax, x if side == "left" else x + w, y - 0.006, a0, side)
        if a1:
            addr(ax, x if side == "left" else x + w, y - h + 0.006, a1, side)
        if key:
            rects[key] = (y - h, y)
        y -= h
    return rects

with PdfPages(OUT) as pdf:
    # ---------------- Page 1: maps ----------------
    fig = plt.figure(figsize=A4L)
    ax = fig.add_axes([0, 0, 1, 1]); ax.set_xlim(0, 1); ax.set_ylim(0, 1); ax.axis("off")
    ax.text(0.5, 0.965, "MAGIA v4 – L2 offload memory map", ha="center", fontsize=16, weight="bold")
    ax.text(0.5, 0.937, "sources: libmagiaapi/offload_layout.h, ports/rtems/linkcmds.yml   ·   addresses grow downward   ·   not to scale",
            ha="center", fontsize=8.5, color="#555")

    # Left: whole L2
    ax.text(0.20, 0.895, "RTEMS RAM and L2  (0x8000_0000 – 0xFFFF_FFFF, 2 GB)", ha="center", fontsize=10, weight="bold")
    L = [
        ("0x8000_0000", "0x8BEF_FFFF", 1.0, C_CTRL, "RAM of RTEMS · 191 MB", "not visible to MAGIA", "black", None, None),
        ("0x8BF0_0000", None, 0.45, C_FREE, "unused · 1 MB", None, "black", None, None),
        ("0x8C00_0000", "0x8C00_7FFF", 0.9, C_RES, "code (instrram) · 32 KB", "start of the L2, DO NOT use", "white", None, None),
        ("0x8C00_8000", None, 0.45, C_FREE, "unused · 32 KB", None, "black", None, None),
        ("0x8C01_0000", "0x8CF0_FFFF", 0.9, C_RES, "data / .bss (dataram) · 15 MB", "DO NOT use", "white", None, None),
        ("0x8CF1_0000", None, 0.45, C_FREE, "unused · ≈ 817 MB", None, "black", None, None),
        ("0xC000_0000", "0xC0FF_FFFF", 2.0, C_OFL, "Offload region · 16 MB", "host <-> device contract", "white", None, "ofl"),
        ("0xC100_0000", "0xCBFF_FFFF", 1.9, C_SHM, ".omp_offloaded_buffer_L2 · 176 MB", "region L2_OMP_SHM, NOLOAD\nzero-copy buffers, MAGIADEV_SHMMEM", "white", None, "shm"),
        ("0xCC00_0000", None, 0.45, C_FREE, "unused · 15.94 MB", None, "black", None, None),
        ("0xCCFF_0000", "0xCCFF_03FF", 0.7, C_RES, "TEST_END · 1 KB", "DO NOT use", "white", None, None),
        ("0xCCFF_0400", None, 1.2, C_FREE, "unused · ≈ 816 MB", None, "black", None, None),
        ("0xFFFF_0004", "0xFFFF_0007", 0.8, C_RES, "stdout · 4 B", "DO NOT use", "white", None, None),
        ("0xFFFF_0008", "0xFFFF_EFFF", 0.6, C_FREE, "unused · ≈ 60 KB (end of L2)", None, "black", None, None),
        ("0xFFFF_F000", "0xFFFF_FFFF", 0.9, C_RES, "CSR page (csr-memdev) · 4 KB", "fetch enable @ 0x..F000\nentry point @ 0x..F008", "white", None, None),
    ]
    r = stack(ax, 0.11, 0.20, 0.06, 0.87, L)
    oy0, oy1 = r["ofl"]

    # Right: zoom on offload region
    ax.text(0.68, 0.895, "Offload region detail  (0xC000_0000 – 0xC0FF_FFFF)", ha="center", fontsize=10, weight="bold")
    R = [
        ("0xC000_0000", "0xC000_0003", 1, C_CTRL, "OFL_READY_FLAG · 4 B", "host writes 0xCAFEBABE LAST; device consumes (=0)", "black", None, None),
        ("0xC000_0004", "0xC000_0007", 1, C_CTRL, "OFL_H2A_ADDR · 4 B", "-> address of host->device mailbox", "black", None, None),
        ("0xC000_0008", "0xC000_000B", 1, C_CTRL, "OFL_A2H_ADDR · 4 B", "-> address of device->host mailbox", "black", None, None),
        ("0xC000_000C", None, 0.6, C_FREE, "free · 244 B", None, "black", None, None),
        ("0xC000_0100", "0xC000_017F", 1.2, C_MBX, "OFL_H2A_RING · 128 B", "struct ring_buf: prod (64 B) | cons (64 B)", "white", None, None),
        ("0xC000_0180", None, 0.45, C_FREE, "free · 128 B", None, "black", None, None),
        ("0xC000_0200", "0xC000_027F", 1.2, C_MBX, "OFL_A2H_RING · 128 B", "struct ring_buf: prod (64 B) | cons (64 B)", "white", None, None),
        ("0xC000_0280", None, 0.6, C_FREE, "free · 3456 B", None, "black", None, None),
        ("0xC000_1000", "0xC000_10FF", 1.2, C_DATA, "OFL_H2A_DATA · 256 B", "64 slots x 4 B  (host -> device)", "black", None, None),
        ("0xC000_1100", None, 0.45, C_FREE, "free · 768 B", None, "black", None, None),
        ("0xC000_1400", "0xC000_14FF", 1.2, C_DATA, "OFL_A2H_DATA · 256 B", "64 slots x 4 B  (device -> host)", "black", None, None),
        ("0xC000_1500", None, 0.6, C_FREE, "free · 58.75 KB (60160 B)", None, "black", None, None),
        ("0xC001_0000", "0xC0FF_FFFF", 3.0, C_HEAP, "L2 heap · ≈ 15.94 MB", "OFL_HEAP_BASE .. OFL_HEAP_END (0xFF_0000 B)\nMEMCPY buffers + argument buffer (both devices)", "white", None, None),
    ]
    zx, zw = 0.55, 0.26
    stack(ax, zx, zw, 0.06, 0.87, R)
    ax.add_patch(Polygon([[0.31, oy1], [zx - 0.075, 0.87], [zx - 0.075, 0.06], [0.31, oy0]],
                         closed=True, facecolor=C_OFL, alpha=0.12, edgecolor=C_OFL, lw=0.8, ls="--"))
    # notes right side
    ax.text(0.83, 0.70, "UMA (QEMU + GVSoC):\nhost and MAGIA see L2\nat the SAME addresses.\n\nThe launcher backs the\nwhole guest RAM (from\n0x8000_0000) with one\nshared memfd. GVSoC\nmaps it from 0x8C00_0000\nas the L2, never cached.",
            fontsize=7.5, va="center", ha="left", color="#333",
            bbox=dict(boxstyle="round,pad=0.5", fc="#FFF8DC", ec="#C9A227"))
    ax.text(0.83, 0.30, ".omp_offloaded_buffer_L2\n(0xC100_0000–0xCBFF_FFFF)\n\nstatic int32_t A[N]\n      MAGIA_OMP_SHARED;\n\nlinker symbols:\n__omp_offloaded_buffer_L2_begin\n__omp_offloaded_buffer_L2_end\n\ntest_omp_offload:\n shm_result @ 0xC100_0000\n shm_B      @ 0xC100_0008\n shm_A      @ 0xC100_0208",
            fontsize=6.8, va="center", ha="left", color="#0B3D36", family="monospace",
            bbox=dict(boxstyle="round,pad=0.5", fc="#E3F4F1", ec=C_SHM))
    pdf.savefig(fig); plt.close(fig)

    # ---------------- Page 2: symbols, handshake, protocol ----------------
    fig = plt.figure(figsize=A4L)
    ax = fig.add_axes([0, 0, 1, 1]); ax.set_xlim(0, 1); ax.set_ylim(0, 1); ax.axis("off")
    ax.text(0.5, 0.965, "offload_layout.h – symbols, handshake and protocol", ha="center", fontsize=16, weight="bold")

    rows = [
        ("OFL_READY_FLAG", "0xC000_0000", "4 B", "Ready cell (replaces Carfield LETTER_0/1)"),
        ("OFL_H2A_ADDR", "0xC000_0004", "4 B", "Address of host->device mailbox"),
        ("OFL_A2H_ADDR", "0xC000_0008", "4 B", "Address of device->host mailbox"),
        ("OFL_READY_MAGIC", "0xCAFEBABE", "—", "Value written to OFL_READY_FLAG"),
        ("OFL_H2A_RING", "0xC000_0100", "128 B", "struct ring_buf, 64 B aligned"),
        ("OFL_A2H_RING", "0xC000_0200", "128 B", "struct ring_buf, 64 B aligned"),
        ("OFL_H2A_DATA", "0xC000_1000", "256 B", "h2a payload (64 x 4 B words)"),
        ("OFL_A2H_DATA", "0xC000_1400", "256 B", "a2h payload (64 x 4 B words)"),
        ("OFL_RING_SLOTS", "64", "—", "Slots per mailbox (HERO uses 16)"),
        ("OFL_HEAP_BASE", "0xC001_0000", "", "Heap start (data/arg buffers)"),
        ("OFL_HEAP_END", "0xC100_0000", "", "Heap end (exclusive) -> 0xFF_0000 B"),
        ("OFL_SHM_BASE", "0xC100_0000", "", "Zero-copy window start (L2_OMP_SHM)"),
        ("OFL_SHM_END", "0xCC00_0000", "176 MB", "Window end (exclusive)"),
    ]
    ax.text(0.04, 0.905, "Address symbols", fontsize=11, weight="bold")
    t = ax.table(cellText=[list(r) for r in rows], colLabels=["Symbol", "Value", "Size", "Meaning"],
                 colWidths=[0.24, 0.17, 0.09, 0.50], bbox=[0.03, 0.42, 0.52, 0.47], cellLoc="left")
    t.auto_set_font_size(False); t.set_fontsize(7.1)
    for (i, j), c in t.get_celld().items():
        c.set_edgecolor("#999")
        if i == 0:
            c.set_facecolor("#333"); c.get_text().set_color("white"); c.get_text().set_weight("bold")
        elif j in (0, 1):
            c.get_text().set_family("monospace")

    codes = [
        ("MBOX_DEVICE_START", "0x02", "host->dev", "START, &function, &argbuf, 0"),
        ("MBOX_DEVICE_DONE", "0x04", "dev->host", "DONE, cycles, dma, tot, dma, issue, compute"),
        ("MBOX_DEVICE_STOP", "0x0F", "host->dev", "exit the device loop"),
        ("MBOX_DEVICE_LOGLVL", "0x10", "host->dev", "LOGLVL, value (ignored)"),
        ("MBOX_DONE_WORDS", "7", "—", "words in a DONE reply (DONE incl.)"),
    ]
    ax.text(0.04, 0.37, "Mailbox protocol (identical to HERO hero_api.h / sw_mailbox.h)", fontsize=11, weight="bold")
    t2 = ax.table(cellText=[list(r) for r in codes], colLabels=["Code", "Value", "Dir.", "Message words"],
                  colWidths=[0.27, 0.08, 0.12, 0.53], bbox=[0.03, 0.10, 0.52, 0.25], cellLoc="left")
    t2.auto_set_font_size(False); t2.set_fontsize(7.4)
    for (i, j), c in t2.get_celld().items():
        c.set_edgecolor("#999")
        if i == 0:
            c.set_facecolor("#333"); c.get_text().set_color("white"); c.get_text().set_weight("bold")
        elif j in (0, 1):
            c.get_text().set_family("monospace")

    # Handshake sequence diagram
    ax.text(0.58, 0.905, "Ready handshake", fontsize=11, weight="bold")
    ax.text(0.58, 0.885, "shared memory may survive between two runs", fontsize=7.5, color="#555", style="italic")
    hx, dx = 0.63, 0.90
    top, bot = 0.835, 0.10
    for x, name, col in [(hx, "Host (RTEMS)", "#4C78A8"), (dx, "Device (MAGIA)", "#59A14F")]:
        ax.add_patch(Rectangle((x - 0.06, top - 0.005), 0.12, 0.035, fc=col, ec="black", lw=0.8))
        ax.text(x, top + 0.012, name, ha="center", va="center", color="white", weight="bold", fontsize=9)
        ax.plot([x, x], [bot, top - 0.005], color="#666", lw=1, ls="--")
    steps = [
        (hx, "flag = 0, addresses = 0", "invalidate stale leftovers"),
        (hx, "fence w,w", None),
        (hx, "initialize the two mailboxes", "ring_buf @0x..100 / 0x..200"),
        (hx, "write OFL_H2A_ADDR / OFL_A2H_ADDR", None),
        (hx, "fence w,w", None),
        (hx, "flag = 0xCAFEBABE   (LAST)", None),
        (hx, "fetch_enable MAGIA", "only after memory is set up"),
    ]
    y = 0.775
    for x, s, sub in steps:
        ax.text(x + 0.012, y, "• " + s, fontsize=7.8, va="center", family="monospace")
        if sub:
            ax.text(x + 0.025, y - 0.022, sub, fontsize=6.8, va="center", color="#555", style="italic")
            y -= 0.022
        y -= 0.036
    y -= 0.01
    ax.annotate("", xy=(dx, y + 0.005), xytext=(hx, y + 0.005),
                arrowprops=dict(arrowstyle="->", color="#C0392B", lw=1.4))
    ax.text((hx + dx) / 2, y + 0.017, "flag == OFL_READY_MAGIC", ha="center", fontsize=7.5, color="#C0392B")
    y -= 0.04
    dsteps = ["wait flag == 0xCAFEBABE", "fence r,r", "read OFL_H2A_ADDR / A2H_ADDR", "fence r,w", "flag = 0   (consume)"]
    for s in dsteps:
        ax.text(dx - 0.012, y, s + " •", fontsize=7.8, va="center", ha="right", family="monospace")
        y -= 0.036
    ax.annotate("", xy=(hx, y), xytext=(dx, y), arrowprops=dict(arrowstyle="->", color="#2E7D32", lw=1.4))
    ax.text((hx + dx) / 2, y + 0.012, "mailbox traffic: START / DONE / STOP", ha="center", fontsize=7.5, color="#2E7D32")

    ax.text(0.5, 0.03, "Generated from offload_layout.h – 2026-12-28", ha="center", fontsize=7, color="#888")
    pdf.savefig(fig); plt.close(fig)

    # ---------------- Page 3: OpenMP devices ----------------
    fig = plt.figure(figsize=A4L)
    ax = fig.add_axes([0, 0, 1, 1]); ax.set_xlim(0, 1); ax.set_ylim(0, 1); ax.axis("off")
    ax.text(0.5, 0.965, "libopenmptargetmagia – two OpenMP devices on the same MAGIA", ha="center", fontsize=16, weight="bold")
    ax.text(0.5, 0.937, "as HERO: HERODEV_SVM 0 / HERODEV_MEMCPY 1   ·   devices differ only in data_alloc / submit / retrieve / delete",
            ha="center", fontsize=8.5, color="#555")

    cols = [("__tgt_rtl_*", 0.03, 0.17, "#333"),
            ("MAGIADEV_MEMCPY  (1)", 0.20, 0.38, C_HEAP),
            ("MAGIADEV_SHMMEM  (0)", 0.58, 0.39, C_SHM)]
    rows3 = [
        ("init_device", "first call (any device): magia_dev_init() resets mailboxes and L2 heap,\nallocates dev_arg_buf in the L2 heap; next calls: only mark the device", "same (shared state)"),
        ("load_binary", "first call: resolve entries in the MAGIA .symtab, load the ELF,\nfetch enable; next device: returns the same table", "same (one MAGIA, one ELF)"),
        ("data_alloc", "kind DEFAULT or DEVICE, else NULL (\"FAIL: MEMCPY: kind ...\");\ndata_alloc() from the L2 heap [0xC001_0000, 0xC100_0000)", "kind DEFAULT or SHARED, else NULL; hst_ptr if [hst_ptr, +size) is in\n.omp_offloaded_buffer_L2, else NULL (\"SHMMEM: refused host buffer\";\nkind SHARED: \"... without valid host buffer ... not supported yet\")"),
        ("data_submit", "copy host -> L2 heap (\"to\")", "no copy; checks tgt_ptr == hst_ptr and in section"),
        ("run_target_region", "argument addresses -> dev_arg_buf (L2 heap); START, &kernel, &argbuf, 0;\nwait DONE + 6 words without limit (OFL_MBOX_WAIT_FOREVER); fence r,r", "same"),
        ("data_retrieve", "copy L2 heap -> host (\"from\")", "no copy (MAGIA wrote the host buffer);\nchecks tgt_ptr == hst_ptr and in section"),
        ("data_delete", "data_free() check (bump allocator: nothing reclaimed)", "no-op; checks tgt_ptr in section"),
        ("deinit_device", "last initialized device: STOP, mailboxes released", "same"),
    ]
    top3, rh = 0.885, 0.068
    for name, x, w, col in cols:
        ax.add_patch(Rectangle((x, top3), w, 0.035, fc=col, ec="black", lw=0.6))
        ax.text(x + 0.008, top3 + 0.0175, name, va="center", fontsize=8.5, weight="bold", color="white",
                family="monospace" if "*" in name else None)
    y = top3
    for i, (f, m, sh) in enumerate(rows3):
        y -= rh
        for (name, x, w, col) in cols:
            ax.add_patch(Rectangle((x, y), w, rh, fc="#F7F7F7" if i % 2 else "white", ec="#AAA", lw=0.5))
        ax.text(cols[0][1] + 0.008, y + rh / 2, f, va="center", fontsize=8, family="monospace", weight="bold")
        ax.text(cols[1][1] + 0.008, y + rh / 2, m, va="center", fontsize=7.2)
        ax.text(cols[2][1] + 0.008, y + rh / 2, sh, va="center", fontsize=7.2,
                color="#0B3D36" if sh not in ("same", "same (shared state)", "same (one MAGIA, one ELF)") else "#777")

    yb = y - 0.05
    ax.text(0.03, yb, "Notes", fontsize=11, weight="bold")
    notes = [
        "Shared by both devices: mailboxes, L2 heap, dev_arg_buf (MAGIA always reads the argument addresses from the L2), loaded ELF.",
        "SHMMEM buffers: static/global only, placed with MAGIA_OMP_SHARED (magia_api.h); the section is NOLOAD -> initialize in code.",
        "No fences/cache maintenance for SHMMEM: the L2 is never cached; the START push in the h2a ring follows a fence w,w (ringbuf.h).",
        "omp_target_alloc / llvm_omp_target_alloc_shared (hst_ptr == NULL) on SHMMEM and '#pragma omp requires unified_shared_memory'"
        "\n   are not supported. Allocation kinds: enum TargetAllocTy in omptarget_minimal.h (same values as libomptarget).",
        "Mailboxes: unlimited wait by default (OFL_MBOX_WAIT_MS = OFL_MBOX_WAIT_FOREVER, mailbox.h), as HERO; a finite timeout in ms via cxxflags.",
        "test_omp_offload (TEST_OMP_SUMVEC): sum on SHMMEM (zero copy), sum on MEMCPY (stack buffers), SHMMEM refuses a stack buffer"
        "\n   and kind SHARED without host buffer.",
    ]
    yk = yb - 0.035
    for n in notes:
        ax.text(0.035, yk, "• " + n, fontsize=7.8, va="top")
        yk -= 0.028 * (1 + n.count("\n"))

    ax.text(0.5, 0.03, "Generated from libopenmptargetmagia/rtl.cpp – 2026-11-20", ha="center", fontsize=7, color="#888")
    pdf.savefig(fig); plt.close(fig)
print("ok")
