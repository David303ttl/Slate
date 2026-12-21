# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Production boot-control, reset and transfer ordering and ARM instruction checks."""
from slate_tools.build import toolchain
from slate_tools.common.paths import ROOT
from copy import deepcopy
import json
import re
from pathlib import Path
import tempfile
from unittest.mock import patch
from slate_tools.generation import maintenance
from slate_tools.build import production
def run(*, inspect_arm=True):
    directory = ROOT / 'build' / 'boot-control'
    directory.mkdir(parents=True, exist_ok=True)
    from slate_tools.checks.host_tests import build_targets
    build_targets('boot_reset', 'boot_control', 'boot_firmware', 'boot_flash',
                  'boot_reset_capture', 'boot_platform')
    executable_directory = ROOT / 'build' / 'host-tests'
    suffix = toolchain.host_executable_suffix()

    def host(name, arguments=()):
        toolchain.run([executable_directory / (name + suffix), *arguments])

    host('boot_reset')
    application = production.BUILD / 'slate_application.developer.bin'
    host('boot_control', (application,))
    host('boot_firmware', (application,))
    host('boot_flash')
    host('boot_reset_capture')
    host('boot_platform')
    data=json.loads((ROOT/'definitions/boot/maintenance.json').read_text())
    if maintenance.render(data)!=maintenance.render(deepcopy(data)): raise RuntimeError('maintenance generation nondeterministic')
    with tempfile.TemporaryDirectory(dir=directory) as temp:
        root=Path(temp);maintenance.generate(root=root);maintenance.generate(root=root,check=True)
        path=root/maintenance.DIRECTORY/'maintenance.h';path.write_text('stale')
        try: maintenance.generate(root=root,check=True)
        except ValueError: pass
        else: raise RuntimeError('stale maintenance output admitted')
    with tempfile.TemporaryDirectory(dir=directory) as temp:
        root = Path(temp)
        definition = root / 'definitions/boot/maintenance.json'
        definition.parent.mkdir(parents=True)
        for text in ('{"schema":1,"schema":1}', '{"display":{"columns":20,"columns":20}}'):
            definition.write_text(text, encoding='utf-8')
            with patch.object(maintenance, 'ROOT', root):
                try: maintenance.generate(root=root)
                except ValueError as error: assert 'duplicate JSON key' in str(error)
                else: raise RuntimeError('duplicate maintenance JSON key admitted')
    for mutation in (lambda d:d['actions'][1].update(id=d['actions'][0]['id']),lambda d:d['actions'][1].update(available=False),lambda d:d['actions'][2].update(confirmation=True),lambda d:d['actions'][0].update(label='x'*21),lambda d:d.update(schema=2),lambda d:d['reasons'][0].update(id='not-an-identifier')):
        changed=deepcopy(data);mutation(changed)
        try: maintenance.render(changed)
        except ValueError: pass
        else: raise RuntimeError('malformed maintenance metadata admitted')
    if not inspect_arm:
        print('PASS host boot-control fixtures and generated maintenance metadata')
        return
    disassembly=toolchain.run([toolchain.tool('SLATE_ARM_OBJDUMP'),'-d',production.BUILD/'slate_bootloader.elf'],capture=True)
    def block(symbol,text=disassembly):
        match=re.search(r'^[0-9a-f]+ <'+re.escape(symbol)+r'>:\n(.*?)(?=\n\n|\Z)',text,re.M|re.S)
        if not match: raise RuntimeError('missing ARM boundary '+symbol)
        return match[1]
    branch=block('branch_to_image')
    sequence=('BASEPRI','FAULTMASK','CONTROL','MSP','PRIMASK','bx\tr1')
    position=-1
    for token in sequence:
        found=branch.find(token,position+1)
        if found<0: raise RuntimeError('transfer register/branch order '+token)
        position=found
    executable=branch[:branch.find('bx\tr1')]
    if re.search(r'\b(push|pop|bl|blx)\b',executable) or re.search(r'\b(sp|r7)\b',executable): raise RuntimeError('stack-dependent naked transfer')
    startup=block('Reset_Handler')
    if startup.index('<slate_platform_boot_capture>')>startup.index('<slate_copy_section>'): raise RuntimeError('reset capture after initialization')
    fpscr_read=startup.find('vmrs')
    fpscr_write=startup.find('vmsr')
    first_section_copy=startup.index('<slate_copy_section>')
    if fpscr_read<0 or fpscr_write<0 or not fpscr_read<fpscr_write<first_section_copy:
        raise RuntimeError('FPSCR contract missing or applied after runtime initialization')
    sram_disassembly=toolchain.run(
        [toolchain.tool('SLATE_ARM_OBJDUMP'),'-d','-j','.flash_busy',production.BUILD/'slate_bootloader.elf'],capture=True)
    busy=block('flash_busy',sram_disassembly)
    if re.search(r'\b(bl|blx)\b|<(?!flash_busy(?:\+|>))',busy):
        raise RuntimeError('Flash busy path references a symbol outside its SRAM routine')
    print('PASS ARM Flash launch, busy poll and timeout reset stay in SRAM1')
    app=toolchain.run([toolchain.tool('SLATE_ARM_OBJDUMP'),'-d',production.BUILD/'slate_application.elf'],capture=True)
    app_startup=block('Reset_Handler',app)
    app_fpscr_read=app_startup.find('vmrs')
    app_fpscr_write=app_startup.find('vmsr')
    app_first_section_copy=app_startup.index('<slate_copy_section>')
    if (app_fpscr_read<0 or app_fpscr_write<0 or
            not app_fpscr_read<app_fpscr_write<app_first_section_copy):
        raise RuntimeError('application FPSCR contract missing or applied after runtime initialization')
    if '<slate_reset_classify>' in app or '<slate_platform_rom_dfu>' in app: raise RuntimeError('application reconsumes reset requests')
    usages=[]
    for path in (production.BUILD/'CMakeFiles/slate_bootloader.dir').rglob('*.su'):
        for line in path.read_text().splitlines():
            _,size,kind=line.rsplit('\t',2)
            if kind!='static': raise RuntimeError('unbounded boot stack frame '+line)
            usages.append(int(size))
    print(f'PASS ARM startup/FPSCR/transfer inspection: largest compiler frame {max(usages)} bytes; sum of all bootloader frames {sum(usages)} bytes; 16 KiB reservation, measured R5 use NOT RUN')
    print('PASS generated maintenance metadata: deterministic, stale/malformed rejection')


def run_host():
    run(inspect_arm=False)
