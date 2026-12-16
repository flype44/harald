# SPDX-License-Identifier: MPL-2.0
"""The security manager on an LE link (core/smp.c): LE legacy pairing with the core as the initiator (Just Works, a
passkey typed here, a passkey shown here), the keys the device gives and the bond made of them, encryption with a
stored key, what the device may send unasked, and every way a pairing fails. The tests play the device: what it sends
and what the core must send are computed by smpsupport.py from the specification, not by the code under test."""
import struct

import pytest

from smpsupport import (AUTHENTICATION_FAILURE, AUTHENTICATION_REQUIREMENTS, BONDING, CENTRAL_IDENTIFICATION,
                        COMMAND_NOT_SUPPORTED, CONFIRM_VALUE_FAILED, DHKEY_CHECK, DISPLAY_ONLY, DISPLAY_YES_NO, EDIV,
                        ENC_KEY, ENCRYPTION_INFORMATION, ENCRYPTION_KEY_SIZE, FLAG_AUTHENTICATED, FLAG_IDENTITY,
                        FLAG_RECONNECT, FLAG_REFUSED, ID_KEY, IDENTITY_INFORMATION, INVALID_PARAMETERS, IRK, KEY_REJECTED, KEYBOARD_DISPLAY,
                        KEYBOARD_ONLY, KEYPRESS, LE_RAND, LINK_KEY, LTK, MITM, NO_INPUT_NO_OUTPUT, OOB_NOT_AVAILABLE,
                        PAIRING_CONFIRM, PAIRING_NOT_ALLOWED, PAIRING_NOT_SUPPORTED, PAIRING_RANDOM, PAIRING_REQUEST,
                        PAIRING_RESPONSE, PASSKEY, PASSKEY_ENTRY_FAILED, PIN_OR_KEY_MISSING, PUBLIC_KEY, RAND, RANDOMS,
                        REJECTED_SECURITY, REPEATED, REPEATED_ATTEMPTS, RESPONSE_TIMEOUT, UNSPECIFIED_ERROR,
                        UNSPECIFIED_REASON, Peripheral, SmpController, aes, c1, central_identification, completed,
                        enable_encryption, failed, identity_address, key_refresh, masked, msb, our_request, pairing, s1,
                        security_request, smp_out, smp_rx, value_pdu)
from support import (ATTRIBUTE_CID, DEVICE, DISCONNECT, LE_HANDLE, LE_PUBLIC, LE_RANDOM, advertising, command,
                     disconnection_complete, encryption_change, le_connection_complete, le_rx, opcodes, packet)

pytestmark = pytest.mark.logic

OK, BUSY, UNKNOWN, ARGUMENT = "0", "2", "4", "5"    # enum CoreResult
QUESTION_TIMEOUT = 25000                            # CORE_QUESTION_TIMEOUT
SMP_TIMEOUT = 30000                                 # CORE_SMP_RESPONSE_TIME: the protocol's 30 s (Part H 3.4)
OTHER = "c0:ff:ee:00:00:01"                         # an identity address the device gives
PRIVATE = "4d:9c:aa:bb:cc:dd"                       # a resolvable private address: top bits 01
STATIC = "c3:00:11:22:33:44"                        # a static random address: top bits 11
OLD_KEY = bytes(range(0x10, 0x20))
DROPPED = packet(command(DISCONNECT, struct.pack("<HB", LE_HANDLE, AUTHENTICATION_FAILURE)))
EXCHANGE_MTU_RESPONSE = 0x03                        # the attribute protocol's answer to the MTU the core offers


def linked(*steps, agent=False, bonds=(), controller=None, device=DEVICE, kind=LE_PUBLIC):
    """A running LE controller with link 0 up to @device (handle LE_HANDLE), somebody there to answer questions when
    @agent, the lebond= steps @bonds given before the connection, then @steps. The device answers the attribute
    client's MTU exchange (Volume 3 Part F 3.4.2), so that nothing but the security manager waits on the link."""
    return [*(controller or SmpController()).running(), f"agent={int(agent)}", *bonds, f"connect={device},{kind}",
            "auto", advertising(device, kind=kind), "auto", le_connection_complete(device, LE_HANDLE, kind), "auto",
            le_rx(ATTRIBUTE_CID, struct.pack("<BH", EXCHANGE_MTU_RESPONSE, 23)), *steps]


def after(core, *steps, **options):
    """What @steps printed after the set-up of linked()."""
    setup = linked(**options)
    return core(*setup, *steps)[len(setup):]


def connected(core, *steps, **options):
    """The step that brought link 0 up (LE Connection Complete), and what @steps printed after linked()."""
    setup = linked(**options)
    found = core(*setup, *steps)
    return found[len(setup) - 3], found[len(setup):]


def commands(step):
    """The HCI commands a step sent."""
    return [entry for entry in step.sent if entry["hex"].startswith("01")]


def lebond(device=DEVICE, kind=LE_PUBLIC, key=OLD_KEY, ediv=EDIV, rand=RAND, size=16, flags=0):
    """The lebond= step for a device's stored keys."""
    return f"lebond={device},{kind}:{key.hex()},{ediv},{rand.hex()},{size},{flags}"


def exchanged(device, *before_confirm):
    """From core_pair() through the device's Pairing Random, the link encrypted: pair, the LE Rand answers, the
    Pairing Response, @before_confirm (an answer), the device's confirm and random values, LE Enable Encryption
    answered, Encryption Change."""
    return ["pair=0", "auto", smp_rx(device.response), *before_confirm,
            smp_rx(value_pdu(PAIRING_CONFIRM, device.device_confirm)), smp_rx(value_pdu(PAIRING_RANDOM, device.random)),
            "auto", encryption_change(LE_HANDLE)]


