# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Bounded STM32 ROM DFU protocol (ST AN3156), independent of Windows handles."""

import struct
import time

from slate_tools.device import usb_descriptors as usb

REQUEST_OUT = 0x21
REQUEST_IN = 0xA1
DNLOAD = 1
UPLOAD = 2
GETSTATUS = 3
CLRSTATUS = 4
ABORT = 6
SET_ADDRESS = 0x21
ERASE_PAGE = 0x41
DATA_BLOCK = 2
STATE_IDLE = 2
STATE_DOWNLOAD_SYNC = 3
STATE_DOWNLOAD_BUSY = 4
STATE_DOWNLOAD_IDLE = 5
STATE_MANIFEST = 7
STATE_UPLOAD_IDLE = 9
STATE_ERROR = 10
MAX_TRANSFER_BYTES = 2048
OPERATION_TIMEOUT_SECONDS = 30
MAX_POLL_SECONDS = 5
MAX_STATUS_POLLS = 256
STATUS_SIZE_BYTES = 6
POLL_TIMEOUT_START = 1
POLL_TIMEOUT_END = 4
STATUS_STATE_OFFSET = 4
ADDRESS_COMMAND_SIZE_BYTES = 1 + struct.calcsize("<I")
MILLISECONDS_PER_SECOND = 1000
MIN_POLL_SECONDS = 1 / MILLISECONDS_PER_SECOND
DFU_CLASS = 0xFE
DFU_SUBCLASS = 1
DFU_MODE_PROTOCOL = 2
DFU_READ_WRITE_ATTRIBUTES = 3
DFU_DFUSE_VERSION = 0x011A


