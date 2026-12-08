#!/usr/bin/env python3
"""Enable an exit diagnostic in the isolated ARMv5 validation kernel only."""
import argparse
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument("--disable", action="store_true")
args = parser.parse_args()

tree = Path("/home/unix/mk500-android16/gui-validation-kernel")
source = tree / "kernel/exit.c"
text = source.read_text()
anchor = "\tint group_dead;\n\n\tprofile_task_exit(tsk);"
replacement = '''\tint group_dead;

\t/* MK500_GUI_VALIDATION_PID1_TRACE: this is never a hardware kernel. */
\tif (tsk->pid == 1) {
\t\tstruct pt_regs *r = task_pt_regs(tsk);
\t\tprintk(KERN_EMERG "GUI validation PID1 exit code=%lx pc=%08lx lr=%08lx r7=%lu sp=%08lx\\n",
\t\t       code, r->ARM_pc, r->ARM_lr, r->ARM_r7, r->ARM_sp);
\t\tdump_stack();
\t}

\tprofile_task_exit(tsk);'''
if args.disable:
    if replacement in text:
        source.write_text(text.replace(replacement, anchor, 1))
elif "MK500_GUI_VALIDATION_PID1_TRACE" not in text:
    if anchor not in text:
        raise RuntimeError("The validation-only trace anchor changed")
    source.write_text(text.replace(anchor, replacement, 1))
print(source)