def keys(identity=DEVICE, identity_kind=0, irk=IRK, ltk=LTK):
    """The device's key distribution: Encryption Information and Central Identification, then, unless @identity is
    None, Identity Information and Identity Address Information."""
    found = [smp_rx(value_pdu(ENCRYPTION_INFORMATION, ltk)), smp_rx(central_identification())]
    if identity is not None:
        found += [smp_rx(value_pdu(IDENTITY_INFORMATION, irk)), smp_rx(identity_address(identity, identity_kind))]
    return found


def bond(device=DEVICE, kind=LE_PUBLIC, flags=FLAG_IDENTITY, key=LTK, size=16, irk=IRK, slot=0):
    """What the bonds step prints for an LE bond a pairing made."""
    return {"address": device, "key": masked(key, size).hex(), "type": "0", "pin_length": "0", "kind": str(kind),
            "flags": str(flags), "key_size": str(size), "diversifier": str(EDIV), "random": RAND.hex(),
            "identity": (irk if flags & FLAG_IDENTITY else bytes(16)).hex(), "slot": str(slot)}


def sent(steps):
    """Every packet sent over @steps, in order."""
    return [entry for step in steps for entry in step.sent]


def events(steps):
    return [entry for step in steps for entry in step.events]


# The test's own arithmetic

@pytest.mark.covers("security functions")
def test_the_tests_own_aes_c1_and_s1_give_the_standards_example_values():
    # FIPS-197 Appendix B and C.1; Volume 3 Part H 2.2.3 and 2.2.4.
    assert aes(bytes.fromhex("2b7e151628aed2a6abf7158809cf4f3c"),
               bytes.fromhex("3243f6a8885a308d313198a2e0370734")).hex() == "3925841d02dc09fbdc118597196a0b32"
    assert aes(bytes.fromhex("000102030405060708090a0b0c0d0e0f"),
               bytes.fromhex("00112233445566778899aabbccddeeff")).hex() == "69c4e0d86a7b0430d8cdb78070b4c55a"
    assert c1(bytes(16), msb("5783D52156AD6F0E6388274EC6702EE0"), msb("07071000000101"), msb("05000800000302"), 1,
              msb("A1A2A3A4A5A6"), 0, msb("B1B2B3B4B5B6")) == msb("1E1E3FEF878988EAD2A74DC5BEF13B86")
    assert s1(bytes(16), msb("000F0E0D0C0B0A091122334455667788"),
              msb("010203040506070899AABBCCDDEEFF00")) == msb("9a1fe1f0e8b0f49b5b4216ae796da062")


# Pairing that succeeds

@pytest.mark.covers("core_pair", "core_link", "core_bond", "CORE_EVENT_PAIRED", "CORE_EVENT_BOND_CHANGED",
                    "CORE_EVENT_LINK_CHANGED", "HCI_EVENT_ENCRYPTION_CHANGE")
def test_just_works_started_here_encrypts_with_the_short_term_key_and_bonds_with_the_keys_given(core):
    device = Peripheral()
    steps = after(core, *exchanged(device)[:-1], "link=0", encryption_change(LE_HANDLE), "link=0", *keys(), "bonds",
                  "link=0")
    pair, gathered, response, confirm, random, started, waiting, encrypted, link, ltk, ident, irk, address, bonds, \
        done = steps
    assert pair["result"] == OK
    assert opcodes([pair, gathered]) == [LE_RAND] * 3      # the random values come first
    assert gathered.sent[-1] == smp_out(our_request(agent=False))
    assert response.sent == [smp_out(value_pdu(PAIRING_CONFIRM, device.central_confirm))] and response.events == []
    assert confirm.sent == [smp_out(value_pdu(PAIRING_RANDOM, device.local_random))]
    assert random.sent == [enable_encryption(device.short_term_key)]
    assert waiting["link.encrypted"] == "no"
    assert encrypted.events == ["link_changed=0,0x00"]
    assert link["link.encrypted"] == "yes" and link["link.authenticated"] == "no"
    assert sent([ltk, ident, irk]) == [] and events([ltk, ident, irk]) == []
    assert address.events == ["bond_changed=0,0x00", "link_changed=0,0x00", "paired=0,0x00"]
    assert bonds["bonds"] == "1" and bonds.group("bond.0") == bond()
    assert done["link.address"] == DEVICE and done["link.kind"] == str(LE_PUBLIC)


@pytest.mark.covers("core_pair", "core_answer", "core_question", "CORE_EVENT_PAIRING_QUESTION", "CORE_EVENT_PAIRED",
                    "CORE_EVENT_BOND_CHANGED")
def test_a_passkey_the_device_shows_is_asked_for_and_makes_an_authenticated_bond(core):
    device = Peripheral(io=DISPLAY_ONLY, authentication=BONDING | MITM, agent=True)
    device.passkey = 987654
    steps = after(core, "pair=0", "auto", smp_rx(device.response), "question=0", f"answer=0,1,{device.passkey}",
                  "question=0", smp_rx(value_pdu(PAIRING_CONFIRM, device.device_confirm)),
                  smp_rx(value_pdu(PAIRING_RANDOM, device.random)), "auto", encryption_change(LE_HANDLE), *keys(),
                  "bonds", "link=0", agent=True)
    gathered, response, asked, answer, answered = steps[1:6]
    assert gathered.sent[-1] == smp_out(our_request(agent=True))
    assert response.events == ["question=0,0x03"] and response.sent == []
    assert asked["question.kind"] == "passkey"
    assert answer["result"] == OK and answer.events == []
    assert answer.sent == [smp_out(value_pdu(PAIRING_CONFIRM, device.central_confirm))]
    assert answered["question.kind"] == "none"
    assert steps[7].sent == [enable_encryption(device.short_term_key)]
    assert steps[-3].events == ["bond_changed=0,0x00", "link_changed=0,0x00", "paired=0,0x00"]
    assert steps[-2].group("bond.0") == bond(flags=FLAG_IDENTITY | FLAG_AUTHENTICATED)
    assert steps[-1]["link.authenticated"] == "yes"