class RomDfu:
    def __init__(self, device, trace=None, clock=time.monotonic, sleep=time.sleep):
        self.device, self.trace = device, trace if trace is not None else []
        self.clock, self.sleep = clock, sleep
        self.transfer_bytes = MAX_TRANSFER_BYTES
        # Optional observer called with (completed_bytes, total_bytes) after each transfer.
        self.progress = None

    def request(self, request, *, incoming=False, value=0, data=b"", length=0):
        result = self.device.control(REQUEST_IN if incoming else REQUEST_OUT, request,
                                     value=value, data=data, length=length)
        self.trace.append(dict(request=request, incoming=incoming, value=value,
                               sent_hex=data.hex() if len(data) <= ADDRESS_COMMAND_SIZE_BYTES else None,
                               sent_bytes=len(data), received_bytes=len(result)))
        return result

    def status(self):
        result = self.request(GETSTATUS, incoming=True, length=STATUS_SIZE_BYTES)
        if len(result) != STATUS_SIZE_BYTES:
            raise RuntimeError("short DFU status")
        status, poll, state = (result[0], int.from_bytes(result[POLL_TIMEOUT_START:POLL_TIMEOUT_END], "little"),
                               result[STATUS_STATE_OFFSET])
        self.trace.append(dict(status=status, state=state, poll_timeout_ms=poll))
        return status, poll, state

    def idle(self):
        status, _, state = self.status()
        if state == STATE_ERROR:
            self.request(CLRSTATUS)
            status, _, state = self.status()
        if status:
            raise RuntimeError(f"DFU error {status} in state {state}; reconnect hardware ROM")
        if state in (STATE_UPLOAD_IDLE, STATE_DOWNLOAD_IDLE):
            self.request(ABORT)
            status, _, state = self.status()
        if status or state != STATE_IDLE:
            raise RuntimeError(f"DFU is not idle (status {status}, state {state}); reconnect hardware ROM")

    def complete(self):
        deadline = self.clock() + OPERATION_TIMEOUT_SECONDS
        for _ in range(MAX_STATUS_POLLS):
            status, poll, state = self.status()
            if status:
                raise RuntimeError(f"DFU operation failed: status {status}, state {state}")
            if state == STATE_DOWNLOAD_IDLE:
                return
            if state not in (STATE_DOWNLOAD_SYNC, STATE_DOWNLOAD_BUSY):
                raise RuntimeError(f"unexpected DFU completion state {state}")
            delay = max(poll / MILLISECONDS_PER_SECOND, MIN_POLL_SECONDS)
            if delay > MAX_POLL_SECONDS or self.clock() + delay >= deadline:
                raise TimeoutError("DFU operation exceeded polling deadline")
            self.sleep(delay)
        raise TimeoutError("DFU operation exceeded status poll count")

    def address(self, address):
        self.idle()
        self.request(DNLOAD, data=bytes([SET_ADDRESS]) + struct.pack("<I", address))
        self.complete()

    def read(self, address, size):
        if size <= 0:
            raise ValueError("empty DFU read")
        self.address(address)
        self.idle()
        result = bytearray()
        for offset in range(0, size, self.transfer_bytes):
            count = min(self.transfer_bytes, size - offset)
            data = self.request(UPLOAD, incoming=True, value=DATA_BLOCK + offset // self.transfer_bytes, length=count)
            if len(data) != count:
                raise RuntimeError(f"short DFU read at {address + offset:#x}: {len(data)}/{count}")
            result.extend(data)
            if self.progress is not None:
                self.progress(len(result), size)
        self.idle()
        return bytes(result)

    def erase_sector(self, address):
        self.idle()
        # Address-bearing erase only. The one-byte mass-erase form is never emitted.
        self.request(DNLOAD, data=bytes([ERASE_PAGE]) + struct.pack("<I", address))
        self.complete()

    def write(self, address, data):
        if not data:
            raise ValueError("empty DFU write")
        self.address(address)
        for offset in range(0, len(data), self.transfer_bytes):
            block = data[offset:offset + self.transfer_bytes]
            self.request(DNLOAD, value=DATA_BLOCK + offset // self.transfer_bytes, data=block)
            self.complete()
            if self.progress is not None:
                self.progress(offset + len(block), len(data))
        self.idle()

    def leave(self, address):
        """Set the explicit vector base and request the ROM-to-image handoff."""
        self.address(address)
        self.request(DNLOAD, value=DATA_BLOCK)
        status, _, state = self.status()
        if status or state != STATE_MANIFEST:
            raise RuntimeError(f"DFU leave failed: status {status}, state {state}")
        return state

    def describe(self):
        identity = usb.device_identity(self.device)
        alternates, functional = [], []
        for kind, row in usb.configuration_rows(self.device):
            if kind == usb.INTERFACE_TYPE:
                if len(row) != usb.INTERFACE.size:
                    raise RuntimeError("invalid USB interface descriptor")
                _, _, number, alternate, _, device_class, subclass, protocol, name_index = usb.INTERFACE.unpack(row)
                if number != 0 or (device_class, subclass, protocol) != (DFU_CLASS, DFU_SUBCLASS, DFU_MODE_PROTOCOL):
                    raise RuntimeError("unexpected ROM DFU interface")
                alternates.append(dict(number=alternate, name=self.device.string(name_index)))
            if kind == usb.DFU_FUNCTIONAL_TYPE:
                if len(row) != usb.DFU_FUNCTIONAL.size:
                    raise RuntimeError("invalid DFU functional descriptor")
                functional.append(row)
        if len(functional) != 1 or not alternates:
            raise RuntimeError("missing or ambiguous DFU descriptors")
        _, _, attributes, _, transfer, version = usb.DFU_FUNCTIONAL.unpack(functional[0])
        if (attributes & DFU_READ_WRITE_ATTRIBUTES != DFU_READ_WRITE_ATTRIBUTES
                or not 0 < transfer <= MAX_TRANSFER_BYTES or version != DFU_DFUSE_VERSION):
            raise RuntimeError("unsupported ROM DFU transfer capabilities")
        self.transfer_bytes = transfer
        internal = [row for row in alternates if row["number"] == 0 and row["name"].startswith("@Internal Flash")]
        if len(internal) != 1:
            raise RuntimeError("internal Flash alternate not identified")
        self.device.alternate(0)
        self.idle()
        return dict(usb_bcd_device=identity["usb_bcd_device"],
                    serial=identity["serial"], transfer_bytes=transfer,
                    alternates=alternates)
