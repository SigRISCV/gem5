import argparse
import sys

import m5
from m5 import (
    debug,
    event,
    trace,
)
from m5.objects import *

CPU_TYPES = {
    "atomic": RiscvAtomicSimpleCPU,
    "timing": RiscvTimingSimpleCPU,
    "minor": RiscvMinorCPU,
    "o3": RiscvO3CPU,
}

ROUNDS_TO_DEC_LATENCY = {9: 3, 6: 2, 3: 1}


class L1Cache(Cache):
    assoc = 2
    tag_latency = 2
    data_latency = 2
    response_latency = 2
    mshrs = 4
    tgts_per_mshr = 20


class L1ICache(L1Cache):
    size = "16KiB"


class L1DCache(L1Cache):
    size = "64KiB"


class L2Cache(Cache):
    size = "256KiB"
    assoc = 8
    tag_latency = 20
    data_latency = 20
    response_latency = 20
    mshrs = 20
    tgts_per_mshr = 12


def apply_crypdom_isa_args(cpu, args):
    dec_lat = (
        args.crypdom_dec_latency
        if args.crypdom_dec_latency is not None
        else ROUNDS_TO_DEC_LATENCY.get(args.crypdom_rounds, 3)
    )
    for isa in cpu.isa:
        isa.enable_crypdom = args.crypdom
        isa.crypdom_rounds = args.crypdom_rounds
        isa.crypdom_dec_latency = dec_lat
        isa.crypdom_enc_latency = args.crypdom_enc_latency
        isa.crypdom_bypass_cipher = args.crypdom_bypass_cipher
        isa.crypdom_trace_faults = args.crypdom_trace_faults


def build_system(args):
    cpu_cls = CPU_TYPES[args.cpu_type]

    system = RiscvSystem(mmap_using_noreserve=True)
    system.mem_mode = cpu_cls.memory_mode()
    system.mem_ranges = [AddrRange(0x80000000, size=args.mem_size)]

    system.workload = m5.objects.RiscvBareMetal()
    system.workload.bootloader = args.kernel
    system.workload.remote_gdb_port = args.remote_gdb_port
    system.workload.wait_for_remote_gdb = args.wait_gdb

    system.clk_domain = SrcClockDomain()
    system.clk_domain.clock = args.sys_clock
    system.clk_domain.voltage_domain = VoltageDomain()

    system.cpu_voltage_domain = VoltageDomain()
    system.cpu_clk_domain = SrcClockDomain()
    system.cpu_clk_domain.clock = args.cpu_clock
    system.cpu_clk_domain.voltage_domain = system.cpu_voltage_domain

    system.cpu = cpu_cls(clk_domain=system.cpu_clk_domain, cpu_id=0)

    system.l2cache = L2Cache()
    system.l2bus = L2XBar()
    system.membus = SystemXBar()
    system.system_port = system.membus.cpu_side_ports

    system.rtc = RiscvRTC(frequency=Frequency("100MHz"))
    system.clint = Clint(pio_addr=0x2000000, pio_size=0xC000, num_threads=1)
    system.clint.int_pin = system.rtc.int_pin
    system.clint.pio = system.membus.mem_side_ports

    system.cpu.icache = L1ICache()
    system.cpu.dcache = L1DCache()

    system.l2bus.mem_side_ports = system.l2cache.cpu_side
    system.l2cache.mem_side = system.membus.cpu_side_ports
    system.cpu.icache.mem_side = system.l2bus.cpu_side_ports
    system.cpu.dcache.mem_side = system.l2bus.cpu_side_ports

    system.cpu.icache_port = system.cpu.icache.cpu_side
    system.cpu.dcache_port = system.cpu.dcache.cpu_side
    system.cpu.mmu.itb.walker.port = system.membus.cpu_side_ports
    system.cpu.mmu.dtb.walker.port = system.membus.cpu_side_ports

    system.cpu.createInterruptController()
    system.cpu.createThreads()
    apply_crypdom_isa_args(system.cpu, args)

    system.mem_ctrl = MemCtrl()
    system.mem_ctrl.dram = DDR3_1600_8x8()
    system.mem_ctrl.dram.range = system.mem_ranges[0]
    system.mem_ctrl.dram.device_size = "2048MiB"
    system.mem_ctrl.port = system.membus.mem_side_ports

    return system


def main():
    parser = argparse.ArgumentParser(
        description="CrypDom RISC-V bare-metal runner"
    )
    parser.add_argument(
        "--kernel", required=True, help="Bare-metal ELF to load"
    )
    parser.add_argument(
        "--cpu-type",
        choices=sorted(CPU_TYPES),
        default="atomic",
        help="CPU model to use",
    )
    parser.add_argument("--sys-clock", default="1GHz")
    parser.add_argument("--cpu-clock", default="1GHz")
    parser.add_argument("--mem-size", default="256MiB")
    parser.add_argument("--max-ticks", type=int, default=0)
    parser.add_argument("--remote-gdb-port", type=int, default=0)
    parser.add_argument("--wait-gdb", action="store_true")
    parser.add_argument("--debug-flags", default="")
    parser.add_argument("--debug-file", default="")
    parser.add_argument("--debug-start", type=int, default=0)

    # CrypDom runtime configuration flags
    parser.add_argument(
        "--crypdom",
        action=argparse.BooleanOptionalAction,
        default=True,
        help="Enable CrypDom ISA extension (default: True)",
    )
    parser.add_argument(
        "--crypdom-rounds",
        type=int,
        choices=(9, 6, 3),
        default=9,
        help="QARMAv2-64-128 round count (9/6/3)",
    )
    parser.add_argument(
        "--crypdom-dec-latency",
        type=int,
        default=None,
        help="Extra cycles for LF/CALLEERESTORE decryption (default: 9->3, 6->2, 3->1)",
    )
    parser.add_argument(
        "--crypdom-enc-latency",
        type=int,
        default=0,
        help="Extra cycles for SF/CALLEESAVE encryption (default: 0, hidden by DTLB)",
    )
    parser.add_argument(
        "--crypdom-bypass-cipher",
        action="store_true",
        default=False,
        help="Bypass QARMAv2 computation while keeping pipeline timing",
    )
    parser.add_argument(
        "--crypdom-trace-faults",
        action="store_true",
        default=False,
        help="Print CrypDom fault diagnostics to stderr",
    )
    args = parser.parse_args()

    system = build_system(args)
    Root(full_system=True, system=system)
    m5.instantiate()

    debug_flags = [
        flag.strip() for flag in args.debug_flags.split(",") if flag.strip()
    ]
    for flag in debug_flags:
        if flag not in debug.flags:
            print(f"invalid debug flag '{flag}'")
            continue
        debug.flags[flag].enable()

    if args.debug_file:
        trace.output(args.debug_file)

    if args.debug_start > 0:
        trace.disable()
        e = event.create(trace.enable, event.Event.Debug_Enable_Pri)
        event.mainq.schedule(e, args.debug_start)

    if args.max_ticks > 0:
        exit_event = m5.simulate(args.max_ticks)
    else:
        exit_event = m5.simulate()

    cause = exit_event.getCause()
    code = exit_event.getCode()
    print(f"Simulation exiting @ tick {m5.curTick()} because {cause} (code={code})")
    if cause == "crypdebug_exit":
        sys.exit(code)


main()