@pytest.mark.covers("core_pair", "core_question", "CORE_EVENT_PAIRING_QUESTION", "CORE_EVENT_PAIRED")
def test_a_passkey_to_type_on_the_device_is_shown_until_the_pairing_ends(core):
    device = Peripheral(io=KEYBOARD_ONLY, agent=True)
    device.passkey = PASSKEY
    steps = after(core, *exchanged(device), "question=0", *keys(), "question=0", agent=True)
    response, shown, done, gone = steps[2], steps[7], steps[-2], steps[-1]
    assert PASSKEY == 123456
    assert response.events == ["question=0,0x05"]
    assert response.sent == [smp_out(value_pdu(PAIRING_CONFIRM, device.central_confirm))]
    assert shown["question.kind"] == "show" and shown["question.number"] == str(PASSKEY)
    assert done.events == ["bond_changed=0,0x00", "link_changed=0,0x00", "question=0,0x00", "paired=0,0x00"]
    assert gone["question.kind"] == "none"


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRING_QUESTION")
@pytest.mark.parametrize("agent,io,authentication,method", [
    (True, DISPLAY_ONLY, BONDING | MITM, "typed"),
    (True, DISPLAY_ONLY, BONDING, "typed"),             # our own wish for protection is enough
    (True, DISPLAY_YES_NO, BONDING, "shown"),
    (True, KEYBOARD_ONLY, BONDING | MITM, "shown"),
    (True, KEYBOARD_DISPLAY, BONDING | MITM, "shown"),
    (True, NO_INPUT_NO_OUTPUT, BONDING | MITM, "just works"),
    (False, DISPLAY_ONLY, BONDING | MITM, "just works"),
    (False, KEYBOARD_DISPLAY, BONDING | MITM, "just works"),
    (False, KEYBOARD_ONLY, BONDING, "just works"),
])
def test_the_method_follows_the_io_capability_table_for_legacy_pairing(core, agent, io, authentication, method):
    # Volume 3 Part H 2.3.5.1, Tables 2.6 and 2.8: we are KeyboardDisplay with an agent, NoInputNoOutput without.
    device = Peripheral(io=io, authentication=authentication, agent=agent)
    device.passkey = PASSKEY if method == "shown" else None
    steps = after(core, "pair=0", "auto", smp_rx(device.response), agent=agent)
    assert steps[1].sent[-1] == smp_out(our_request(agent))
    expected = {"typed": (["question=0,0x03"], []),
                "shown": (["question=0,0x05"], [smp_out(value_pdu(PAIRING_CONFIRM, device.central_confirm))]),
                "just works": ([], [smp_out(value_pdu(PAIRING_CONFIRM, device.central_confirm))])}[method]
    assert (steps[2].events, steps[2].sent) == expected


@pytest.mark.covers("core_pair", "core_bond", "CORE_EVENT_BOND_CHANGED")
@pytest.mark.parametrize("size", [7, 12, 16])
def test_the_short_term_key_and_the_stored_key_are_cut_to_the_size_agreed(core, size):
    device = Peripheral(key_size=size, responder_keys=ENC_KEY)
    steps = after(core, *exchanged(device), *keys(identity=None), "bonds")
    assert steps[4].sent == [enable_encryption(device.short_term_key)]
    assert device.short_term_key[size:] == bytes(16 - size)
    assert steps[-2].events == ["bond_changed=0,0x00", "link_changed=0,0x00", "paired=0,0x00"]
    assert steps[-1].group("bond.0") == bond(flags=0, size=size)


@pytest.mark.covers("core_pair", "core_link", "core_bond", "CORE_EVENT_LINK_CHANGED", "CORE_EVENT_BOND_CHANGED")
def test_a_device_behind_a_private_address_is_bonded_and_filed_under_the_identity_it_gives(core):
    device = Peripheral(device=PRIVATE, kind=LE_RANDOM)
    steps = after(core, "link=0", *exchanged(device), *keys(identity=OTHER), "bonds", "link=0", device=PRIVATE,
                  kind=LE_RANDOM)
    assert steps[0]["link.address"] == PRIVATE
    assert steps[3].sent == [smp_out(value_pdu(PAIRING_CONFIRM, device.central_confirm))]     # rat 1, ra the RPA
    assert steps[-3].events == ["bond_changed=0,0x00", "link_changed=0,0x00", "paired=0,0x00"]
    assert steps[-2]["bonds"] == "1" and steps[-2].group("bond.0") == bond(device=OTHER)
    assert steps[-1]["link.address"] == OTHER and steps[-1]["link.kind"] == str(LE_PUBLIC)


