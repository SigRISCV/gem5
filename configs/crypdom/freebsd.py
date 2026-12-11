import argparse
import subprocess
from pathlib import Path

import m5

from gem5.components.boards.riscv_board import RiscvBoard
from gem5.components.cachehierarchies.classic.private_l1_private_l2_walk_cache_hierarchy import (
    PrivateL1PrivateL2WalkCacheHierarchy,
)
from gem5.components.memory import SingleChannelDDR3_1600
from gem5.components.processors.cpu_types import (
    CPUTypes,
    get_cpu_type_from_str,
)
from gem5.components.processors.simple_processor import SimpleProcessor
from gem5.isas import ISA
from gem5.resources.resource import (
    BootloaderResource,
    DiskImageResource,
    KernelResource,
)
from gem5.simulate.exit_event import ExitEvent
from gem5.simulate.exit_event_generators import save_checkpoint_generator
from gem5.simulate.simulator import Simulator
from gem5.utils.requires import requires

DEFAULT_ROOT_MOUNTFROM = "ufs:/dev/ufs/root"
DEFAULT_ROOTDEVNAME = r"ufs:/dev/ufs/root"
RED_HERRING_INTERPRETER = "/red/herring"
ROUNDS_TO_DEC_LATENCY = {9: 3, 6: 2, 3: 1}


def default_repo_root() -> Path:
    return Path(__file__).resolve().parents[4]


def default_path(*parts: str) -> str:
    return str(default_repo_root().joinpath(*parts))


class FreebsdRiscvBoard(RiscvBoard):
    """RISC-V FreeBSD board with explicit virt-style boot defaults."""

    def __init__(
        self,
        clk_freq,
        processor,
        memory,
        cache_hierarchy,
        root_mountfrom,
        rootdevname,
        serial_device,
        boot_verbose,
    ):
        self._freebsd_root_mountfrom = root_mountfrom
        self._freebsd_rootdevname = rootdevname
        self._freebsd_serial_device = serial_device
        self._freebsd_boot_verbose = boot_verbose
        super().__init__(clk_freq, processor, memory, cache_hierarchy)

    def get_default_kernel_args(self):
        args = [
            f"console={self._freebsd_serial_device}",
            "boot_serial=YES",
            f"vfs.root.mountfrom={self._freebsd_root_mountfrom}",
            f"ROOTDEVNAME={self._freebsd_rootdevname}",
        ]
        if self._freebsd_boot_verbose:
            args.append("boot_verbose=YES")
        return args


def parse_kernel_args(raw_args: str):
    if not raw_args:
        return []
    return [arg for arg in raw_args.split() if arg]


def prepare_kernel_image(kernel_path: str, bootloader_path: str) -> str:
    patched_kernel = Path(m5.options.outdir) / "freebsd-kernel.gem5"
    interp = subprocess.run(
        ["patchelf", "--print-interpreter", kernel_path],
        check=False,
        capture_output=True,
        text=True,
    )
    if interp.returncode != 0:
        return kernel_path
    if interp.stdout.strip() != RED_HERRING_INTERPRETER:
        return kernel_path

    subprocess.run(
        [
            "patchelf",
            "--set-interpreter",
            bootloader_path,
            "--output",
            str(patched_kernel),
            kernel_path,
        ],
        check=True,
    )
    return str(patched_kernel)


def configure_crypdom_cores(processor, args):
    dec_lat = (
        args.crypdom_dec_latency
        if args.crypdom_dec_latency is not None
        else ROUNDS_TO_DEC_LATENCY.get(args.crypdom_rounds, 3)
    )
    for core in processor.get_cores():
        cpu = core.get_simobject()
        for isa in cpu.isa:
            isa.enable_crypdom = args.crypdom
            isa.crypdom_rounds = args.crypdom_rounds
            isa.crypdom_dec_latency = dec_lat
            isa.crypdom_enc_latency = args.crypdom_enc_latency
            isa.crypdom_bypass_cipher = args.crypdom_bypass_cipher
            isa.crypdom_trace_faults = args.crypdom_trace_faults
            isa.crypdom_vmap_stack_entries = args.crypdom_vmap_stack_entries
        if args.close_store_early_issue and hasattr(
            cpu, "executeAllowEarlyMemoryIssue"
        ):
            cpu.executeAllowEarlyMemoryIssue = False


