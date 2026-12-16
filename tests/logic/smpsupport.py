# SPDX-License-Identifier: MPL-2.0
"""What the LE security manager's tests (test_smp.py) share: the device's side of LE legacy pairing, computed here
and not by the code under test. AES-128 is written from FIPS-197; e, c1 and s1 from Core Specification 7.0 Volume 3
Part H 2.2; the PDUs from Part H 3. Values go in and out in wire order, least significant octet first, as the PDUs
carry them; msb() turns the specification's notation into that."""
from __future__ import annotations

import struct

from support import (DEVICE, LE_HANDLE, LE_PUBLIC, LE_RANDOM, SECURITY_CID, Controller, LeController, address,
                     command, event, le_out, le_rx, packet)

# HCI (Volume 4 Part E, 7.8.23, 7.8.24, 7.7.39).
LE_RAND = 0x2018
LE_ENABLE_ENCRYPTION = 0x2019
EVENT_ENCRYPTION_KEY_REFRESH_COMPLETE = 0x30

# SMP command codes (Part H 3.3).
PAIRING_REQUEST, PAIRING_RESPONSE, PAIRING_CONFIRM, PAIRING_RANDOM, PAIRING_FAILED = 0x01, 0x02, 0x03, 0x04, 0x05
ENCRYPTION_INFORMATION, CENTRAL_IDENTIFICATION, IDENTITY_INFORMATION, IDENTITY_ADDRESS = 0x06, 0x07, 0x08, 0x09
SECURITY_REQUEST, PUBLIC_KEY, DHKEY_CHECK, KEYPRESS = 0x0B, 0x0C, 0x0D, 0x0E

# Pairing Failed reasons (Part H 3.5.5).
PASSKEY_ENTRY_FAILED, OOB_NOT_AVAILABLE, AUTHENTICATION_REQUIREMENTS, CONFIRM_VALUE_FAILED = 0x01, 0x02, 0x03, 0x04
PAIRING_NOT_SUPPORTED, ENCRYPTION_KEY_SIZE, COMMAND_NOT_SUPPORTED, UNSPECIFIED_REASON = 0x05, 0x06, 0x07, 0x08
REPEATED_ATTEMPTS, INVALID_PARAMETERS, KEY_REJECTED = 0x09, 0x0A, 0x0F

# IO capabilities (Table 3.4), AuthReq bits (Figure 3.3), key distribution bits (Figure 3.11).
DISPLAY_ONLY, DISPLAY_YES_NO, KEYBOARD_ONLY, NO_INPUT_NO_OUTPUT, KEYBOARD_DISPLAY = range(5)
BONDING, MITM, SECURE_CONNECTIONS, KEYPRESS_FLAG = 0x01, 0x04, 0x08, 0x10
ENC_KEY, ID_KEY, LINK_KEY = 0x01, 0x02, 0x08

# HCI statuses the outcome of a pairing is told in (Volume 1 Part F).
AUTHENTICATION_FAILURE, PIN_OR_KEY_MISSING, REJECTED_SECURITY = 0x05, 0x06, 0x0E
REPEATED, PAIRING_NOT_ALLOWED, UNSPECIFIED_ERROR, RESPONSE_TIMEOUT = 0x17, 0x18, 0x1F, 0x22

# The bond flags (enum CoreBondFlag).
FLAG_IDENTITY, FLAG_AUTHENTICATED, FLAG_RECONNECT, FLAG_REFUSED = 1, 2, 4, 8

# The controller's random numbers, as LE Rand gives them: two make the core's random value, the third its passkey.
RANDOMS = (bytes.fromhex("0102030405060708"), bytes.fromhex("1112131415161718"), bytes.fromhex("40e20100a5a5a5a5"))
PASSKEY = int.from_bytes(RANDOMS[2][:4], "little") % 1000000      # 123456 from 0x0001e240
DEVICE_RANDOM = bytes(range(0x80, 0x90))                            # the device's random value
LTK = bytes(range(0xA0, 0xB0))
EDIV = 0x5A3C
RAND = bytes.fromhex("f0e1d2c3b4a59687")
IRK = bytes(range(0x30, 0x40))


def msb(text: str) -> bytes:
    """A value written most significant octet first, as the specification writes it, in wire order."""
    return bytes.fromhex(text.replace(" ", ""))[::-1]


# AES-128 (FIPS-197). The S-box is computed as section 5.1.1 defines it: the multiplicative inverse in GF(2^8)
# followed by the affine transformation.

def _multiply(left: int, right: int) -> int:
    """Multiplication in GF(2^8) modulo x^8 + x^4 + x^3 + x + 1 (FIPS-197 4.2)."""
    product = 0
    while right:
        if right & 1:
            product ^= left
        left = ((left << 1) ^ 0x11B) if left & 0x80 else left << 1
        right >>= 1
    return product


