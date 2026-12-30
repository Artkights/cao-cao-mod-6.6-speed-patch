#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""离线校验 6.4（Ccz64）阶段加速桩的操作数解析与生成结果。

不需要 C++ 编译器：直接对 Ekd5.exe 的磁盘镜像复算 EngineLayout(Resolve64)
那一步已经做过签名校验的定位，再把 Legacy64::BuildStageCode() 的生成规则
重放一遍，用字节级断言证明：

  1. 等待包装 0x42C4E0 及其阶段函数可以被唯一定位；
  2. 阶段函数读速度变量、调延时桩、调等待判定这三处操作数能被正确解出；
  3. 生成出来的 115 字节桩把这三处 + 阶段字节写成了本基底的真实值；
  4. 桩的两个 call 落点确实指向带对应签名的小函数（而不是别的函数中部）；
  5. 阶段代码洞 0x4750DB / 值表 0x475200 在该基底仍是空（0x90）区；
  6. 引擎原生选项数组 0x501A65（不显示生命条）在该基底是 0（原生=显示）。

用法：
    python verify-stage-stub.py --engine "F:/.../基底/洗隋/Ekd5.exe"
    python verify-stage-stub.py --engine Ekd5.exe --reference

--reference 额外断言"用上游原版操作数生成的桩 = Legacy64Data.inc 里的
kStageCode"，用来保护其它 6.4 基底的零行为变化。
"""

from __future__ import annotations

import argparse
import os
import re
import struct
import sys

ORIGIN = 0x400000

# ---- Legacy64.cpp 里的模板偏移（与 BuildStageCode 保持一致） ----
STAGE_ADDRESS = 0x4750DB
STAGE_SPEED_OFFSET = 0x07
STAGE_PHASE_OFFSET = 0x15
STAGE_SLEEP_CALL = 0x57
STAGE_DEADLINE_CALL = 0x65
STAGE_LENGTH = 115

# 上游 v0.61 的 stage_speed() 操作数（原版 6.4 画像）
STOCK_OPERANDS = (0x500F53, 0x4298E7, 0x42C476, 0x4B3D18)

SLEEP_SIGNATURE = bytes.fromhex("55 8B EC FF 75 08 FF 15")
DEADLINE_SIGNATURE = bytes.fromhex("55 8B EC 51 E8")

# 关闭态常量表所在的站点，用于报告"原生字节是否与上游一致"
OFF_TABLES = [
    ("kBuffNative", 0x43C9A2),
    ("kSaveLoadOff", 0x4132FF),
    ("kTurnNoticeOff", 0x44E602),
    ("kStoreOff", 0x43D7ED),
    ("kStorekeeperOff", 0x419796),
    ("kClearOff", 0x412233),
    ("kDeadOffB", 0x45E11E),
    ("kRoutineOff", 0x413383),
]


class Image:
    def __init__(self, path: str) -> None:
        self.path = path
        with open(path, "rb") as handle:
            self.data = handle.read()
        pe = struct.unpack_from("<I", self.data, 0x3C)[0]
        if self.data[pe:pe + 4] != b"PE\0\0":
            raise SystemExit(f"不是 PE 文件: {path}")
        section_count = struct.unpack_from("<H", self.data, pe + 6)[0]
        optional = pe + 24
        self.base = struct.unpack_from("<I", self.data, optional + 28)[0]
        optional_size = struct.unpack_from("<H", self.data, pe + 20)[0]
        table = optional + optional_size
        self.sections = []
        for index in range(section_count):
            entry = table + index * 40
            virtual_size, virtual_address, raw_size, raw_offset = struct.unpack_from(
                "<IIII", self.data, entry + 8)
            characteristics = struct.unpack_from("<I", self.data, entry + 36)[0]
            self.sections.append((virtual_address, max(virtual_size, raw_size),
                                  raw_offset, raw_size, characteristics))

    # -- 地址转换 -----------------------------------------------------------
    def offset(self, address: int) -> int | None:
        rva = address - self.base
        for virtual_address, size, raw_offset, raw_size, _ in self.sections:
            if virtual_address <= rva < virtual_address + size:
                delta = rva - virtual_address
                if delta >= raw_size:
                    return None          # 只在内存里存在的 BSS 尾巴
                return raw_offset + delta
        return None

    def readable(self, address: int, length: int) -> bool:
        rva = address - self.base
        for virtual_address, size, _, raw_size, _ in self.sections:
            if virtual_address <= rva and rva + length <= virtual_address + raw_size:
                return True
        return False

    def bytes_at(self, address: int, length: int) -> bytes:
        offset = self.offset(address)
        if offset is None:
            raise SystemExit(f"地址 0x{address:X} 不在文件映像里")
        return self.data[offset:offset + length]

    def byte_at(self, address: int) -> int:
        return self.bytes_at(address, 1)[0]

    def uint32_at(self, address: int) -> int:
        return struct.unpack("<I", self.bytes_at(address, 4))[0]

    def call_target(self, opcode: int) -> int | None:
        if self.byte_at(opcode) != 0xE8:
            return None
        displacement = struct.unpack("<i", self.bytes_at(opcode + 1, 4))[0]
        return (opcode + 5 + displacement) & 0xFFFFFFFF

    # -- 模式匹配 -----------------------------------------------------------
    def find_pattern(self, pattern: list[int], length_hint: int) -> int | None:
        """在可执行节里找唯一匹配；-1 表示通配。

        以最长的一段固定字节作锚点（通配字节没法直接参与字节串查找），
        命中后用带掩码的逐字节比较确认，最后要求结果唯一。
        """
        size = len(pattern)
        best_start, best_length = 0, 0
        run_start = None
        for index, value in enumerate(pattern + [-1]):
            if value >= 0:
                if run_start is None:
                    run_start = index
            elif run_start is not None:
                if index - run_start > best_length:
                    best_start, best_length = run_start, index - run_start
                run_start = None
        if best_length < 2:
            raise SystemExit("签名缺少足够长的固定字节锚点")
        anchor = bytes(pattern[best_start:best_start + best_length])
        hits: set[int] = set()
        for virtual_address, _, raw_offset, raw_size, characteristics in self.sections:
            if not characteristics & 0x20000000:      # IMAGE_SCN_MEM_EXECUTE
                continue
            chunk = self.data[raw_offset:raw_offset + raw_size]
            start = 0
            while True:
                position = chunk.find(anchor, start)
                if position < 0:
                    break
                start = position + 1
                candidate = position - best_start
                if candidate < 0 or candidate + size > len(chunk):
                    continue
                if all(value < 0 or chunk[candidate + i] == value
                       for i, value in enumerate(pattern)):
                    hits.add(self.base + virtual_address + candidate)
                    if len(hits) > 1:
                        return None
        if len(hits) != 1:
            return None
        return hits.pop()


def match(image: Image, address: int, pattern: list[int]) -> bool:
    raw = image.bytes_at(address, len(pattern))
    return all(value < 0 or raw[index] == value for index, value in enumerate(pattern))


def resolve(image: Image) -> dict:
    wrapper = image.find_pattern(
        [0x55, 0x8B, 0xEC, 0xB9, -1, -1, -1, -1,
         0xE8, -1, -1, -1, -1, 0x85, 0xC0, 0x75, 0x07,
         0xE8, -1, -1, -1, -1, 0xEB, 0xEB, 0x5D, 0xC3], 26)
    if not wrapper:
        raise SystemExit("未找到唯一的 6.4 等待包装（0x42C4E0 签名）")
    stage = image.call_target(wrapper + 8)
    if not stage:
        raise SystemExit("等待包装 +8 处的 call 不是有效目标")
    signature = [0x55, 0x8B, 0xEC, 0x51, 0x0F, 0xB7, 0x0D, -1, -1, -1, -1,
                 0x0F, 0xB6, 0xC1, 0x50, 0x85, 0xC0, 0x75, 0x04, 0x8B, 0xC8, 0xEB, 0x06,
                 0xC1, 0xE9, 0x08, 0x6B, 0xC9, 0x04, 0x83, 0xC1, 0x01, 0x51,
                 0xE8, -1, -1, -1, -1,
                 0x83, 0x7D, 0xF8, 0x00, 0x75, 0x08, 0x8B, 0x4D, 0xFC,
                 0xE8, -1, -1, -1, -1,
                 0xF7, 0xD8, 0x1B, 0xC0, 0x40, 0x8B, 0xE5, 0x5D, 0xC3]
    if not match(image, stage, signature):
        raise SystemExit(f"阶段函数 0x{stage:X} 与本补丁校验过的 6.4 签名不一致")
    speed = image.uint32_at(stage + 7)
    sleep = image.call_target(stage + 33)
    deadline = image.call_target(stage + 47)
    if not speed or not sleep or not deadline:
        raise SystemExit("阶段函数的速度变量/延时桩/等待判定未能解出")

    player = image.find_pattern(
        [0x80, 0x3D, -1, -1, -1, -1, 0x00, 0x75, 0x0B,
         0x8B, 0x4D, 0x08, 0x80, 0x79, 0x05, 0x02, 0x75, 0x02, 0xB0, 0x01], 21)
    phase = image.uint32_at(player + 2) if player else 0
    return {"wrapper": wrapper, "stage": stage, "speed": speed,
            "sleep": sleep, "deadline": deadline, "phase": phase}


def load_template(source_dir: str) -> bytes:
    path = os.path.join(source_dir, "Legacy64Data.inc")
    with open(path, "r", encoding="utf-8", errors="replace") as handle:
        text = handle.read()
    start = text.index("kStageCode[]")
    block = text[start:text.index("};", start)]
    values = [int(value, 16) for value in re.findall(r"0x([0-9A-Fa-f]{2})", block)]
    return bytes(values)


def load_off_tables(source_dir: str) -> dict[str, bytes]:
    path = os.path.join(source_dir, "Legacy64Data.inc")
    with open(path, "r", encoding="utf-8", errors="replace") as handle:
        text = handle.read()
    tables: dict[str, bytes] = {}
    for name, body in re.findall(r"static const BYTE (\w+)\[\] = \{(.*?)\};", text, re.S):
        tables[name] = bytes(int(value, 16) for value in re.findall(r"0x([0-9A-Fa-f]{2})", body))
    return tables


def build_stub(template: bytes, operands: tuple[int, int, int, int]) -> bytes:
    speed, sleep, deadline, phase = operands
    if len(template) != STAGE_LENGTH:
        raise SystemExit(f"模板长度 {len(template)} != {STAGE_LENGTH}")
    if template[STAGE_SPEED_OFFSET - 3:STAGE_SPEED_OFFSET] != b"\x0F\xB7\x0D":
        raise SystemExit("模板速度操作数前缀不是 0F B7 0D")
    if template[STAGE_PHASE_OFFSET - 1] != 0xA0:
        raise SystemExit("模板阶段操作数前缀不是 A0")
    if template[STAGE_SLEEP_CALL] != 0xE8 or template[STAGE_DEADLINE_CALL] != 0xE8:
        raise SystemExit("模板 call 操作码位置与预期不符")
    if template[STAGE_DEADLINE_CALL - 3:STAGE_DEADLINE_CALL] != b"\x8B\x4D\xFC":
        raise SystemExit("模板等待判定前导不是 8B 4D FC")
    stub = bytearray(template)
    struct.pack_into("<I", stub, STAGE_SPEED_OFFSET, speed)
    struct.pack_into("<I", stub, STAGE_PHASE_OFFSET, phase)
    for opcode, target in ((STAGE_SLEEP_CALL, sleep), (STAGE_DEADLINE_CALL, deadline)):
        displacement = target - (STAGE_ADDRESS + opcode + 5)
        if not -0x80000000 <= displacement <= 0x7FFFFFFF:
            raise SystemExit(f"0x{opcode:X} 处的 rel32 超出范围")
        struct.pack_into("<i", stub, opcode + 1, displacement)
    return bytes(stub)


def stub_call(stub: bytes, opcode: int) -> int:
    displacement = struct.unpack_from("<i", stub, opcode + 1)[0]
    return (STAGE_ADDRESS + opcode + 5 + displacement) & 0xFFFFFFFF


class Report:
    def __init__(self) -> None:
        self.failures = 0

    def check(self, ok: bool, text: str) -> None:
        print(("PASS  " if ok else "FAIL  ") + text)
        if not ok:
            self.failures += 1


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", required=True, help="Ekd5.exe 路径")
    parser.add_argument("--source", default=os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                        "..", "source"),
                        help="补丁源码目录（含 Legacy64Data.inc）")
    parser.add_argument("--reference", action="store_true",
                        help="额外断言上游原版操作数能还原 kStageCode")
    args = parser.parse_args()

    source = os.path.normpath(args.source)
    image = Image(args.engine)
    template = load_template(source)
    report = Report()

    print(f"镜像   : {args.engine}")
    print(f"大小   : {len(image.data):,} 字节   ImageBase=0x{image.base:X}")
    print(f"模板   : {len(template)} 字节（kStageCode）")
    resolved = resolve(image)
    print(f"包装   : 0x{resolved['wrapper']:X}")
    print(f"阶段   : 0x{resolved['stage']:X}")
    print(f"速度   : 0x{resolved['speed']:X}")
    print(f"延时桩 : 0x{resolved['sleep']:X}")
    print(f"判定   : 0x{resolved['deadline']:X}")
    print(f"阶段字节: 0x{resolved['phase']:X}")
    print()

    report.check(resolved["phase"] != 0, "阶段字节可定位（引擎侧 0/1/2 = 我军/友军/敌军）")
    report.check(image.bytes_at(resolved["sleep"], len(SLEEP_SIGNATURE)) == SLEEP_SIGNATURE,
                 "延时桩以 55 8B EC FF 75 08 FF 15 开头（Sleep 桩）")
    report.check(image.bytes_at(resolved["deadline"], len(DEADLINE_SIGNATURE)) == DEADLINE_SIGNATURE,
                 "等待判定以 55 8B EC 51 E8 开头（计时比较）")

    operands = (resolved["speed"], resolved["sleep"], resolved["deadline"], resolved["phase"])
    stub = build_stub(template, operands)
    report.check(struct.unpack_from("<I", stub, STAGE_SPEED_OFFSET)[0] == resolved["speed"],
                 "桩内速度变量 = 引擎实测值")
    report.check(struct.unpack_from("<I", stub, STAGE_PHASE_OFFSET)[0] == resolved["phase"],
                 "桩内阶段字节 = 引擎实测值")
    report.check(stub_call(stub, STAGE_SLEEP_CALL) == resolved["sleep"],
                 "桩内延时 call 落点 = 延时桩")
    report.check(stub_call(stub, STAGE_DEADLINE_CALL) == resolved["deadline"],
                 "桩内等待判定 call 落点 = 等待判定")

    cave = image.bytes_at(STAGE_ADDRESS, len(stub))
    report.check(all(byte == 0x90 for byte in cave),
                 f"代码洞 0x{STAGE_ADDRESS:X}..0x{STAGE_ADDRESS + len(stub) - 1:X} 全为 0x90")
    table = image.bytes_at(0x475200, 16)
    report.check(all(byte == 0x90 for byte in table),
                 "阶段值表 0x475200..0x47520F 全为 0x90")

    life = image.byte_at(0x501A65)
    report.check(life == 0,
                 f"原生选项 0x501A65（不显示生命条）= {life:02X}；引擎在 0x43EBFC 用 cmp/jne 跳过血条绘制")
    if image.readable(0x43EBFC, 7):
        head = image.bytes_at(0x43EBFC, 7)
        report.check(head == bytes.fromhex("80 3D 65 1A 50 00 00"),
                     "0x43EBFC 确为 cmp byte [0x501A65],0")

    options = image.bytes_at(0x501A65, 11)
    print(f"选项数组 0x501A65..: {' '.join(f'{byte:02X}' for byte in options)}")

    if args.reference:
        stock = build_stub(template, STOCK_OPERANDS)
        report.check(stock == template, "上游原版操作数生成的桩与 kStageCode 逐字节一致")
    else:
        stock = build_stub(template, STOCK_OPERANDS)
        report.check(stub != template,
                     "本基底生成的桩与上游原版字节不同（说明上游常量不可直接使用）")

    # 关闭态常量表与镜像的比对：仅作信息输出，用于判断哪些 MOD 改过同一字节。
    tables = load_off_tables(source)
    print()
    print("关闭态常量表 vs 该镜像：")
    for name, address in OFF_TABLES:
        table_bytes = tables.get(name)
        if not table_bytes or not image.readable(address, len(table_bytes)):
            print(f"  {name:<18} @0x{address:08X}  （镜像不可读，跳过）")
            continue
        live = image.bytes_at(address, len(table_bytes))
        state = "MATCH" if live == table_bytes else "MISMATCH"
        print(f"  {name:<18} @0x{address:08X}  {state}")
        if live != table_bytes:
            print(f"      stock: {' '.join(f'{b:02X}' for b in table_bytes)}")
            print(f"      live : {' '.join(f'{b:02X}' for b in live)}")
    print()
    print("说明：MISMATCH 表示该 MOD 改过这一字节，旧版「关闭态写常量表」会把它覆盖；")
    print("      修复后的补丁改为回滚到进程启动时抓到的原生字节。")

    print()
    print(f"failures={report.failures}")
    return 1 if report.failures else 0


if __name__ == "__main__":
    sys.exit(main())