def build_board(args):
    cpu_type = get_cpu_type_from_str(args.cpu_type)

    cache_hierarchy = PrivateL1PrivateL2WalkCacheHierarchy(
        l1d_size="64KiB",
        l1i_size="16KiB",
        l2_size="256KiB",
    )

    memory = SingleChannelDDR3_1600(size=args.mem_size)
    processor = SimpleProcessor(
        cpu_type=cpu_type, isa=ISA.RISCV, num_cores=args.num_cores
    )
    configure_crypdom_cores(processor, args)

    board = FreebsdRiscvBoard(
        clk_freq=args.sys_clock,
        processor=processor,
        memory=memory,
        cache_hierarchy=cache_hierarchy,
        root_mountfrom=args.root_mountfrom,
        rootdevname=args.rootdevname,
        serial_device=args.serial_device,
        boot_verbose=args.boot_verbose,
    )

    kernel_args = board.get_default_kernel_args()
    kernel_args.extend(parse_kernel_args(args.kernel_args))
    print(f"kernel_args: {kernel_args}")
    kernel_path = prepare_kernel_image(args.kernel, args.bootloader)
    checkpoint = (
        Path(args.restore_checkpoint) if args.restore_checkpoint else None
    )

    board.set_kernel_disk_workload(
        bootloader=BootloaderResource(args.bootloader, architecture=ISA.RISCV),
        kernel=KernelResource(kernel_path, architecture=ISA.RISCV),
        disk_image=DiskImageResource(args.disk_image),
        readfile=args.readfile or None,
        kernel_args=kernel_args,
        exit_on_work_items=False,
        checkpoint=checkpoint,
    )
    if args.bench_image and Path(args.bench_image).is_file():
        board.set_secondary_disk_image(DiskImageResource(args.bench_image))
    board.platform.terminal.outfile = "file"
    return board


def main():
    requires(isa_required=ISA.RISCV)

    parser = argparse.ArgumentParser(
        description="Boot FreeBSD on gem5 RISC-V with CrypDom runtime options."
    )
    parser.add_argument(
        "--bootloader",
        default=default_path(
            "build", "opensbi", "platform", "generic", "firmware", "fw_jump.elf"
        ),
    )
    parser.add_argument(
        "--kernel",
        default=default_path(
            "rootfs", "freebsd_sysroot", "boot", "kernel", "kernel"
        ),
    )
    parser.add_argument(
        "--disk-image",
        default=default_path("rootfs", "freebsd_sysroot.img"),
    )
    parser.add_argument("--bench-image", default="")
    parser.add_argument(
        "--cpu-type",
        choices=("atomic", "timing", "minor", "o3"),
        default="atomic",
    )
    parser.add_argument("--num-cores", type=int, default=1)
    parser.add_argument("--sys-clock", default="1GHz")
    parser.add_argument("--mem-size", default="2GiB")
    parser.add_argument("--serial-device", default="ttyS0")
    parser.add_argument("--root-mountfrom", default=DEFAULT_ROOT_MOUNTFROM)
    parser.add_argument("--rootdevname", default=DEFAULT_ROOTDEVNAME)
    parser.add_argument("--boot-verbose", action="store_true")
    parser.add_argument("--kernel-args", default="")
    parser.add_argument("--max-ticks", type=int, default=0)
    parser.add_argument("--checkpoint-dir", default="")
    parser.add_argument("--restore-checkpoint", default="")
    parser.add_argument("--readfile", default="")
    parser.add_argument("--close-store-early-issue", action="store_true")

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
        "--crypdom-vmap-stack-entries",
        type=int,
        default=16,
        help="Entries in LIFO hardware Vmap Stack (0=off, default 16 ~320B)",
    )
    parser.add_argument(
        "--crypdom-enc-latency",
        type=int,
        default=0,
        help="Extra cycles for SF/CALLEESAVE encryption (default: 0)",
    )
    parser.add_argument(
        "--crypdom-bypass-cipher",
        action="store_true",
        default=False,
    )
    parser.add_argument(
        "--crypdom-trace-faults",
        action="store_true",
        default=False,
    )
    args = parser.parse_args()

    for path_name in (args.bootloader, args.kernel, args.disk_image):
        if not Path(path_name).is_file():
            raise FileNotFoundError(f"required file not found: {path_name}")
    if args.readfile and not Path(args.readfile).is_file():
        raise FileNotFoundError(f"readfile not found: {args.readfile}")
    if args.restore_checkpoint and not Path(args.restore_checkpoint).is_dir():
        raise FileNotFoundError(
            f"checkpoint directory not found: {args.restore_checkpoint}"
        )

    board = build_board(args)
    on_exit_event = None
    if args.checkpoint_dir:
        on_exit_event = {
            ExitEvent.CHECKPOINT: save_checkpoint_generator(
                Path(args.checkpoint_dir)
            )
        }
    simulator = Simulator(
        board=board,
        on_exit_event=on_exit_event,
        max_ticks=m5.MaxTick if args.max_ticks == 0 else args.max_ticks,
    )

    print(
        f"CrypDom config: enabled={args.crypdom}, rounds={args.crypdom_rounds}, "
        f"dec_latency={args.crypdom_dec_latency}, enc_latency={args.crypdom_enc_latency}, "
        f"bypass={args.crypdom_bypass_cipher}"
    )
    print("Beginning FreeBSD boot simulation!")
    simulator.run()
    print(
        f"Simulation exiting @ tick {simulator.get_current_tick()} "
        f"because {simulator.get_last_exit_event_cause()}"
    )


if __name__ in ("__m5_main__", "__main__"):
    main()