@pytest.mark.covers("core_pair", "core_bond")
def test_a_static_random_identity_is_kept_as_such_and_a_zero_identity_key_is_no_identity(core):
    static = after(core, *exchanged(Peripheral()), *keys(identity=STATIC, identity_kind=1), "bonds", "link=0")
    assert static[-2].group("bond.0") == bond(device=STATIC, kind=LE_RANDOM)
    assert static[-1]["link.address"] == STATIC and static[-1]["link.kind"] == str(LE_RANDOM)

    zero = after(core, *exchanged(Peripheral()), *keys(identity=OTHER, irk=bytes(16)), "bonds", "link=0")
    assert zero[-2].group("bond.0") == bond(flags=0)
    assert zero[-1]["link.address"] == DEVICE


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
@pytest.mark.parametrize("kind,identity", [(1, "4d:00:11:22:33:44"), (2, OTHER)], ids=["not-static", "type-2"])
def test_an_identity_address_that_is_neither_public_nor_static_is_refused(core, kind, identity):
    steps = after(core, *exchanged(Peripheral()), *keys(identity=identity, identity_kind=kind), "bonds")
    assert steps[-2].sent == [smp_out(failed(INVALID_PARAMETERS))]
    assert steps[-2].events == [f"paired=0,0x{UNSPECIFIED_ERROR:02x}"]
    assert steps[-1]["bonds"] == "0"


@pytest.mark.covers("HCI_EVENT_ENCRYPTION_KEY_REFRESH_COMPLETE", "CORE_EVENT_BOND_CHANGED", "CORE_EVENT_PAIRED",
                    "CORE_EVENT_PAIRING_QUESTION")
def test_a_device_that_wants_more_than_its_stored_key_is_paired_again_and_its_stale_bond_dropped(core):
    # Bonded without protection; the device asks for it (Security Request with MITM, Part H 2.4.6): the encrypted
    # link is paired again, its re-encryption ends in Encryption Key Refresh Complete, the device gives a new identity.
    device = Peripheral(io=KEYBOARD_ONLY, authentication=BONDING | MITM, agent=True)
    device.passkey = PASSKEY
    up, steps = connected(core, encryption_change(LE_HANDLE), smp_rx(security_request(BONDING | MITM)), "auto",
                          smp_rx(device.response), smp_rx(value_pdu(PAIRING_CONFIRM, device.device_confirm)),
                          smp_rx(value_pdu(PAIRING_RANDOM, device.random)), "auto", key_refresh(), "link=0",
                          *keys(identity=OTHER), "bonds", "link=0", agent=True, bonds=[lebond()])
    stored, request, gathered, response, _, random, _, refreshed, link = steps[:9]
    assert commands(up) == [enable_encryption(OLD_KEY, RAND, EDIV)]
    assert stored.events == ["link_changed=0,0x00"]
    assert opcodes([request, gathered]) == [LE_RAND] * 3
    assert gathered.sent[-1] == smp_out(our_request(agent=True))
    assert response.events == ["question=0,0x05"]          # a passkey shown needs no consent
    assert random.sent == [enable_encryption(device.short_term_key)]
    assert refreshed.events == ["link_changed=0,0x00"] and link["link.authenticated"] == "yes"
    assert steps[-3].events == ["bond_changed=0,0x00", "bond_changed=1,0x00", "link_changed=0,0x00",
                                "question=0,0x00", "paired=0,0x00"]
    assert steps[-2]["bonds"] == "1"
    assert steps[-2].group("bond.0") == bond(device=OTHER, flags=FLAG_IDENTITY | FLAG_AUTHENTICATED, slot=1)
    assert steps[-1]["link.address"] == OTHER


# Encryption with a stored key

@pytest.mark.covers("core_pair", "core_link", "HCI_EVENT_ENCRYPTION_CHANGE", "HCI_EVENT_ENCRYPTION_KEY_REFRESH_COMPLETE",
                    "CORE_EVENT_LINK_CHANGED", "CORE_EVENT_PAIRED")
def test_a_bonded_device_is_encrypted_with_its_stored_key_as_soon_as_it_is_up(core):
    up, steps = connected(core, "link=0", encryption_change(LE_HANDLE), "link=0", "pair=0", key_refresh(),
                          encryption_change(LE_HANDLE), "bonds", bonds=[lebond(flags=FLAG_AUTHENTICATED)])
    waiting, encrypted, link, pair, refresh, again, bonds = steps
    assert commands(up) == [enable_encryption(OLD_KEY, RAND, EDIV)] and up.events == ["link_up=0,0x00"]
    assert waiting["link.encrypted"] == "no"
    assert encrypted.events == ["link_changed=0,0x00"]
    assert link["link.encrypted"] == "yes" and link["link.authenticated"] == "yes"
    assert pair["result"] == OK and pair.events == ["paired=0,0x00"] and pair.sent == []     # bonded already
    assert refresh.events == [] and again.events == [] and sent([refresh, again]) == []
    assert bonds["bonds"] == "1" and bonds["bond.0.key"] == OLD_KEY.hex()


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
def test_core_pair_while_the_stored_key_is_tried_waits_for_its_outcome(core):
    steps = after(core, "pair=0", "pair=0", encryption_change(LE_HANDLE), bonds=[lebond()])
    first, second, encrypted = steps
    assert first["result"] == OK and first.events == [] and first.sent == []
    assert second["result"] == BUSY
    assert encrypted.events == ["link_changed=0,0x00", "paired=0,0x00"]


@pytest.mark.covers("core_pair", "core_bond", "core_bond_reconnect", "CORE_EVENT_PAIRED", "CORE_EVENT_LINK_DOWN")
def test_a_device_that_forgot_us_keeps_its_bond_but_is_dropped_and_no_longer_reconnected(core):
    # Part H 2.4.4.2, Table 2.9: notify, do not pair again by itself.
    steps = core(*linked(encryption_change(LE_HANDLE, code=PIN_OR_KEY_MISSING), "auto", "bonds",
                         disconnection_complete(LE_HANDLE, 0x16), "auto",
                         bonds=[lebond(), f"reconnect={DEVICE},{LE_PUBLIC},1", "auto"]))
    refused, _, bonds, down, after_ = steps[-5:]
    assert refused.events == ["bond_changed=0,0x00", f"paired=0,0x{PIN_OR_KEY_MISSING:02x}"]
    assert refused.sent == [DROPPED]
    assert bonds["bonds"] == "1" and bonds["bond.0.flags"] == str(FLAG_REFUSED)
    assert bonds["bond.0.key"] == OLD_KEY.hex()
    assert down.events == ["link_down=0,0x16"]
    assert sent([down, after_]) == []                       # it is not waited for again


