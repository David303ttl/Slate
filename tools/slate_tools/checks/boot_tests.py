# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Host execution of the production installed-image admission and hashing code."""
from slate_tools.build import toolchain
from slate_tools.common.paths import ROOT
import hashlib
from pathlib import Path
import struct
from slate_tools.images import application_image as image
from slate_tools.images import application_format as fmt
from slate_tools.build import production

def run(*, directory: Path | None = None):
    directory = directory or ROOT / 'build/boot-host'
    directory.mkdir(parents=True, exist_ok=True)
    from slate_tools.checks.host_tests import build_targets
    build_targets('image_admission')
    executable = ROOT / 'build/host-tests' / ('image_admission' + toolchain.host_executable_suffix())
    fixture=directory/'fixture.bin';checks=0
    def call(data,mode='admit',argument=None):
        nonlocal checks
        fixture.write_bytes(data)
        result=toolchain.run([executable,mode,fixture,*([str(argument)] if argument is not None else [])],capture=True).strip()
        checks+=1
        return result
    layout=production._layout()
    for size in (0,1,55,56,63,64,65,129):
        data=bytes((n*37+11)%256 for n in range(size))
        if call(data,'hash',64)!=hashlib.sha256(data).hexdigest(): raise RuntimeError('SHA-256 boundary mismatch')
    data=bytes((n*37+11)%256 for n in range(129))
    for chunk in (1,7,63,65,1024):
        if call(data,'hash',chunk)!=hashlib.sha256(data).hexdigest(): raise RuntimeError('SHA-256 chunk mismatch')
    raw=(production.BUILD/'slate_application.developer.bin').read_bytes()
    # Existing independent Python verifier is the encoding oracle.
    image.verify(raw,layout)
    def admit(data,reason=0,fail=None):
        values=[int(v) for v in call(data,argument=fail).split()]
        if values[0]!=reason or values[-1] or values[3]>image._region(layout)['size_bytes']:
            raise RuntimeError(f'admission expected {reason}, got {values}')
        if reason and values[1:3]!=[0,0]: raise RuntimeError('rejection leaked transfer')
        if values[4]>len(data)+fmt.MANIFEST_SIZE_BYTES+2*fmt.UINT32_SIZE_BYTES: raise RuntimeError('reader work exceeded bound')
        return values
    admit(raw)
    # Installed allocation tail may be unused and is never interpreted.
    admit(raw+b'ignored installed tail')
    manifest=fmt.MANIFEST_OFFSET_BYTES
    digest_offset=fmt.DIGEST_OFFSET_BYTES
    commit_offset=fmt.COMMIT_OFFSET_BYTES
    field=lambda name: manifest+fmt.FIELD_OFFSETS[name]
    def rehash(data):
        data[digest_offset:digest_offset+fmt.SHA256_SIZE_BYTES]=hashlib.sha256(
            data[:digest_offset]+data[digest_offset+fmt.SHA256_SIZE_BYTES:commit_offset]
            +data[commit_offset+fmt.UINT32_SIZE_BYTES:]).digest()
        return data
    def mutate(offset,value,reason,rehash_semantics=True):
        data=bytearray(raw);data[offset:offset+len(value)]=value
        if rehash_semantics: rehash(data)
        admit(data,reason)
    for offset,reason in ((0,10),(fmt.UINT32_SIZE_BYTES,11),(field('magic'),3),
                          (field('schema_version'),3),(field('manifest_size_bytes'),3),
                          (field('target'),4),(field('layout_identity'),5),
                          (field('boot_abi_version'),3),(field('load_address'),3),
                          (field('image_size_bytes'),8),(field('content_size_bytes'),8),
                          (field('executable_offset_bytes'),9),(field('executable_size_bytes'),9),
                          (field('source_identity'),6),(field('build_identity'),6),
                          (manifest+fmt.HEADER.size,7),(commit_offset,2)):
        value=b'\0'* (fmt.SHA256_SIZE_BYTES if reason==6 else fmt.UINT32_SIZE_BYTES)
        mutate(offset,value,reason)
    for name in ('image_size_bytes','content_size_bytes','executable_offset_bytes','executable_size_bytes'):
        mutate(field(name),struct.pack('<I',fmt.ERASED_WORD),8 if name in ('image_size_bytes','content_size_bytes') else 9)
    # Stack boundaries permit descending stack tops at exclusive ends, never bank bases.
    for stack,valid in ((0x20000000,False),(0x20000008,True),(0x2001c000,True),(0x2001c008,True),(0x2001fff0,True),(0x2001fff8,False),(0x20020000,False),(0x10000000,False),(0x10000008,True),(0x10010000,True),(0x10010008,False),(0x20000009,False)):
        mutate(0,struct.pack('<I',stack),0 if valid else 10)
    start,length=struct.unpack_from('<II',raw,field('executable_offset_bytes'))
    load_address=image._region(layout)['start_address']
    for reset,valid in ((load_address+start+1,True),(load_address+start,False),
                        (load_address+start+length-1,length%2==0),
                        (load_address+start+length+1,False)):
        mutate(fmt.UINT32_SIZE_BYTES,struct.pack('<I',reset),0 if valid else 11)
    for offset in (start,start+length//2,start+length-1):
        data=bytearray(raw);data[offset]^=1;admit(data,13)
    for offset,reason in ((digest_offset-1,13),
                          (digest_offset+fmt.SHA256_SIZE_BYTES,7),
                          (commit_offset-1,7),
                          (commit_offset+fmt.UINT32_SIZE_BYTES,13)):
        data=bytearray(raw);data[offset]^=1;admit(data,reason)
    for offset in range(digest_offset,digest_offset+fmt.SHA256_SIZE_BYTES):
        data=bytearray(raw);data[offset]^=1;admit(data,13)
    for offset in range(commit_offset,commit_offset+fmt.UINT32_SIZE_BYTES):
        data=bytearray(raw);data[offset]^=1;admit(data,2)
    for name in ('source_identity','build_identity'): mutate(field(name),bytes([fmt.ERASED_BYTE])*fmt.SHA256_SIZE_BYTES,6)
    mutate(field('target')+fmt.TARGET_SIZE_BYTES-1,b'X',4)
    for padding in range(1,fmt.IMAGE_ALIGNMENT_BYTES):
        data=bytearray(raw+bytes([fmt.ERASED_BYTE])*fmt.IMAGE_ALIGNMENT_BYTES)
        struct.pack_into('<II',data,field('image_size_bytes'),len(data),len(data)-padding)
        admit(rehash(data))
        data[-1]=0;admit(rehash(data),12)
    for count in (0,len(fmt.MAGIC)-1,manifest-1,fmt.EXECUTABLE_MIN_OFFSET_BYTES-1,len(raw)-1): admit(raw[:count],1)
    for offset in (0,manifest,len(raw)-1): admit(raw,1,offset)
    maximum=bytearray(raw)
    maximum.extend(bytes([fmt.ERASED_BYTE])*(image._region(layout)['size_bytes']-len(maximum)))
    struct.pack_into('<II',maximum,field('image_size_bytes'),len(maximum),len(maximum))
    admit(rehash(maximum))
    print(f'PASS installed-image admission/SHA-256: {checks} distinct production-source behaviors; R5 NOT RUN')

if __name__=='__main__': run()