def _inverse(value: int) -> int:
    """The multiplicative inverse in GF(2^8), 0 for 0: value^254."""
    result, power, exponent = 1, value, 254
    while exponent:
        if exponent & 1:
            result = _multiply(result, power)
        power = _multiply(power, power)
        exponent >>= 1
    return result if value else 0


def _rotate(byte: int, count: int) -> int:
    return ((byte << count) | (byte >> (8 - count))) & 0xFF


def _sbox_entry(value: int) -> int:
    inverse = _inverse(value)
    return inverse ^ _rotate(inverse, 1) ^ _rotate(inverse, 2) ^ _rotate(inverse, 3) ^ _rotate(inverse, 4) ^ 0x63


SBOX = [_sbox_entry(value) for value in range(256)]


def _expand(key: bytes) -> list[list[int]]:
    """The key schedule (FIPS-197 5.2): 44 words of four octets."""
    words = [list(key[index:index + 4]) for index in range(0, 16, 4)]
    constant = 1
    for index in range(4, 44):
        word = list(words[index - 1])
        if index % 4 == 0:
            word = [SBOX[octet] for octet in word[1:] + word[:1]]
            word[0] ^= constant
            constant = _multiply(constant, 2)
        words.append([a ^ b for a, b in zip(words[index - 4], word)])
    return words


def aes(key: bytes, block: bytes) -> bytes:
    """AES-128 encryption of one block, in FIPS-197's octet order (in[0] first)."""
    words = _expand(key)
    state = [a ^ b for a, b in zip(block, bytes(octet for word in words[:4] for octet in word))]
    for round_ in range(1, 11):
        state = [SBOX[octet] for octet in state]
        state = [state[(column * 4 + row + row * 4) % 16] for column in range(4) for row in range(4)]  # ShiftRows
        if round_ < 10:
            mixed = []
            for column in range(4):
                a = state[column * 4:column * 4 + 4]
                mixed += [_multiply(a[0], 2) ^ _multiply(a[1], 3) ^ a[2] ^ a[3],
                          a[0] ^ _multiply(a[1], 2) ^ _multiply(a[2], 3) ^ a[3],
                          a[0] ^ a[1] ^ _multiply(a[2], 2) ^ _multiply(a[3], 3),
                          _multiply(a[0], 3) ^ a[1] ^ a[2] ^ _multiply(a[3], 2)]
            state = mixed
        round_key = bytes(octet for word in words[round_ * 4:round_ * 4 + 4] for octet in word)
        state = [a ^ b for a, b in zip(state, round_key)]
    return bytes(state)


def e(key: bytes, plain: bytes) -> bytes:
    """The security function e (2.2.1) on wire-order values: the most significant octet is FIPS-197's [0]."""
    return aes(key[::-1], plain[::-1])[::-1]


def xor(left: bytes, right: bytes) -> bytes:
    return bytes(a ^ b for a, b in zip(left, right))


def c1(k: bytes, r: bytes, preq: bytes, pres: bytes, iat: int, ia: bytes, rat: int, ra: bytes) -> bytes:
    """c1 (2.2.3). p1 = pres || preq || rat' || iat' and p2 = padding || ia || ra, most significant first: in wire
    order iat' is the first octet of p1 and ra the first six of p2. The PDUs are as sent, code first."""
    p1 = bytes([iat, rat]) + preq + pres
    p2 = ra + ia + bytes(4)
    return e(k, xor(e(k, xor(r, p1)), p2))


def s1(k: bytes, r1: bytes, r2: bytes) -> bytes:
    """s1 (2.2.4): r' = r1' || r2', the low halves; in wire order r2' comes first."""
    return e(k, r2[:8] + r1[:8])


def masked(key: bytes, size: int) -> bytes:
    """A key cut to @size octets: its most significant octets become zero (2.3.4)."""
    return key[:size] + bytes(16 - size)


def temporary(passkey: int | None) -> bytes:
    """TK: zero for Just Works, the passkey as a 128-bit number for Passkey Entry (2.3.5.2, 2.3.5.3)."""
    return bytes(16) if passkey is None else passkey.to_bytes(16, "little")


# PDUs (Part H 3.5, 3.6).

def pairing(code: int, io: int, oob: int, authentication: int, key_size: int, initiator_keys: int,
            responder_keys: int) -> bytes:
    """Pairing Request (code 1) or Pairing Response (code 2)."""
    return bytes([code, io, oob, authentication, key_size, initiator_keys, responder_keys])


def our_request(agent: bool) -> bytes:
    """The Pairing Request the core sends: KeyboardDisplay with MITM when somebody answers, else NoInputNoOutput;
    no OOB; bonding; 16 octets; it gives nothing and asks for EncKey and IdKey."""
    if agent:
        return pairing(PAIRING_REQUEST, KEYBOARD_DISPLAY, 0, BONDING | MITM, 16, 0, ENC_KEY | ID_KEY)
    return pairing(PAIRING_REQUEST, NO_INPUT_NO_OUTPUT, 0, BONDING, 16, 0, ENC_KEY | ID_KEY)