@pytest.mark.covers("core_bond_reconnect", "core_bond", "CORE_EVENT_BOND_CHANGED")
def test_a_bond_marked_refused_is_not_reconnected_until_its_key_is_taken_again(core):
    marked = lebond(flags=FLAG_REFUSED)
    waiting = core(*SmpController().running(), marked, f"reconnect={DEVICE},{LE_PUBLIC},1", "auto",
                   advertising(DEVICE), "auto")
    assert sent(waiting[-4:]) == []                         # neither scanned for nor connected to

    up, steps = connected(core, encryption_change(LE_HANDLE), "bonds", bonds=[marked])
    assert commands(up) == [enable_encryption(OLD_KEY, RAND, EDIV)]         # asked for by hand, the key is tried
    assert steps[0].events == ["bond_changed=0,0x00", "link_changed=0,0x00"]
    assert steps[1]["bond.0.flags"] == "0"


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
def test_stored_key_encryption_the_controller_refuses_or_never_ends_is_reported(core):
    found = core(*linked(controller=SmpController(encryption_status=0x0C), bonds=[lebond()]))
    up, refused = found[-3], found[-2]                  # LE Connection Complete, then the Command Status
    assert up.events == ["link_up=0,0x00"] and commands(up) == [enable_encryption(OLD_KEY, RAND, EDIV)]
    assert refused.events == ["paired=0,0x0c"] and DROPPED not in refused.sent

    silent = after(core, f"tick={SMP_TIMEOUT}", "bonds", bonds=[lebond(flags=FLAG_RECONNECT)])
    assert silent[0].events == [f"paired=0,0x{RESPONSE_TIMEOUT:02x}"]
    assert silent[0].sent == [DROPPED]
    assert silent[1]["bonds"] == "1"


# Failures

STATUSES = [(PASSKEY_ENTRY_FAILED, AUTHENTICATION_FAILURE), (OOB_NOT_AVAILABLE, PAIRING_NOT_ALLOWED),
            (AUTHENTICATION_REQUIREMENTS, PAIRING_NOT_ALLOWED), (CONFIRM_VALUE_FAILED, AUTHENTICATION_FAILURE),
            (PAIRING_NOT_SUPPORTED, PAIRING_NOT_ALLOWED), (ENCRYPTION_KEY_SIZE, REJECTED_SECURITY),
            (COMMAND_NOT_SUPPORTED, UNSPECIFIED_ERROR), (UNSPECIFIED_REASON, UNSPECIFIED_ERROR),
            (REPEATED_ATTEMPTS, REPEATED), (INVALID_PARAMETERS, UNSPECIFIED_ERROR), (KEY_REJECTED, UNSPECIFIED_ERROR),
            (0x20, UNSPECIFIED_ERROR)]


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
@pytest.mark.parametrize("reason,status", STATUSES, ids=[f"{reason:02x}" for reason, _ in STATUSES])
def test_a_pairing_the_device_ends_is_reported_in_an_hci_status(core, reason, status):
    device = Peripheral()
    steps = after(core, "pair=0", "auto", smp_rx(failed(reason)), smp_rx(device.response), "pair=0", "auto",
                  smp_rx(device.response), smp_rx(value_pdu(PAIRING_CONFIRM, device.device_confirm)),
                  smp_rx(failed(reason)), "bonds")
    early, late, again, gathered, response, confirm, ended, bonds = steps[2:]
    assert early.events == [f"paired=0,0x{status:02x}"] and early.sent == []
    assert late.sent == [] and late.events == []           # a stray response
    assert again["result"] == OK
    assert gathered.sent[-1] == smp_out(our_request(agent=False))
    assert ended.events == [f"paired=0,0x{status:02x}"] and ended.sent == []
    assert bonds["bonds"] == "0"


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
def test_a_confirm_value_that_does_not_match_or_is_our_own_fails_the_pairing(core):
    device = Peripheral()
    wrong = after(core, "pair=0", "auto", smp_rx(device.response), smp_rx(value_pdu(PAIRING_CONFIRM, device.device_confirm)),
                  smp_rx(value_pdu(PAIRING_RANDOM, bytes(16))), "bonds")
    assert wrong[-2].sent == [smp_out(failed(CONFIRM_VALUE_FAILED))]
    assert wrong[-2].events == [f"paired=0,0x{AUTHENTICATION_FAILURE:02x}"]
    assert wrong[-1]["bonds"] == "0"

    reflected = after(core, "pair=0", "auto", smp_rx(device.response),
                      smp_rx(value_pdu(PAIRING_CONFIRM, device.central_confirm)))
    assert reflected[-1].sent == [smp_out(failed(CONFIRM_VALUE_FAILED))]     # our random value is not revealed
    assert reflected[-1].events == [f"paired=0,0x{AUTHENTICATION_FAILURE:02x}"]


