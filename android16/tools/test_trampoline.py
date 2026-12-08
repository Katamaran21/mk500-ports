"""Execute the built ARM page mover; this is not a complete hardware boot."""
import hashlib
import argparse
import json
from pathlib import Path
import re
import struct
import sys

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
args = parser.parse_args()
BUILD = args.build_dir.resolve()
sys.path.insert(0, str(ROOT.parent / "tools/.test-deps"))
import pefile
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM
from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
    UC_ARM_REG_R7, UC_ARM_REG_R10, UC_ARM_REG_R11, UC_ARM_REG_SP, UC_ARM_REG_PC, UC_ARM_REG_CPSR)

raw = (BUILD / "loader/ANDROID.EXE").read_bytes()
pe = pefile.PE(data=raw)
mapping = (BUILD / "loader/ANDROID.map").read_text(errors="replace")
symbols = {m[1]: int(m[2],16) for m in re.finditer(r"\b(MK500LinuxTrampolineBegin|MK500LinuxTrampolineEnd|MK500LinuxCopyMovesBegin|MK500LinuxPhysicalFailure|MK500LinuxPhysicalHalt)\s+([0-9a-fA-F]{8})\b", mapping)}
assert len(symbols) == 5
begin = symbols["MK500LinuxTrampolineBegin"]
code = pe.get_data(begin-pe.OPTIONAL_HEADER.ImageBase,symbols["MK500LinuxTrampolineEnd"]-begin)
fixture = (BUILD / "host/page-move-fixture.bin").read_bytes()
magic, span, pages, count, control, control_bytes, scratch = struct.unpack_from("<7I",fixture)
assert magic == 0x504c4b4d and control_bytes == 0x20000
cursor = 28
physical = struct.unpack_from(f"<{pages}I",fixture,cursor); cursor += pages*4
table = fixture[cursor:cursor+count*12]; cursor += count*12
flat = fixture[cursor:]
assert len(flat) == pages*4096 and span <= len(flat)
lccr = [0x062018f9,0x4013053f,0x110400ef,0x04f0ef04,0,0]
hw = [0x4c354b4d,1,80,0,0x69054118,0x290,0x59de75,0,*lccr,320,240,640,0xa3e10000,153600,0]
hw[3] = -sum(hw)&0xffffffff
handoff = struct.pack("<20I",*hw)
atags = struct.pack("<11I",5,0x54410001,1,4096,0,4,0x54410002,0x03e00000,0xa0000000,0,0)
results = []
for corrupt in (False,True):
    cpu = Uc(UC_ARCH_ARM,UC_MODE_ARM)
    cpu.mem_map(0xa0000000,0x04000000)
    cpu.mem_map(0x44000000,4096)
    for i,pa in enumerate(physical): cpu.mem_write(pa,flat[i*4096:(i+1)*4096])
    cpu.mem_write(control+0x4000,code)
    cpu.mem_write(control+0x6000,table)
    cpu.mem_write(control+0x5100,handoff)
    cpu.mem_write(control+0x5200,atags)
    args = struct.pack("<20I",0,0xa0008000,span,0xa0008000,control,control,control+0x4000,
        control+control_bytes-0x100,control+0x5100,len(atags),0,0,
        (sum(flat[:span])&0xffffffff)^int(corrupt),control,control+0x5000,control+0x6000,count,
        control+0x5200,0xa0000100,49005)
    cpu.mem_write(control+0x5000,args)
    cpu.reg_write(UC_ARM_REG_CPSR,0xd3)
    cpu.reg_write(UC_ARM_REG_R7,control+0x5000)
    cpu.reg_write(UC_ARM_REG_R10,span)
    cpu.reg_write(UC_ARM_REG_R11,0xa0008000)
    cpu.reg_write(UC_ARM_REG_SP,control+control_bytes-0x100)
    start = control+0x4000+symbols["MK500LinuxCopyMovesBegin"]-begin
    halt = control+0x4000+symbols["MK500LinuxPhysicalHalt"]-begin
    stop = halt if corrupt else 0xa0008000
    cpu.emu_start(start,stop,timeout=40_000_000,count=100_000_000)
    assert cpu.reg_read(UC_ARM_REG_PC)==stop
    assert bytes(cpu.mem_read(0xa0008000,span))==flat[:span]
    assert bytes(cpu.mem_read(0xa3e00000,80))==handoff
    assert bytes(cpu.mem_read(0xa0000100,len(atags)))==atags
    assert bytes(cpu.mem_read(control+0x6000,len(table)))==table
    assert bytes(cpu.mem_read(control+0x5000,len(args)))==args
    if not corrupt:
        assert cpu.reg_read(UC_ARM_REG_R0)==0
        assert cpu.reg_read(UC_ARM_REG_R1)==49005
        assert cpu.reg_read(UC_ARM_REG_R2)==0xa0000100
        assert cpu.reg_read(UC_ARM_REG_R3)==0
        assert cpu.reg_read(UC_ARM_REG_CPSR)&0xff==0xd3
    else:
        assert bytes(cpu.mem_read(0xa3e10000,153600))==b'\x00\xf8'*76800
        lcd = struct.unpack("<6I",cpu.mem_read(0x44000000,24))
        assert lcd == ((lccr[0]&~0x400)|0x00200079,*lccr[1:5],0x3f3f3f3f)
        assert struct.unpack("<4I",cpu.mem_read(0xa3e01000,16))==(0xa3e01000,0xa3e10000,0,153600)
        assert struct.unpack("<I",cpu.mem_read(0x44000200,4))[0]==0xa3e01000
    results.append({"bad_checksum":corrupt,"outcome":"rejected before Linux; red diagnostic LCD verified" if corrupt else "reached Linux entry with r0/r1/r2 correct"})
    print(json.dumps(results[-1]),flush=True)
report = {"passed":True,"scope":"compiled physical page mover, Linux LCD handoff, ATAG copy and checksum rejection",
    "full_device_boot_validated":False,"CE5_MMU_switch_emulated":False,
    "kernel_bytes":span,"pages":pages,"moves":count,"cases":results,
    "loader_sha256":hashlib.sha256(raw).hexdigest(),
    "check_loader_sha256":hashlib.sha256((BUILD/"loader/ANDCHECK.EXE").read_bytes()).hexdigest(),
    "kernel_sha256":hashlib.sha256((BUILD/"kernel.zImage").read_bytes()).hexdigest()}
(BUILD/"loader-validation.json").write_text(json.dumps(report,indent=2)+"\n")
print("PASS: compiled ARM mover preserves Linux and passes the ARM boot arguments",flush=True)