def value_pdu(code: int, value: bytes) -> bytes:
    """Pairing Confirm, Pairing Random, Encryption Information, Identity Information: the code and 16 octets."""
    return bytes([code]) + value


def failed(reason: int) -> bytes:
    return bytes([PAIRING_FAILED, reason])


def central_identification(ediv: int = EDIV, rand: bytes = RAND) -> bytes:
    return struct.pack("<BH", CENTRAL_IDENTIFICATION, ediv) + rand


def identity_address(device: str, kind: int = 0) -> bytes:
    """Identity Address Information: AddrType (0 public, 1 static random) and the address."""
    return bytes([IDENTITY_ADDRESS, kind]) + address(device)


def security_request(authentication: int = BONDING) -> bytes:
    return bytes([SECURITY_REQUEST, authentication])


def smp_rx(pdu: bytes, handle: int = LE_HANDLE) -> str:
    """An rx= step for one PDU from the device on the security manager channel."""
    return le_rx(SECURITY_CID, pdu, handle)


def smp_out(pdu: bytes, handle: int = LE_HANDLE) -> dict[str, str]:
    """What the core sends for one PDU on the security manager channel."""
    return le_out(SECURITY_CID, pdu, handle)


def enable_encryption(key: bytes, rand: bytes = bytes(8), ediv: int = 0, handle: int = LE_HANDLE) -> dict[str, str]:
    """The LE Enable Encryption command the core sends: Connection_Handle, Random_Number, Encrypted_Diversifier,
    Long_Term_Key."""
    return packet(command(LE_ENABLE_ENCRYPTION, struct.pack("<H", handle) + rand + struct.pack("<H", ediv) + key))


def key_refresh(handle: int = LE_HANDLE, code: int = 0) -> str:
    """An rx= step for Encryption Key Refresh Complete: Status, Connection_Handle."""
    return event(EVENT_ENCRYPTION_KEY_REFRESH_COMPLETE, struct.pack("<BH", code, handle))


def completed(handle: int, count: int) -> str:
    """An rx= step for Number Of Completed Packets naming one handle: the LE buffers come free."""
    return event(0x13, struct.pack("<BHH", 1, handle, count))


class SmpController(LeController):
    """An LE controller that answers LE Rand with @randoms in turn (the last repeats) and LE Enable Encryption with
    a Command Status of @encryption_status. It has LE buffers enough for a pairing and the attribute client's first
    request, so that no test waits for Number Of Completed Packets."""

    def __init__(self, randoms: tuple[bytes, ...] = RANDOMS, encryption_status: int = 0):
        super().__init__()
        self.le_packets = 8
        self.randoms = randoms
        self.encryption_status = encryption_status

    def running(self) -> list[str]:
        return [*super().running(), *(f"reply={LE_RAND:04x}:00{random.hex()}" for random in self.randoms),
                f"status={LE_ENABLE_ENCRYPTION:04x}:{self.encryption_status:02x}"]


class Peripheral:
    """The device's side of an LE legacy pairing with the core, computed with this module's own c1 and s1: its
    Pairing Response, the confirm values both sides must send, and the short term key."""

    def __init__(self, io: int = NO_INPUT_NO_OUTPUT, authentication: int = BONDING, key_size: int = 16,
                 responder_keys: int = ENC_KEY | ID_KEY, initiator_keys: int = 0, agent: bool = False,
                 device: str = DEVICE, kind: int = LE_PUBLIC, random: bytes = DEVICE_RANDOM,
                 oob: int = 0):
        self.request = our_request(agent)
        self.response = pairing(PAIRING_RESPONSE, io, oob, authentication, key_size, initiator_keys, responder_keys)
        self.key_size = key_size
        self.device = device
        self.kind = kind
        self.random = random
        self.passkey: int | None = None             # set for Passkey Entry

    @property
    def local_random(self) -> bytes:
        """The core's random value: its first two LE Rand answers."""
        return RANDOMS[0] + RANDOMS[1]

    def confirm(self, random: bytes) -> bytes:
        """c1 of a random value: the initiator is the controller (public), the responder the device."""
        return c1(temporary(self.passkey), random, self.request, self.response, 0,
                  address(Controller().address), 1 if self.kind == LE_RANDOM else 0, address(self.device))

    @property
    def central_confirm(self) -> bytes:
        return self.confirm(self.local_random)

    @property
    def device_confirm(self) -> bytes:
        return self.confirm(self.random)

    @property
    def short_term_key(self) -> bytes:
        return masked(s1(temporary(self.passkey), self.random, self.local_random), self.key_size)