@pytest.mark.covers("core_answer", "core_question", "CORE_EVENT_PAIRING_QUESTION", "CORE_EVENT_PAIRED")
def test_a_passkey_refused_out_of_range_or_not_typed_in_time_fails_with_passkey_entry_failed(core):
    device = Peripheral(io=DISPLAY_ONLY, agent=True)
    asked = ["pair=0", "auto", smp_rx(device.response)]
    refused = after(core, *asked, "answer=0,1,1000000", "question=0", "answer=0,0,0", "question=0", agent=True)
    out_of_range, still, refusal, gone = refused[-4:]
    assert out_of_range["result"] == ARGUMENT and out_of_range.sent == []
    assert still["question.kind"] == "passkey"
    assert refusal["result"] == OK and refusal.sent == [smp_out(failed(PASSKEY_ENTRY_FAILED))]
    assert refusal.events == [f"paired=0,0x{AUTHENTICATION_FAILURE:02x}"]
    assert gone["question.kind"] == "none"

    late = after(core, *asked, f"tick={QUESTION_TIMEOUT}", "answer=0,1,5", agent=True)
    assert late[-2].events == ["question=0,0x00", f"paired=0,0x{AUTHENTICATION_FAILURE:02x}"]
    assert late[-2].sent == [smp_out(failed(PASSKEY_ENTRY_FAILED))]
    assert late[-1]["result"] == BUSY


@pytest.mark.covers("core_pair", "core_link", "CORE_EVENT_PAIRED", "core_bond")
@pytest.mark.parametrize("keys_given,distribution",
                         [(0, []), (ID_KEY, [smp_rx(value_pdu(IDENTITY_INFORMATION, IRK)), smp_rx(identity_address(DEVICE))])])
def test_a_device_that_gives_no_long_term_key_is_paired_for_this_connection_and_has_no_bond(core, keys_given,
                                                                                            distribution):
    device = Peripheral(responder_keys=keys_given)
    steps = after(core, *exchanged(device), *distribution, "link=0", "bonds")
    assert events(steps) == ["link_changed=0,0x00", "paired=0,0x00"]         # encrypted, and no bond_changed
    assert steps[-3].events[-1] == "paired=0,0x00"                            # after the last thing the device gives
    assert not any(failed(reason) in [entry.get("data") for entry in sent(steps)] for reason in range(1, 16))
    assert steps[-2]["link.encrypted"] == "yes" and steps[-2]["link.authenticated"] == "no"
    assert steps[-1]["bonds"] == "0"


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
@pytest.mark.parametrize("size,reason,status", [(6, ENCRYPTION_KEY_SIZE, REJECTED_SECURITY),
                                                (0, ENCRYPTION_KEY_SIZE, REJECTED_SECURITY),
                                                (17, INVALID_PARAMETERS, UNSPECIFIED_ERROR)])
def test_a_key_size_below_the_minimum_or_out_of_range_is_refused(core, size, reason, status):
    steps = after(core, "pair=0", "auto", smp_rx(Peripheral(key_size=size).response))
    assert steps[-1].sent == [smp_out(failed(reason))]
    assert steps[-1].events == [f"paired=0,0x{status:02x}"]


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
@pytest.mark.parametrize("response", [
    pairing(PAIRING_RESPONSE, 5, 0, BONDING, 16, 0, ENC_KEY),
    pairing(PAIRING_RESPONSE, NO_INPUT_NO_OUTPUT, 2, BONDING, 16, 0, ENC_KEY),
    pairing(PAIRING_RESPONSE, NO_INPUT_NO_OUTPUT, 0, BONDING, 16, ENC_KEY, ENC_KEY),
    pairing(PAIRING_RESPONSE, NO_INPUT_NO_OUTPUT, 0, BONDING, 16, 0, ENC_KEY)[:-1],
    pairing(PAIRING_RESPONSE, NO_INPUT_NO_OUTPUT, 0, BONDING, 16, 0, ENC_KEY) + b"\0",
], ids=["io", "oob", "keys-not-asked", "short", "long"])
def test_a_pairing_response_with_values_out_of_range_or_the_wrong_length_is_refused(core, response):
    steps = after(core, "pair=0", "auto", smp_rx(response))
    assert steps[-1].sent == [smp_out(failed(INVALID_PARAMETERS))]
    assert steps[-1].events == [f"paired=0,0x{UNSPECIFIED_ERROR:02x}"]


@pytest.mark.covers("core_pair")
def test_key_distribution_bits_the_core_does_not_know_are_ignored(core):
    # LinkKey is ignored on reception by a device without LE Secure Connections (Part H 3.6.1).
    device = Peripheral(responder_keys=ENC_KEY | LINK_KEY, initiator_keys=LINK_KEY)
    steps = after(core, "pair=0", "auto", smp_rx(device.response))
    assert steps[-1].sent == [smp_out(value_pdu(PAIRING_CONFIRM, device.central_confirm))]


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
def test_commands_of_the_responder_or_of_secure_connections_are_not_supported(core):
    device = Peripheral()
    request = pairing(PAIRING_REQUEST, NO_INPUT_NO_OUTPUT, 0, BONDING, 16, 0, ENC_KEY)
    steps = after(core, smp_rx(request), smp_rx(bytes([PUBLIC_KEY]) + bytes(64)),
                  smp_rx(value_pdu(DHKEY_CHECK, bytes(16))), completed(LE_HANDLE, 3), "pair=0", "auto",
                  smp_rx(device.response), smp_rx(request))
    idle_request, public_key, dhkey = steps[:3]
    for step in (idle_request, public_key, dhkey):
        assert step.sent == [smp_out(failed(COMMAND_NOT_SUPPORTED))] and step.events == []
    assert steps[-1].events == [f"paired=0,0x{UNSPECIFIED_ERROR:02x}"]
    assert steps[-1].sent == [smp_out(failed(COMMAND_NOT_SUPPORTED))]


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
def test_a_pdu_out_of_order_ends_a_pairing_and_a_stray_one_is_ignored(core):
    device = Peripheral()
    steps = after(core, smp_rx(device.response), smp_rx(value_pdu(PAIRING_CONFIRM, bytes(16))),
                  smp_rx(value_pdu(PAIRING_RANDOM, bytes(16))), smp_rx(value_pdu(ENCRYPTION_INFORMATION, LTK)),
                  smp_rx(central_identification()), smp_rx(identity_address(OTHER)), smp_rx(failed(UNSPECIFIED_REASON)),
                  "pair=0", "auto", smp_rx(value_pdu(PAIRING_CONFIRM, device.device_confirm)))
    assert sent(steps[:7]) == [] and events(steps[:7]) == []
    assert steps[-1].sent == [smp_out(failed(UNSPECIFIED_REASON))]
    assert steps[-1].events == [f"paired=0,0x{UNSPECIFIED_ERROR:02x}"]


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
def test_a_key_out_of_order_during_key_distribution_ends_the_pairing(core):
    steps = after(core, *exchanged(Peripheral()), smp_rx(central_identification()), "bonds")
    assert steps[-2].sent == [smp_out(failed(UNSPECIFIED_REASON))]
    assert steps[-2].events == [f"paired=0,0x{UNSPECIFIED_ERROR:02x}"]
    assert steps[-1]["bonds"] == "0"


@pytest.mark.covers("core_pair")
def test_reserved_codes_empty_pdus_and_keypress_notifications_are_ignored(core):
    device = Peripheral()
    ignored = [smp_rx(bytes([code, 0])) for code in (0x00, 0x0A, 0x0F, 0xFF)] + [smp_rx(b""), smp_rx(bytes([KEYPRESS, 0]))]
    steps = after(core, *ignored, "pair=0", "auto", *ignored, smp_rx(device.response))
    assert sent(steps[:6]) == [] and events(steps[:6]) == []
    assert sent(steps[8:14]) == [] and events(steps[8:14]) == []
    assert steps[-1].sent == [smp_out(value_pdu(PAIRING_CONFIRM, device.central_confirm))]


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
def test_a_pdu_of_the_wrong_length_is_answered_with_invalid_parameters(core):
    steps = after(core, smp_rx(security_request() + b"\0"), smp_rx(bytes([KEYPRESS])), completed(LE_HANDLE, 2),
                  "pair=0", "auto", smp_rx(failed(UNSPECIFIED_REASON) + b"\0"), "pair=0", "auto",
                  smp_rx(value_pdu(PAIRING_CONFIRM, bytes(15))))
    long_request, short_keypress, _, _, _, broken_failed, _, _, short_confirm = steps
    assert long_request.sent == [smp_out(failed(INVALID_PARAMETERS))] and long_request.events == []
    assert short_keypress.sent == [smp_out(failed(INVALID_PARAMETERS))]
    assert broken_failed.sent == [] and broken_failed.events == [f"paired=0,0x{UNSPECIFIED_ERROR:02x}"]
    assert short_confirm.sent == [smp_out(failed(INVALID_PARAMETERS))]
    assert short_confirm.events == [f"paired=0,0x{UNSPECIFIED_ERROR:02x}"]


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED", "CORE_EVENT_LINK_DOWN")
def test_a_device_that_stops_answering_ends_the_pairing_and_the_link_and_nothing_more_is_sent(core):
    device = Peripheral()
    steps = after(core, "pair=0", "auto", f"tick={SMP_TIMEOUT - 1}", "tick=1", smp_rx(device.response),
                  smp_rx(security_request()), "pair=0")
    _, gathered, before, expired, late, request, again = steps
    assert gathered.sent[-1] == smp_out(our_request(agent=False))
    assert before.events == [] and before.sent == []
    assert expired.events == [f"paired=0,0x{RESPONSE_TIMEOUT:02x}"] and expired.sent == [DROPPED]
    assert late.sent == [] and request.sent == []
    assert again["result"] == UNKNOWN                       # the link is going down

    keys_late = after(core, *exchanged(Peripheral()), f"tick={SMP_TIMEOUT}", "bonds")
    assert keys_late[-2].events == [f"paired=0,0x{RESPONSE_TIMEOUT:02x}"] and keys_late[-2].sent == [DROPPED]
    assert keys_late[-1]["bonds"] == "0"


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED", "CORE_EVENT_PAIRING_QUESTION", "CORE_EVENT_LINK_DOWN")
def test_a_link_lost_during_a_pairing_ends_it_and_withdraws_the_passkey_shown(core):
    device = Peripheral(io=KEYBOARD_ONLY, agent=True)
    steps = after(core, "pair=0", "auto", smp_rx(device.response), disconnection_complete(LE_HANDLE, 0x08), "bonds",
                  "question=0", agent=True)
    assert steps[2].events == ["question=0,0x05"]
    assert steps[3].events == [f"paired=0,0x{AUTHENTICATION_FAILURE:02x}", "question=0,0x00", "link_down=0,0x08"]
    assert steps[4]["bonds"] == "0" and steps[5]["question.kind"] == "none"


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
def test_the_short_term_key_refused_by_the_controller_or_the_device_fails_the_pairing(core):
    device = Peripheral()
    refused = after(core, *exchanged(device)[:-1], controller=SmpController(encryption_status=0x0C))
    assert refused[-1].sent == [smp_out(failed(UNSPECIFIED_REASON))]
    assert refused[-1].events == ["paired=0,0x0c"]

    failed_change = after(core, *exchanged(device)[:-1], encryption_change(LE_HANDLE, code=0x3D))
    assert failed_change[-1].events == ["paired=0,0x3d"] and failed_change[-1].sent == [DROPPED]


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
def test_a_controller_that_gives_no_random_number_ends_the_pairing_before_anything_is_sent(core):
    steps = after(core, f"reply={LE_RAND:04x}:0c", "pair=0", "auto", controller=SmpController(randoms=()))
    assert opcodes(steps[1:]) == [LE_RAND] * 3
    assert [entry for entry in sent(steps) if not entry["hex"].startswith("01")] == []     # nothing on the air
    assert steps[-1].events == ["paired=0,0x0c"]


@pytest.mark.covers("core_pair", "core_answer", "core_question")
def test_core_pair_and_core_answer_say_busy_when_there_is_nothing_to_do(core):
    steps = after(core, "answer=0,1,0", "question=0", "pair=0", "pair=0", "answer=0,1,0", "pair=7")
    nothing, none, first, second, early, unknown = steps
    assert nothing["result"] == BUSY and none["question.kind"] == "none"
    assert first["result"] == OK and second["result"] == BUSY
    assert early["result"] == BUSY                          # no question yet
    assert unknown["result"] == UNKNOWN


# What the device asks for unasked

@pytest.mark.covers("core_pair", "HCI_EVENT_ENCRYPTION_CHANGE", "CORE_EVENT_LINK_CHANGED")
def test_a_security_request_with_a_bond_starts_encryption_with_the_stored_key(core):
    steps = after(core, lebond(), smp_rx(security_request()), "auto", smp_rx(security_request()),
                  encryption_change(LE_HANDLE), smp_rx(security_request()))
    _, request, _, during, encrypted, again = steps
    assert request.sent == [enable_encryption(OLD_KEY, RAND, EDIV)]
    assert during.sent == []                                # ignored while encryption is under way
    assert encrypted.events == ["link_changed=0,0x00"]      # nobody waited for a pairing
    assert again.sent == [] and again.events == []          # encrypted already


@pytest.mark.covers("core_pair")
def test_a_security_request_for_protection_the_bond_lacks_and_nobody_to_pair_uses_the_stored_key(core):
    steps = after(core, lebond(), smp_rx(security_request(BONDING | MITM)))
    assert steps[-1].sent == [enable_encryption(OLD_KEY, RAND, EDIV)]


@pytest.mark.covers("core_answer", "core_question", "CORE_EVENT_PAIRING_QUESTION", "CORE_EVENT_PAIRED",
                    "CORE_EVENT_BOND_CHANGED")
def test_a_security_request_without_a_bond_pairs_after_the_users_consent(core):
    device = Peripheral(agent=True)
    steps = after(core, smp_rx(security_request()), "auto", smp_rx(device.response), smp_rx(security_request()),
                  "question=0", "answer=0,1,0", smp_rx(value_pdu(PAIRING_CONFIRM, device.device_confirm)),
                  smp_rx(value_pdu(PAIRING_RANDOM, device.random)), "auto", encryption_change(LE_HANDLE), *keys(),
                  "bonds", agent=True)
    request, gathered, response, again, asked, answer = steps[:6]
    assert opcodes([request, gathered]) == [LE_RAND] * 3
    assert gathered.sent[-1] == smp_out(our_request(agent=True))
    assert response.events == ["question=0,0x01"] and response.sent == []
    assert again.sent == []                                 # ignored during a pairing
    assert asked["question.kind"] == "consent"
    assert answer["result"] == OK and answer.sent == [smp_out(value_pdu(PAIRING_CONFIRM, device.central_confirm))]
    assert steps[-2].events == ["bond_changed=0,0x00", "link_changed=0,0x00", "paired=0,0x00"]
    assert steps[-1].group("bond.0") == bond()


@pytest.mark.covers("core_answer", "CORE_EVENT_PAIRING_QUESTION", "CORE_EVENT_PAIRED")
def test_a_pairing_the_device_asked_for_ends_without_the_users_consent(core):
    device = Peripheral(agent=True)
    asked = [smp_rx(security_request()), "auto", smp_rx(device.response)]
    refused = after(core, *asked, "answer=0,0,0", "bonds", agent=True)
    assert refused[-2].sent == [smp_out(failed(PAIRING_NOT_SUPPORTED))]
    assert refused[-2].events == [f"paired=0,0x{PAIRING_NOT_ALLOWED:02x}"]
    assert refused[-1]["bonds"] == "0"

    silent = after(core, *asked, f"tick={QUESTION_TIMEOUT}", agent=True)
    assert silent[-1].sent == [smp_out(failed(PAIRING_NOT_SUPPORTED))]
    assert silent[-1].events == ["question=0,0x00", f"paired=0,0x{PAIRING_NOT_ALLOWED:02x}"]


@pytest.mark.covers("core_pair")
def test_a_security_request_without_a_bond_or_anybody_to_ask_is_answered_pairing_not_supported(core):
    steps = after(core, smp_rx(security_request(BONDING | MITM)), "auto")
    assert sent(steps) == [smp_out(failed(PAIRING_NOT_SUPPORTED))] and events(steps) == []


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
def test_core_pair_during_a_pairing_the_device_asked_for_waits_for_its_outcome(core):
    device = Peripheral(agent=True)
    steps = after(core, smp_rx(security_request()), "pair=0", "auto", smp_rx(device.response), "answer=0,1,0",
                  smp_rx(failed(PASSKEY_ENTRY_FAILED)), agent=True)
    assert steps[1]["result"] == OK
    assert steps[-1].events == [f"paired=0,0x{AUTHENTICATION_FAILURE:02x}"]
