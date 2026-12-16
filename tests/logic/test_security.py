# SPDX-License-Identifier: MPL-2.0
"""Pairing and link security (core/security.c): link keys and bonds, Secure Simple Pairing and PIN codes, the
questions put to the user, the steps from authentication to the key size, and the levels L2CAP asks for."""
import struct

import pytest

from support import (AUTHENTICATION_REQUESTED, DEDICATED_BONDING, DISCONNECT, GENERAL_BONDING, HANDLE, IO_DISPLAY_YES_NO,
                     IO_NONE, FIRST_CID, IO_CAPABILITY_REQUEST_NEGATIVE_REPLY,
                     IO_CAPABILITY_REQUEST_REPLY, KEY_AUTHENTICATED, KEY_CHANGED, KEY_COMBINATION, KEY_DEBUG,
                     KEY_UNAUTHENTICATED, LINK_KEY_REQUEST_NEGATIVE_REPLY, LINK_KEY_REQUEST_REPLY, MITM,
                     NO_BONDING, PIN_CODE_REQUEST_NEGATIVE_REPLY, PIN_CODE_REQUEST_REPLY, READ_ENCRYPTION_KEY_SIZE,
                     SET_CONNECTION_ENCRYPTION, SET_EVENT_MASK, USER_CONFIRMATION_REQUEST_NEGATIVE_REPLY,
                     USER_CONFIRMATION_REQUEST_REPLY, USER_PASSKEY_REQUEST_NEGATIVE_REPLY, USER_PASSKEY_REQUEST_REPLY,
                     WRITE_SIMPLE_PAIRING_MODE, BRINGUP, Controller, address, authentication_complete, bits, command,
                     connection_complete, disconnection_complete, encryption_change, events, hardware_error,
                     io_capability_request, io_capability_response, link_key_notification, link_key_request, opcodes,
                     packet, pin_code_request, remote_extended_features, remote_features, remote_host_features,
                     secure_controller, sig_connection_request, sig_connection_response,
                     sig_out, sig_rx, simple_pairing_complete, user_confirmation_request, user_passkey_notification,
                     user_passkey_request)

pytestmark = pytest.mark.logic

D = "aa:bb:cc:dd:ee:07"                 # the device, link 0, handle HANDLE
E = "aa:bb:cc:dd:ee:08"                 # a device without a link
KEY = bytes(range(1, 17))
OTHER_KEY = bytes(range(101, 117))
OK, BUSY, FULL, UNKNOWN = "0", "2", "3", "4"    # CORE_OK, CORE_ERROR_BUSY, CORE_ERROR_FULL, CORE_ERROR_UNKNOWN
AUTHENTICATION_FAILURE = 0x05       # Authentication Failure
PIN_OR_KEY_MISSING = 0x06           # PIN or Key Missing
COMMAND_DISALLOWED = 0x0C           # Command Disallowed
PAIRING_NOT_ALLOWED = 0x18          # Pairing Not Allowed
QUESTION = {"none": 0, "consent": 1, "confirm": 2, "passkey": 3, "pin": 4, "show": 5}     # enum CoreQuestionKind
CLOSED_SECURITY = 3                 # CORE_CHANNEL_SECURITY
PSM = 0x1001
QUESTION_TIMEOUT = 25000            # CORE_QUESTION_TIMEOUT
SECURITY_TIMEOUT = 60000            # CORE_SECURITY_TIMEOUT
OFF, LOW, MEDIUM, HIGH = range(4)   # enum CoreSecurity
HOST_SSP = bits(0)                  # feature page 1: Secure Simple Pairing (Host Support)
CONNECTION_PENDING, CONNECTION_SECURITY_BLOCK = 1, 3        # L2CAP Connection Response results (Volume 3 Part A, 4.4)
STATUS_AUTHENTICATION_PENDING = 1   # its status for "pending"


def secure(*steps, keysize=True, host=True, size=16, refuse=None, controller=None, agent=False):
    """A running controller with Secure Simple Pairing and answers for every pairing command, link 0 up to D with its
    features read (the device's host supports simple pairing unless @host is False), the key size a link gets @size,
    then @steps. @refuse maps an opcode to the Command Status it gets in place of success."""
    returned = {code: "00" + address(D).hex() for code in (
        LINK_KEY_REQUEST_REPLY, LINK_KEY_REQUEST_NEGATIVE_REPLY, PIN_CODE_REQUEST_REPLY, PIN_CODE_REQUEST_NEGATIVE_REPLY,
        IO_CAPABILITY_REQUEST_REPLY, USER_CONFIRMATION_REQUEST_REPLY, USER_CONFIRMATION_REQUEST_NEGATIVE_REPLY,
        USER_PASSKEY_REQUEST_REPLY, USER_PASSKEY_REQUEST_NEGATIVE_REPLY, IO_CAPABILITY_REQUEST_NEGATIVE_REPLY)}
    returned[READ_ENCRYPTION_KEY_SIZE] = "00" + struct.pack("<HB", HANDLE, size).hex()
    statuses = {0x0405: 0, 0x0406: 0, 0x041B: 0, 0x041C: 0, AUTHENTICATION_REQUESTED: 0, SET_CONNECTION_ENCRYPTION: 0}
    statuses.update(refuse or {})
    answers = [*(f"status={code:04x}:{value:02x}" for code, value in statuses.items()),
               *(f"reply={code:04x}:{value}" for code, value in returned.items())]
    return [*(controller or secure_controller(keysize)).running(), *answers, f"agent={int(agent)}",
            f"connect={D}", "auto", connection_complete(D, HANDLE), "auto", remote_features(HANDLE, bits(63)), "auto",
            remote_extended_features(HANDLE, 1, HOST_SSP if host else bytes(8)), "auto", *steps]


def run(core, *steps, **options):
    """What the steps after the set-up of secure() printed."""
    setup = secure(**options)
    return core(*setup, *steps)[len(setup):]


def sent(steps):
    """Every packet sent over @steps, in order."""
    return [packet_ for step in steps for packet_ in step.sent]


def cmd(opcode, parameters=b""):
    """What LogicCore prints for a command."""
    return packet(command(opcode, parameters))


def negotiated(remote_io=IO_NONE, requirements=DEDICATED_BONDING):
    """Our pairing up to the question: the controller asks for a key, then the capabilities are exchanged."""
    return [link_key_request(D), "auto", io_capability_request(D), "auto", io_capability_response(D, remote_io, requirements)]


def concluded(key_type=KEY_UNAUTHENTICATED, key=KEY, handle=HANDLE):
    """The end of a pairing: the key is made, authentication succeeds, encryption comes on."""
    return [simple_pairing_complete(D), link_key_notification(D, key, key_type), authentication_complete(handle), "auto",
            encryption_change(handle), "auto"]


def just_works(*steps):
    """Our pairing of D without a question, from core_pair() to the paired link, then @steps."""
    return ["pair=0", "auto", *negotiated(), user_confirmation_request(D), "auto", *concluded(), *steps]


def device_started(requirements=GENERAL_BONDING, remote_io=IO_NONE):
    """A pairing D starts: its IO Capability Response comes before the controller asks for ours."""
    return [io_capability_response(D, remote_io, requirements), io_capability_request(D), "auto"]


def bonded(address_=D, key=KEY, key_type=KEY_UNAUTHENTICATED, pin_length=0):
    """The bond= step for a device."""
    return f"bond={address_}:{key.hex()},{key_type},{pin_length}"


def link_info(step):
    """The link a link=<number> step printed."""
    return step.group("link")


def mask_bits(steps):
    """The bits of the Set Event Mask command sent over @steps."""
    mask = next(bytes.fromhex(p["hex"])[4:12] for p in sent(steps) if p["hex"][2:6] == "010c")
    value = int.from_bytes(mask, "little")
    return {bit for bit in range(64) if value >> bit & 1}


# Bring-up

@pytest.mark.covers("HCI_WRITE_SIMPLE_PAIRING_MODE")
def test_a_controller_with_secure_simple_pairing_is_put_in_that_mode_before_the_event_mask(core):
    steps = core(*secure_controller().running())
    codes = opcodes(steps)
    assert sent(steps)[codes.index(WRITE_SIMPLE_PAIRING_MODE)] == cmd(WRITE_SIMPLE_PAIRING_MODE, b"\x01")  # on
    assert codes.index(WRITE_SIMPLE_PAIRING_MODE) < codes.index(SET_EVENT_MASK)


@pytest.mark.covers("HCI_WRITE_SIMPLE_PAIRING_MODE")
def test_a_controller_without_it_is_not_put_in_that_mode_and_gets_no_pairing_events(core):
    steps = core(*Controller().running())
    assert WRITE_SIMPLE_PAIRING_MODE not in opcodes(steps) and opcodes(steps) == BRINGUP
    assert not mask_bits(steps) & {48, 49, 50, 51, 53, 58, 60}


@pytest.mark.covers("HCI_WRITE_SIMPLE_PAIRING_MODE", "HCI_EVENT_IO_CAPABILITY_REQUEST", "HCI_EVENT_IO_CAPABILITY_RESPONSE",
                    "HCI_EVENT_USER_CONFIRMATION_REQUEST", "HCI_EVENT_USER_PASSKEY_REQUEST",
                    "HCI_EVENT_SIMPLE_PAIRING_COMPLETE", "HCI_EVENT_USER_PASSKEY_NOTIFICATION",
                    "HCI_EVENT_REMOTE_HOST_FEATURES")
def test_with_secure_simple_pairing_the_mask_also_has_the_events_of_a_pairing(core):
    # IO Capability Request/Response, User Confirmation/Passkey Request, Simple Pairing Complete, User Passkey
    # Notification, Remote Host Supported Features Notification (Volume 4 Part E, 7.7)
    assert mask_bits(core(*secure_controller().running())) >= {48, 49, 50, 51, 53, 58, 60}


@pytest.mark.covers("HCI_EVENT_AUTHENTICATION_COMPLETE", "HCI_EVENT_ENCRYPTION_CHANGE", "HCI_EVENT_LINK_KEY_REQUEST",
                    "HCI_EVENT_LINK_KEY_NOTIFICATION", "HCI_EVENT_PIN_CODE_REQUEST")
@pytest.mark.parametrize("controller", [Controller, secure_controller])
def test_every_controller_gets_the_events_of_authentication_and_link_keys(core, controller):
    # Authentication Complete 5, Encryption Change 7, PIN Code Request 21, Link Key Request 22, Link Key Notification 23
    assert mask_bits(core(*controller().running())) >= {5, 7, 21, 22, 23}


# Bonds

@pytest.mark.covers("core_bond_add", "core_bond")
def test_a_bond_given_to_the_core_is_listed_with_everything_it_was_given(core):
    steps = core(*secure(bonded(D, KEY, KEY_AUTHENTICATED, 0), "bonds"))
    assert steps[-2]["result"] == OK
    assert steps[-1].group("bond") == {"0.address": D, "0.key": KEY.hex(), "0.type": "5", "0.pin_length": "0",
                                       "0.slot": "0"}
    assert steps[-1]["bonds"] == "1"


@pytest.mark.covers("core_bond_add", "core_bond")
def test_giving_a_device_a_second_key_replaces_the_first_in_its_slot(core):
    steps = core(*secure(bonded(E, KEY), bonded(D, KEY), bonded(D, OTHER_KEY, KEY_COMBINATION, 4), "bonds"))
    listing = steps[-1].group("bond")
    assert steps[-2]["result"] == OK and steps[-1]["bonds"] == "2"
    assert (listing["1.address"], listing["1.key"], listing["1.type"], listing["1.pin_length"]) == (
        D, OTHER_KEY.hex(), "0", "4")


@pytest.mark.covers("core_bond_add")
def test_the_seventeenth_device_does_not_fit_but_a_known_one_can_still_change_its_key(core):
    devices = [f"aa:bb:cc:dd:01:{number:02x}" for number in range(17)]
    steps = run(core, *(bonded(device) for device in devices), bonded(devices[3], OTHER_KEY), "bonds")
    assert [step["result"] for step in steps[:17]] == [OK] * 16 + [FULL]       # CORE_BONDS_MAX is 16
    assert steps[17]["result"] == OK and steps[18]["bonds"] == "16"
    assert steps[18].group("bond")["3.key"] == OTHER_KEY.hex()


@pytest.mark.covers("core_bond_remove", "core_bond", "CORE_EVENT_BOND_CHANGED")
def test_removing_a_bond_posts_its_slot_and_the_listing_is_without_it(core):
    steps = core(*secure(bonded(E), bonded(D), "unbond=" + E, "bonds"))
    assert steps[-2]["result"] == OK and steps[-2].events == ["bond_changed=0,0x00"]
    assert steps[-1]["bonds"] == "1" and steps[-1]["bond.0.address"] == D and steps[-1]["bond.0.slot"] == "1"


@pytest.mark.covers("core_bond_remove", "CORE_EVENT_BOND_CHANGED")
def test_removing_the_bond_of_an_unknown_device_is_an_unknown_result_and_posts_nothing(core):
    steps = core(*secure(bonded(D), "unbond=" + E))
    assert steps[-1]["result"] == UNKNOWN and steps[-1].events == []


@pytest.mark.covers("core_bond")
def test_a_slot_that_is_empty_or_out_of_range_is_not_listed(core):
    steps = core(*secure(bonded(D), "unbond=" + D, "bonds"))
    assert steps[-1]["bonds"] == "0" and steps[-1].group("bond") == {}


@pytest.mark.covers("core_bond_add", "core_bond")
def test_bonds_survive_a_controller_reset_after_a_hardware_error(core):
    steps = core(*secure(bonded(D), hardware_error(), "auto", "bonds"))
    assert steps[-1]["bonds"] == "1" and steps[-1]["bond.0.key"] == KEY.hex()


@pytest.mark.covers("core_bond_add", "core_bond")
def test_bonds_survive_stopping_and_starting_the_core(core):
    steps = core(*secure(bonded(D), "stop", "auto", "start", "auto", "bonds"))
    assert steps[-1]["bonds"] == "1" and steps[-1]["bond.0.key"] == KEY.hex()


# Link keys asked for

@pytest.mark.covers("HCI_EVENT_LINK_KEY_REQUEST", "core_bond_add")
def test_a_link_key_request_for_a_bonded_device_is_answered_with_its_address_and_key(core):
    steps = run(core, bonded(D), link_key_request(D), "auto")
    assert sent(steps)[-1:] == [cmd(LINK_KEY_REQUEST_REPLY, address(D) + KEY)]


@pytest.mark.covers("HCI_EVENT_LINK_KEY_REQUEST")
def test_a_link_key_request_for_a_device_without_a_bond_is_answered_with_none(core):
    steps = run(core, bonded(E), link_key_request(D), "auto")
    assert sent(steps)[-1:] == [cmd(LINK_KEY_REQUEST_NEGATIVE_REPLY, address(D))]


@pytest.mark.covers("HCI_EVENT_LINK_KEY_REQUEST", "core_bond_add")
def test_a_link_key_request_for_an_address_with_no_link_is_answered_from_the_bonds(core):
    steps = run(core, bonded(E, OTHER_KEY), link_key_request(E), "auto")
    assert sent(steps)[-1:] == [cmd(LINK_KEY_REQUEST_REPLY, address(E) + OTHER_KEY)]


@pytest.mark.covers("HCI_EVENT_LINK_KEY_REQUEST", "core_bond_add")
@pytest.mark.parametrize("key_type,reply", [(KEY_UNAUTHENTICATED, LINK_KEY_REQUEST_NEGATIVE_REPLY),
                                            (KEY_AUTHENTICATED, LINK_KEY_REQUEST_REPLY)])
def test_while_the_high_level_is_raised_a_key_that_is_not_authenticated_is_refused_to_force_a_new_pairing(
        core, key_type, reply):
    steps = run(core, bonded(D, KEY, key_type), f"open=0,{PSM},{HIGH}", "auto", link_key_request(D), "auto")
    assert steps[-2].opcodes == [reply]


@pytest.mark.covers("HCI_EVENT_LINK_KEY_REQUEST", "core_bond_add")
def test_the_same_key_is_given_when_only_the_medium_level_is_raised(core):
    steps = run(core, bonded(D), f"open=0,{PSM},{MEDIUM}", "auto", link_key_request(D), "auto")
    assert steps[-2].opcodes == [LINK_KEY_REQUEST_REPLY]


@pytest.mark.covers("HCI_EVENT_LINK_KEY_REQUEST", "core_bond_add", "core_link")
def test_the_link_takes_the_type_of_the_key_it_was_given(core):
    steps = run(core, bonded(D, KEY, KEY_AUTHENTICATED), link_key_request(D), "auto", "link=0")
    assert link_info(steps[-1])["key_type"] == "5"


# Our pairing, just works

@pytest.mark.covers("core_pair", "HCI_EVENT_LINK_KEY_REQUEST", "HCI_EVENT_IO_CAPABILITY_REQUEST",
                    "HCI_EVENT_IO_CAPABILITY_RESPONSE", "HCI_EVENT_USER_CONFIRMATION_REQUEST",
                    "HCI_EVENT_SIMPLE_PAIRING_COMPLETE", "HCI_EVENT_LINK_KEY_NOTIFICATION",
                    "HCI_EVENT_AUTHENTICATION_COMPLETE", "HCI_EVENT_ENCRYPTION_CHANGE")
def test_pairing_with_a_device_without_a_display_sends_exactly_the_commands_of_a_just_works_pairing(core):
    steps = run(core, *just_works())
    assert opcodes(steps) == [AUTHENTICATION_REQUESTED, LINK_KEY_REQUEST_NEGATIVE_REPLY, IO_CAPABILITY_REQUEST_REPLY,
                              USER_CONFIRMATION_REQUEST_REPLY, SET_CONNECTION_ENCRYPTION, READ_ENCRYPTION_KEY_SIZE]
    assert sent(steps) == [cmd(AUTHENTICATION_REQUESTED, struct.pack("<H", HANDLE)),
                           cmd(LINK_KEY_REQUEST_NEGATIVE_REPLY, address(D)),
                           cmd(IO_CAPABILITY_REQUEST_REPLY, address(D) + bytes([IO_NONE, 0, DEDICATED_BONDING])),
                           cmd(USER_CONFIRMATION_REQUEST_REPLY, address(D)),
                           cmd(SET_CONNECTION_ENCRYPTION, struct.pack("<HB", HANDLE, 1)),
                           cmd(READ_ENCRYPTION_KEY_SIZE, struct.pack("<H", HANDLE))]


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED", "CORE_EVENT_BOND_CHANGED", "CORE_EVENT_LINK_CHANGED", "core_link",
                    "core_bond")
def test_a_pairing_that_succeeds_is_posted_and_leaves_the_link_encrypted_with_the_bond_stored(core):
    steps = run(core, *just_works("link=0", "bonds"))
    assert steps[0]["result"] == OK
    assert events(steps) == ["bond_changed=0,0x00", "link_changed=0,0x00", "paired=0,0x00"]
    assert link_info(steps[-2]) == {"found": "yes", "address": D, "handle": str(HANDLE), "state": "up",
                                    "incoming": "no", "authenticated": "yes", "encrypted": "yes", "key_type": "4"}
    assert steps[-1].group("bond") == {"0.address": D, "0.key": KEY.hex(), "0.type": "4", "0.pin_length": "0",
                                       "0.slot": "0"}


@pytest.mark.covers("core_pair", "core_set_agent", "HCI_EVENT_IO_CAPABILITY_REQUEST")
@pytest.mark.parametrize("agent,capability,requirements", [(False, IO_NONE, DEDICATED_BONDING),
                                                           (True, IO_DISPLAY_YES_NO, DEDICATED_BONDING | MITM)])
def test_the_io_capability_we_state_depends_on_whether_somebody_answers_questions(core, agent, capability, requirements):
    steps = run(core, "pair=0", "auto", link_key_request(D), "auto", io_capability_request(D), "auto", agent=agent)
    assert sent(steps)[-1:] == [cmd(IO_CAPABILITY_REQUEST_REPLY, address(D) + bytes([capability, 0, requirements]))]


@pytest.mark.covers("core_pair", "core_set_agent", "HCI_EVENT_USER_CONFIRMATION_REQUEST")
def test_with_an_agent_a_device_without_a_display_is_still_accepted_without_a_question(core):
    steps = run(core, "pair=0", "auto", *negotiated(IO_NONE), user_confirmation_request(D), "auto", agent=True)
    assert opcodes(steps)[-1:] == [USER_CONFIRMATION_REQUEST_REPLY]
    assert "question" not in " ".join(events(steps))


@pytest.mark.covers("core_pair", "HCI_EVENT_PIN_CODE_REQUEST")
def test_pairing_is_started_by_authentication_even_with_a_device_that_can_only_use_a_pin(core):
    steps = run(core, "pair=0", host=False)
    assert steps[0]["result"] == OK and steps[0].sent == [cmd(AUTHENTICATION_REQUESTED, struct.pack("<H", HANDLE))]


# Numeric comparison

@pytest.mark.covers("core_pair", "core_set_agent", "core_question", "CORE_EVENT_PAIRING_QUESTION",
                    "HCI_EVENT_USER_CONFIRMATION_REQUEST")
def test_a_device_with_a_display_makes_the_user_confirm_the_number_it_shows(core):
    steps = run(core, "pair=0", "auto", *negotiated(IO_DISPLAY_YES_NO, GENERAL_BONDING | MITM),
                user_confirmation_request(D, 123456), "question=0", agent=True)
    assert steps[-2].events == [f"question=0,0x0{QUESTION['confirm']}"]
    assert steps[-1].group("question") == {"kind": "confirm", "number": "123456"}
    assert steps[-2].sent == []


@pytest.mark.covers("core_answer", "HCI_EVENT_USER_CONFIRMATION_REQUEST")
@pytest.mark.parametrize("accept,reply", [(1, USER_CONFIRMATION_REQUEST_REPLY),
                                          (0, USER_CONFIRMATION_REQUEST_NEGATIVE_REPLY)])
def test_the_users_answer_to_a_number_is_a_reply_or_a_negative_reply(core, accept, reply):
    steps = run(core, "pair=0", "auto", *negotiated(IO_DISPLAY_YES_NO, GENERAL_BONDING | MITM),
                user_confirmation_request(D), f"answer=0,{accept},0", "auto", "question=0", agent=True)
    assert steps[-3]["result"] == OK and sent(steps)[-1:] == [cmd(reply, address(D))]
    assert steps[-1]["question.kind"] == "none"


@pytest.mark.covers("core_answer", "core_question")
def test_a_second_answer_when_nothing_is_asked_any_more_is_busy(core):
    steps = run(core, "pair=0", "auto", *negotiated(IO_DISPLAY_YES_NO, GENERAL_BONDING | MITM),
                user_confirmation_request(D), "answer=0,1,0", "auto", "answer=0,1,0", agent=True)
    assert steps[-1]["result"] == BUSY and steps[-1].sent == []


@pytest.mark.covers("core_answer", "core_question")
def test_an_answer_for_a_link_that_does_not_exist_is_unknown(core):
    assert run(core, "answer=5,1,0")[0]["result"] == UNKNOWN


@pytest.mark.covers("core_question", "core_answer")
def test_a_question_nobody_answers_is_a_refusal_after_25_seconds(core):
    steps = run(core, "pair=0", "auto", *negotiated(IO_DISPLAY_YES_NO, GENERAL_BONDING | MITM),
                user_confirmation_request(D), f"tick={QUESTION_TIMEOUT - 1}", "tick=1", "question=0", agent=True)
    assert steps[-3].sent == [] and sent(steps)[-1:] == [cmd(USER_CONFIRMATION_REQUEST_NEGATIVE_REPLY, address(D))]
    assert steps[-1]["question.kind"] == "none"


@pytest.mark.covers("HCI_EVENT_USER_CONFIRMATION_REQUEST", "core_set_agent")
def test_without_an_agent_we_state_no_display_so_a_pairing_we_started_is_just_works_whatever_the_device_can_show(core):
    steps = run(core, "pair=0", "auto", *negotiated(IO_DISPLAY_YES_NO, GENERAL_BONDING | MITM),
                user_confirmation_request(D), "auto")
    assert sent(steps)[-1:] == [cmd(USER_CONFIRMATION_REQUEST_REPLY, address(D))] and "question" not in " ".join(events(steps))


@pytest.mark.covers("HCI_EVENT_USER_CONFIRMATION_REQUEST")
def test_the_high_level_is_refused_by_a_device_with_nothing_to_show_so_no_key_can_be_made_for_it(core):
    steps = run(core, f"open=0,{PSM},{HIGH}", "auto", *negotiated(IO_NONE, DEDICATED_BONDING),
                user_confirmation_request(D), "auto", agent=True)
    assert sent(steps)[-1:] == [cmd(USER_CONFIRMATION_REQUEST_NEGATIVE_REPLY, address(D))]


# Consent

@pytest.mark.covers("core_question", "CORE_EVENT_PAIRING_QUESTION", "HCI_EVENT_IO_CAPABILITY_RESPONSE",
                    "HCI_EVENT_USER_CONFIRMATION_REQUEST", "core_set_agent")
def test_a_pairing_the_device_starts_asks_the_user_for_consent(core):
    steps = run(core, *device_started(), user_confirmation_request(D), "question=0", agent=True)
    assert "question=0,0x01" in steps[-2].events and steps[-2].sent == []
    assert steps[-1].group("question") == {"kind": "consent", "number": "0"}
    assert sent(steps)[-1:] == [cmd(IO_CAPABILITY_REQUEST_REPLY, address(D) + bytes([IO_DISPLAY_YES_NO, 0, 0x04]))]


@pytest.mark.covers("core_answer", "HCI_EVENT_USER_CONFIRMATION_REQUEST")
@pytest.mark.parametrize("accept,reply", [(1, USER_CONFIRMATION_REQUEST_REPLY),
                                          (0, USER_CONFIRMATION_REQUEST_NEGATIVE_REPLY)])
def test_the_users_consent_is_a_reply_and_a_refusal_a_negative_reply(core, accept, reply):
    steps = run(core, *device_started(), user_confirmation_request(D), f"answer=0,{accept},0", "auto", agent=True)
    assert sent(steps)[-1:] == [cmd(reply, address(D))]


@pytest.mark.covers("HCI_EVENT_IO_CAPABILITY_REQUEST", "core_set_agent")
def test_a_pairing_the_device_starts_is_refused_when_nobody_answers_questions(core):
    steps = run(core, *device_started())
    assert sent(steps)[-1:] == [cmd(IO_CAPABILITY_REQUEST_NEGATIVE_REPLY, address(D) + bytes([PAIRING_NOT_ALLOWED]))]
    assert events(steps) == []


@pytest.mark.covers("core_pair", "core_question", "HCI_EVENT_USER_CONFIRMATION_REQUEST", "core_bond_add")
def test_pairing_again_with_a_device_that_has_a_bond_needs_the_users_consent(core):
    steps = run(core, bonded(), "pair=0", "auto", *negotiated(IO_NONE), user_confirmation_request(D), "question=0",
                agent=True)
    assert steps[-2].events == ["question=0,0x01"] and steps[-1]["question.kind"] == "consent"


@pytest.mark.covers("core_pair", "HCI_EVENT_USER_CONFIRMATION_REQUEST", "core_bond_add")
def test_pairing_again_with_a_bonded_device_and_nobody_to_ask_is_refused(core):
    steps = run(core, bonded(), "pair=0", "auto", *negotiated(IO_NONE), user_confirmation_request(D), "auto")
    assert sent(steps)[-1:] == [cmd(USER_CONFIRMATION_REQUEST_NEGATIVE_REPLY, address(D))]


@pytest.mark.covers("HCI_EVENT_SIMPLE_PAIRING_COMPLETE", "CORE_EVENT_PAIRED", "CORE_EVENT_PAIRING_QUESTION")
@pytest.mark.parametrize("code", [0x00, AUTHENTICATION_FAILURE])
def test_the_end_of_a_pairing_the_device_started_is_posted_and_withdraws_the_question(core, code):
    steps = run(core, *device_started(), user_confirmation_request(D), simple_pairing_complete(D, code), "question=0",
                agent=True)
    assert steps[-2].events == ["question=0,0x00", f"paired=0,0x{code:02x}"]
    assert steps[-1]["question.kind"] == "none"


@pytest.mark.covers("HCI_EVENT_SIMPLE_PAIRING_COMPLETE")
def test_a_simple_pairing_complete_for_an_address_with_no_link_is_ignored(core):
    assert run(core, simple_pairing_complete(E))[0].events == []


# Passkey

@pytest.mark.covers("HCI_EVENT_USER_PASSKEY_REQUEST", "CORE_EVENT_PAIRING_QUESTION", "core_question")
def test_a_passkey_request_asks_the_user_to_type_the_number_the_device_shows(core):
    steps = run(core, user_passkey_request(D), "question=0", agent=True)
    assert steps[-2].events == ["question=0,0x03"] and steps[-1]["question.kind"] == "passkey"


@pytest.mark.covers("core_answer", "HCI_EVENT_USER_PASSKEY_REQUEST")
def test_the_number_the_user_types_goes_to_the_controller_little_endian(core):
    steps = run(core, user_passkey_request(D), "answer=0,1,654321", "auto", agent=True)
    assert steps[-2]["result"] == OK
    assert sent(steps)[-1:] == [cmd(USER_PASSKEY_REQUEST_REPLY, address(D) + bytes([0xF1, 0xFB, 0x09, 0x00]))]


@pytest.mark.covers("core_answer", "HCI_EVENT_USER_PASSKEY_REQUEST")
def test_a_user_who_does_not_type_a_number_refuses(core):
    steps = run(core, user_passkey_request(D), "answer=0,0,0", "auto", agent=True)
    assert sent(steps)[-1:] == [cmd(USER_PASSKEY_REQUEST_NEGATIVE_REPLY, address(D))]


@pytest.mark.covers("HCI_EVENT_USER_PASSKEY_REQUEST", "core_set_agent")
def test_without_an_agent_a_passkey_request_is_refused_at_once(core):
    steps = run(core, user_passkey_request(D), "auto")
    assert sent(steps)[-1:] == [cmd(USER_PASSKEY_REQUEST_NEGATIVE_REPLY, address(D))] and steps[-2].events == []


@pytest.mark.covers("HCI_EVENT_USER_PASSKEY_NOTIFICATION", "core_question", "CORE_EVENT_PAIRING_QUESTION",
                    "core_answer")
def test_a_passkey_notification_shows_the_number_and_takes_no_answer(core):
    steps = run(core, user_passkey_notification(D, 654321), "question=0", "answer=0,1,0", agent=True)
    assert steps[0].events == ["question=0,0x05"]
    assert steps[1].group("question") == {"kind": "show", "number": "654321"}
    assert steps[2]["result"] == BUSY and steps[2].sent == []


@pytest.mark.covers("HCI_EVENT_USER_PASSKEY_NOTIFICATION", "HCI_EVENT_SIMPLE_PAIRING_COMPLETE")
def test_the_number_shown_is_withdrawn_when_the_pairing_ends(core):
    steps = run(core, user_passkey_notification(D), simple_pairing_complete(D, 0), "question=0", agent=True)
    assert steps[1].events[0] == "question=0,0x00" and steps[2]["question.kind"] == "none"


@pytest.mark.covers("HCI_EVENT_USER_PASSKEY_NOTIFICATION")
def test_a_number_shown_stays_until_the_pairing_ends_however_long_it_takes(core):
    steps = run(core, user_passkey_notification(D), f"tick={QUESTION_TIMEOUT * 2}", "question=0", agent=True)
    assert steps[-1]["question.kind"] == "show" and steps[-2].sent == []


# Legacy PIN

@pytest.mark.covers("HCI_EVENT_PIN_CODE_REQUEST", "CORE_EVENT_PAIRING_QUESTION", "core_question")
def test_a_pin_code_request_asks_the_user_for_the_pin(core):
    steps = run(core, pin_code_request(D), "question=0", agent=True)
    assert steps[-2].events == ["question=0,0x04"] and steps[-1]["question.kind"] == "pin"


@pytest.mark.covers("core_answer", "HCI_EVENT_PIN_CODE_REQUEST")
@pytest.mark.parametrize("pin", ["1234", "0123456789abcdef", "0"])
def test_a_pin_goes_to_the_controller_with_its_length_and_zero_padded_to_16_octets(core, pin):
    steps = run(core, pin_code_request(D), f"pin=0:{pin}", "auto", agent=True)
    assert steps[-2]["result"] == OK
    assert sent(steps)[-1:] == [cmd(PIN_CODE_REQUEST_REPLY, address(D) + bytes([len(pin)]) + pin.encode().ljust(16, b"\0"))]


@pytest.mark.covers("core_answer", "HCI_EVENT_PIN_CODE_REQUEST")
@pytest.mark.parametrize("pin", ["", "0123456789abcdefg"])
def test_a_pin_that_is_empty_or_longer_than_16_characters_is_refused(core, pin):
    steps = run(core, pin_code_request(D), f"pin=0:{pin}", "auto", agent=True)
    assert sent(steps)[-1:] == [cmd(PIN_CODE_REQUEST_NEGATIVE_REPLY, address(D))]


@pytest.mark.covers("core_answer")
def test_a_user_who_has_no_pin_refuses(core):
    steps = run(core, pin_code_request(D), "answer=0,0,0", "auto", agent=True)
    assert sent(steps)[-1:] == [cmd(PIN_CODE_REQUEST_NEGATIVE_REPLY, address(D))]


@pytest.mark.covers("HCI_EVENT_PIN_CODE_REQUEST", "core_set_agent")
def test_without_an_agent_a_pin_code_request_is_refused_at_once(core):
    steps = run(core, pin_code_request(D), "auto")
    assert sent(steps)[-1:] == [cmd(PIN_CODE_REQUEST_NEGATIVE_REPLY, address(D))] and steps[-2].events == []


@pytest.mark.covers("HCI_EVENT_LINK_KEY_NOTIFICATION", "core_bond")
@pytest.mark.parametrize("pin", ["1234", "0123456789abcdef"])
def test_a_combination_key_is_stored_with_the_length_of_the_pin_that_made_it(core, pin):
    steps = run(core, "pair=0", "auto", pin_code_request(D), f"pin=0:{pin}", "auto", link_key_notification(D, KEY, 0),
                "bonds", agent=True, host=False)
    assert steps[-1].group("bond") == {"0.address": D, "0.key": KEY.hex(), "0.type": "0", "0.pin_length": str(len(pin)),
                                       "0.slot": "0"}


@pytest.mark.covers("HCI_EVENT_LINK_KEY_NOTIFICATION", "core_bond")
def test_a_combination_key_is_stored_even_when_no_bonding_was_asked_for(core):
    steps = run(core, link_key_notification(D, KEY, KEY_COMBINATION), "bonds")
    assert steps[-1]["bonds"] == "1" and steps[0].events == ["bond_changed=0,0x00"]


@pytest.mark.covers("HCI_EVENT_LINK_KEY_REQUEST", "core_bond_add")
@pytest.mark.parametrize("pin_length,reply", [(4, LINK_KEY_REQUEST_NEGATIVE_REPLY), (16, LINK_KEY_REQUEST_REPLY)])
def test_a_key_from_a_pin_is_authenticated_for_the_high_level_only_when_the_pin_had_16_characters(
        core, pin_length, reply):
    steps = run(core, bonded(D, KEY, KEY_COMBINATION, pin_length), f"open=0,{PSM},{HIGH}", "auto", link_key_request(D),
                "auto", host=False)
    assert steps[-2].opcodes == [reply]


# Link Key Notification

@pytest.mark.covers("HCI_EVENT_LINK_KEY_NOTIFICATION", "core_bond")
def test_a_key_of_a_bonding_pairing_is_stored_with_its_type(core):
    steps = run(core, *just_works("bonds"))
    assert steps[-1]["bond.0.type"] == "4" and steps[-1]["bonds"] == "1"


@pytest.mark.covers("HCI_EVENT_LINK_KEY_NOTIFICATION", "HCI_EVENT_IO_CAPABILITY_RESPONSE", "core_bond")
@pytest.mark.parametrize("remote_requirements", [NO_BONDING, NO_BONDING | MITM])
def test_a_key_is_not_stored_when_the_device_asked_for_no_bonding(core, remote_requirements):
    steps = run(core, "pair=0", "auto", *negotiated(IO_NONE, remote_requirements), user_confirmation_request(D), "auto",
                *concluded(), "bonds")
    assert steps[-1]["bonds"] == "0" and "bond_changed=0,0x00" not in events(steps)


@pytest.mark.covers("HCI_EVENT_LINK_KEY_NOTIFICATION", "core_bond")
def test_a_key_is_not_stored_when_we_asked_for_no_bonding(core):
    steps = run(core, f"open=0,{PSM},{LOW}", "auto", *negotiated(IO_NONE, GENERAL_BONDING), *concluded(), "bonds")
    assert steps[1 + 3].sent == [cmd(IO_CAPABILITY_REQUEST_REPLY, address(D) + bytes([IO_NONE, 0, NO_BONDING]))]
    assert steps[-1]["bonds"] == "0"


@pytest.mark.covers("HCI_EVENT_LINK_KEY_NOTIFICATION", "core_bond")
@pytest.mark.parametrize("key_type", [KEY_UNAUTHENTICATED, KEY_AUTHENTICATED])
def test_a_key_for_a_device_with_no_link_is_stored_only_when_it_is_a_combination_key(core, key_type):
    steps = run(core, link_key_notification(E, KEY, key_type), "bonds")
    assert steps[-1]["bonds"] == "0"


@pytest.mark.covers("HCI_EVENT_LINK_KEY_NOTIFICATION", "core_bond")
def test_a_debug_key_is_never_stored(core):
    steps = run(core, "pair=0", "auto", *negotiated(), user_confirmation_request(D), "auto",
                *concluded(KEY_DEBUG), "bonds")
    assert steps[-1]["bonds"] == "0" and "bond_changed=0,0x00" not in events(steps)


@pytest.mark.covers("HCI_EVENT_LINK_KEY_NOTIFICATION", "core_bond")
def test_a_key_of_all_zeros_is_not_stored_and_the_link_is_disconnected_with_authentication_failure(core):
    steps = run(core, "pair=0", "auto", *negotiated(), user_confirmation_request(D), "auto",
                link_key_notification(D, bytes(16), KEY_UNAUTHENTICATED), "auto", "bonds")
    assert sent(steps)[-1:] == [cmd(DISCONNECT, struct.pack("<HB", HANDLE, AUTHENTICATION_FAILURE))]
    assert steps[-1]["bonds"] == "0"


@pytest.mark.covers("HCI_EVENT_LINK_KEY_NOTIFICATION", "core_bond_add", "core_bond")
def test_a_changed_combination_key_keeps_the_type_of_the_key_it_replaces(core):
    steps = run(core, bonded(D, KEY, KEY_AUTHENTICATED), link_key_request(D), "auto",
                link_key_notification(D, OTHER_KEY, KEY_CHANGED), "bonds", "link=0")
    assert link_info(steps[-1])["key_type"] == "5"
    assert (steps[-2]["bond.0.key"], steps[-2]["bond.0.type"]) == (OTHER_KEY.hex(), "5")


@pytest.mark.covers("HCI_EVENT_LINK_KEY_NOTIFICATION", "core_bond")
def test_a_changed_combination_key_with_no_key_stored_counts_as_a_combination_key(core):
    steps = run(core, link_key_notification(D, KEY, KEY_CHANGED), "bonds", "link=0")
    assert steps[-2]["bond.0.type"] == "0" and link_info(steps[-1])["key_type"] == "0"


# Steps and failures

@pytest.mark.covers("HCI_EVENT_AUTHENTICATION_COMPLETE", "CORE_EVENT_PAIRED")
def test_an_authentication_that_fails_ends_the_pairing_with_its_status_and_sends_nothing_more(core):
    steps = run(core, "pair=0", "auto", authentication_complete(HANDLE, PIN_OR_KEY_MISSING), "auto", "link=0")
    assert events(steps) == [f"paired=0,0x{PIN_OR_KEY_MISSING:02x}"] and opcodes(steps) == [AUTHENTICATION_REQUESTED]
    assert link_info(steps[-1])["encrypted"] == "no" and link_info(steps[-1])["authenticated"] == "no"


@pytest.mark.covers("HCI_EVENT_AUTHENTICATION_COMPLETE", "core_bond", "CORE_EVENT_BOND_CHANGED")
def test_a_device_that_has_forgotten_its_key_has_its_bond_marked_until_a_key_is_taken_or_made_again(core):
    refused = run(core, bonded(), "pair=0", "auto", authentication_complete(HANDLE, PIN_OR_KEY_MISSING), "bonds")
    assert refused[-2].events == ["bond_changed=0,0x00", f"paired=0,0x{PIN_OR_KEY_MISSING:02x}"]
    assert refused[-1]["bond.0.flags"] == "8" and refused[-1]["bond.0.key"] == KEY.hex()

    taken = run(core, bonded(), "pair=0", "auto", authentication_complete(HANDLE, PIN_OR_KEY_MISSING), "pair=0", "auto",
                authentication_complete(HANDLE), "bonds")
    assert taken[-2].events[0] == "bond_changed=0,0x00" and "bond.0.flags" not in taken[-1]

    made = run(core, bonded(), "pair=0", "auto", authentication_complete(HANDLE, PIN_OR_KEY_MISSING),
               link_key_notification(D, bytes(range(16, 32)), KEY_UNAUTHENTICATED), "bonds")
    assert "bond.0.flags" not in made[-1]

    other = run(core, bonded(), "pair=0", "auto", authentication_complete(HANDLE, 0x05), "bonds")
    assert "bond.0.flags" not in other[-1]               # any other failure says nothing of the key


@pytest.mark.covers("core_bond_authenticated")
def test_a_bonds_key_is_authenticated_by_its_type_or_a_full_pin_and_an_le_one_by_its_flag(core):
    steps = core(*Controller().running(), bonded(key_type=KEY_UNAUTHENTICATED), bonded("00:11:22:33:44:01", key_type=5),
                 bonded("00:11:22:33:44:02", key_type=0, pin_length=16),
                 bonded("00:11:22:33:44:03", key_type=0, pin_length=4),
                 f"lebond=00:11:22:33:44:04,1:{KEY.hex()},0,{bytes(8).hex()},16,2",
                 f"lebond=00:11:22:33:44:05,1:{KEY.hex()},0,{bytes(8).hex()},16,0", "authenticated")
    assert steps[-1]["authenticated"] == "nyynyn"


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
def test_authentication_requested_refused_by_the_controller_ends_the_pairing_with_its_status(core):
    steps = run(core, "pair=0", "auto", refuse={AUTHENTICATION_REQUESTED: COMMAND_DISALLOWED})
    assert events(steps) == [f"paired=0,0x{COMMAND_DISALLOWED:02x}"]


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
def test_a_pairing_can_be_started_again_after_it_failed(core):
    steps = run(core, "pair=0", "auto", authentication_complete(HANDLE, PIN_OR_KEY_MISSING), "pair=0", "auto")
    assert steps[-2]["result"] == OK and steps[-1].opcodes == []
    assert sent(steps)[-1:] == [cmd(AUTHENTICATION_REQUESTED, struct.pack("<H", HANDLE))]


@pytest.mark.covers("HCI_EVENT_ENCRYPTION_CHANGE", "CORE_EVENT_PAIRED")
def test_a_failed_encryption_ends_the_pairing_with_its_status_and_disconnects_the_link(core):
    steps = run(core, "pair=0", "auto", authentication_complete(HANDLE), "auto",
                encryption_change(HANDLE, 0, PIN_OR_KEY_MISSING), "auto")
    assert steps[-2].events == [f"paired=0,0x{PIN_OR_KEY_MISSING:02x}"]
    assert sent(steps)[-1:] == [cmd(DISCONNECT, struct.pack("<HB", HANDLE, AUTHENTICATION_FAILURE))]


@pytest.mark.covers("HCI_EVENT_ENCRYPTION_CHANGE", "CORE_EVENT_LINK_CHANGED", "core_link")
def test_encryption_switched_off_by_the_device_is_posted_and_the_link_says_so(core):
    steps = run(core, *just_works(), encryption_change(HANDLE, 0), "link=0")
    assert steps[-2].events == ["link_changed=0,0x00"] and steps[-2].sent == []
    assert link_info(steps[-1])["encrypted"] == "no"


@pytest.mark.covers("HCI_EVENT_ENCRYPTION_CHANGE", "CORE_EVENT_LINK_CHANGED", "core_link")
def test_encryption_switched_on_by_the_device_makes_the_link_authenticated_and_checks_the_key_size(core):
    steps = run(core, encryption_change(HANDLE, 1), "auto", "link=0")
    assert events(steps) == ["link_changed=0,0x00"] and opcodes(steps) == [READ_ENCRYPTION_KEY_SIZE]
    assert link_info(steps[-1])["encrypted"] == "yes" and link_info(steps[-1])["authenticated"] == "yes"


@pytest.mark.covers("HCI_EVENT_ENCRYPTION_CHANGE", "CORE_EVENT_PAIRED")
@pytest.mark.parametrize("size,works", [(7, True), (6, False), (1, False)])
def test_a_key_of_less_than_7_octets_is_no_encryption_and_the_link_is_dropped(core, size, works):
    steps = run(core, "pair=0", "auto", authentication_complete(HANDLE), "auto", encryption_change(HANDLE), "auto",
                "link=0", size=size)
    assert (events(steps)[-1], link_info(steps[-1])["encrypted"]) == (
        ("paired=0,0x00", "yes") if works else (f"paired=0,0x{AUTHENTICATION_FAILURE:02x}", "no"))
    assert (cmd(DISCONNECT, struct.pack("<HB", HANDLE, AUTHENTICATION_FAILURE)) in sent(steps)) == (not works)


@pytest.mark.covers("HCI_EVENT_ENCRYPTION_CHANGE", "CORE_EVENT_PAIRED")
def test_a_controller_that_cannot_read_the_key_size_is_done_after_the_encryption_change(core):
    steps = run(core, "pair=0", "auto", authentication_complete(HANDLE), "auto", encryption_change(HANDLE), "auto",
                keysize=False)
    assert READ_ENCRYPTION_KEY_SIZE not in opcodes(steps) and events(steps)[-1] == "paired=0,0x00"


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
def test_a_pairing_that_takes_60_seconds_is_over_with_authentication_failure(core):
    steps = run(core, "pair=0", "auto", f"tick={SECURITY_TIMEOUT - 1}", "tick=1", "pair=0")
    assert steps[-3].events == [] and steps[-2].events == [f"paired=0,0x{AUTHENTICATION_FAILURE:02x}"]
    assert steps[-1]["result"] == OK


@pytest.mark.covers("core_pair", "CORE_EVENT_PAIRED")
def test_the_link_going_down_in_the_middle_of_a_pairing_ends_it_with_authentication_failure(core):
    steps = run(core, "pair=0", "auto", disconnection_complete(HANDLE))
    assert f"paired=0,0x{AUTHENTICATION_FAILURE:02x}" in steps[-1].events


@pytest.mark.covers("core_pair")
def test_pairing_with_a_link_that_does_not_exist_is_an_unknown_result(core):
    assert [step["result"] for step in run(core, "pair=3", "pair=7")] == [UNKNOWN, UNKNOWN]


@pytest.mark.covers("core_pair")
def test_pairing_while_a_pairing_is_under_way_is_busy(core):
    steps = run(core, "pair=0", "auto", "pair=0")
    assert steps[-1]["result"] == BUSY and steps[-1].sent == []


@pytest.mark.covers("core_pair")
def test_pairing_with_a_link_that_is_still_coming_up_is_unknown(core):
    steps = core(*secure(f"connect={E}", "auto", "pair=1"))
    assert steps[-1]["result"] == UNKNOWN


# Security levels through L2CAP

def connection_request_sent(identifier=1, psm=PSM, cid=FIRST_CID):
    """The Connection Request the core sends on link 0 for a channel it opens."""
    return sig_out(sig_connection_request(identifier, psm, cid))


@pytest.mark.covers("core_channel_open", "HCI_EVENT_ENCRYPTION_CHANGE")
@pytest.mark.parametrize("host", [True, False])
def test_the_level_none_never_raises_anything(core, host):
    steps = run(core, f"open=0,{PSM},{OFF}", host=host)
    assert steps[0].sent == [connection_request_sent()]


@pytest.mark.covers("core_channel_open")
def test_the_level_low_on_a_link_that_cannot_pair_simply_sends_the_connection_request_at_once(core):
    steps = run(core, f"open=0,{PSM},{LOW}", host=False)
    assert steps[0].sent == [connection_request_sent()]


@pytest.mark.covers("core_channel_open", "HCI_EVENT_REMOTE_HOST_FEATURES")
def test_the_level_low_on_a_simple_pairing_link_first_raises_security_and_waits_for_the_key_size(core):
    steps = run(core, f"open=0,{PSM},{LOW}", "auto", authentication_complete(HANDLE), "auto", encryption_change(HANDLE),
                "auto")
    assert steps[0].sent == [cmd(AUTHENTICATION_REQUESTED, struct.pack("<H", HANDLE))]
    assert steps[1].sent == [] and steps[3].sent == [] and steps[2].opcodes == [SET_CONNECTION_ENCRYPTION]
    assert steps[4].opcodes == [READ_ENCRYPTION_KEY_SIZE] and steps[4].sent == [cmd(READ_ENCRYPTION_KEY_SIZE, struct.pack("<H", HANDLE))]
    assert steps[5].sent == [connection_request_sent()]


@pytest.mark.covers("core_channel_open", "HCI_EVENT_REMOTE_HOST_FEATURES")
def test_a_remote_host_features_notification_with_the_simple_pairing_bit_makes_the_link_a_simple_pairing_one(core):
    steps = run(core, f"open=0,{PSM},{LOW}", host=False)
    later = run(core, remote_host_features(D, HOST_SSP), f"open=0,{PSM},{LOW}", host=False)
    assert steps[0].opcodes == [] and later[1].opcodes == [AUTHENTICATION_REQUESTED]


@pytest.mark.covers("core_channel_open", "HCI_EVENT_REMOTE_HOST_FEATURES")
def test_a_remote_host_features_notification_for_an_address_with_no_link_changes_nothing(core):
    steps = run(core, remote_host_features(E, HOST_SSP), f"open=0,{PSM},{LOW}", host=False)
    assert steps[1].sent == [connection_request_sent()]


@pytest.mark.covers("core_channel_open", "HCI_EVENT_IO_CAPABILITY_REQUEST", "core_set_agent")
@pytest.mark.parametrize("agent,requirements", [(False, GENERAL_BONDING), (True, GENERAL_BONDING | MITM)])
def test_the_level_medium_states_general_bonding_and_asks_for_protection_when_somebody_can_answer(
        core, agent, requirements):
    steps = run(core, f"open=0,{PSM},{MEDIUM}", "auto", link_key_request(D), "auto", io_capability_request(D), "auto",
                agent=agent)
    assert sent(steps)[-1:] == [cmd(IO_CAPABILITY_REQUEST_REPLY, address(D) + bytes([IO_DISPLAY_YES_NO if agent else IO_NONE, 0, requirements]))]


@pytest.mark.covers("core_channel_open", "HCI_EVENT_AUTHENTICATION_COMPLETE", "HCI_EVENT_ENCRYPTION_CHANGE")
@pytest.mark.parametrize("host", [True, False])
def test_the_level_medium_on_any_link_authenticates_and_encrypts_before_the_connection_request(core, host):
    steps = run(core, f"open=0,{PSM},{MEDIUM}", "auto", authentication_complete(HANDLE), "auto",
                encryption_change(HANDLE), "auto", host=host)
    assert opcodes(steps) == [AUTHENTICATION_REQUESTED, SET_CONNECTION_ENCRYPTION, READ_ENCRYPTION_KEY_SIZE]
    assert connection_request_sent() in steps[-1].sent and connection_request_sent() not in sent(steps[:-1])


@pytest.mark.covers("core_channel_open")
def test_a_level_that_cannot_be_raised_closes_the_channel_with_the_reason_security(core):
    steps = run(core, f"open=0,{PSM},{MEDIUM}", "auto", authentication_complete(HANDLE, PIN_OR_KEY_MISSING), "auto")
    assert steps[-2].events == [f"channel_closed=0,0x0{CLOSED_SECURITY}"] and steps[-2].sent == []


@pytest.mark.covers("core_channel_open", "HCI_EVENT_LINK_KEY_NOTIFICATION")
def test_the_level_high_with_a_just_works_key_closes_the_channel_though_every_step_succeeded(core):
    steps = run(core, f"open=0,{PSM},{HIGH}", "auto", *concluded(KEY_UNAUTHENTICATED))
    assert opcodes(steps) == [AUTHENTICATION_REQUESTED, SET_CONNECTION_ENCRYPTION, READ_ENCRYPTION_KEY_SIZE]
    assert events(steps)[-1] == f"channel_closed=0,0x0{CLOSED_SECURITY}"
    assert not any(connection_request_sent() == p for p in sent(steps))


@pytest.mark.covers("core_channel_open", "HCI_EVENT_LINK_KEY_NOTIFICATION")
def test_the_level_high_with_an_authenticated_key_opens_the_channel(core):
    steps = run(core, f"open=0,{PSM},{HIGH}", "auto", *concluded(KEY_AUTHENTICATED))
    assert steps[-1].sent == [connection_request_sent()] and "channel_closed" not in " ".join(events(steps))


@pytest.mark.covers("core_channel_open")
def test_a_link_that_is_encrypted_with_a_good_enough_key_opens_a_channel_at_once(core):
    steps = run(core, *just_works(), f"open=0,{PSM},{MEDIUM}", f"open=0,{PSM},{LOW}")
    assert steps[-2].sent == [connection_request_sent(1)] and steps[-1].sent == [connection_request_sent(2, cid=FIRST_CID + 1)]


@pytest.mark.covers("core_channel_open")
def test_an_unauthenticated_key_is_not_good_enough_for_the_high_level_which_pairs_anew(core):
    steps = run(core, *just_works(), f"open=0,{PSM},{HIGH}")
    assert steps[-1].opcodes == [AUTHENTICATION_REQUESTED]


@pytest.mark.covers("core_channel_open", "HCI_EVENT_AUTHENTICATION_COMPLETE")
def test_two_channels_that_wait_for_one_link_both_go_on_when_its_security_is_raised(core):
    steps = run(core, f"open=0,{PSM},{MEDIUM}", f"open=0,{PSM + 2},{MEDIUM}", "auto", authentication_complete(HANDLE),
                "auto", encryption_change(HANDLE), "auto")
    assert opcodes(steps).count(AUTHENTICATION_REQUESTED) == 1
    assert steps[-1].sent == [connection_request_sent(1), connection_request_sent(2, PSM + 2, FIRST_CID + 1)]


@pytest.mark.covers("core_listen", "HCI_EVENT_ENCRYPTION_CHANGE")
def test_an_incoming_channel_that_needs_security_is_answered_pending_and_then_with_success(core):
    request = sig_rx(sig_connection_request(0x21, PSM, 0x0140))
    steps = run(core, f"listen={PSM},{MEDIUM}", request, "auto", authentication_complete(HANDLE), "auto",
                encryption_change(HANDLE), "auto")
    pending = sig_out(sig_connection_response(0x21, FIRST_CID, 0x0140, CONNECTION_PENDING, STATUS_AUTHENTICATION_PENDING))
    assert pending in steps[1].sent and pending not in steps[-1].sent
    assert opcodes(steps) == [AUTHENTICATION_REQUESTED, SET_CONNECTION_ENCRYPTION, READ_ENCRYPTION_KEY_SIZE]
    assert sig_out(sig_connection_response(0x21, FIRST_CID, 0x0140, 0, 0)) in steps[-1].sent


@pytest.mark.covers("core_listen", "HCI_EVENT_AUTHENTICATION_COMPLETE")
def test_an_incoming_channel_whose_security_cannot_be_raised_gets_security_block(core):
    request = sig_rx(sig_connection_request(0x21, PSM, 0x0140))
    steps = run(core, f"listen={PSM},{MEDIUM}", request, "auto", authentication_complete(HANDLE, PIN_OR_KEY_MISSING),
                "auto")
    assert steps[-2].sent == [sig_out(sig_connection_response(0x21, 0, 0x0140, CONNECTION_SECURITY_BLOCK, 0))]
    assert steps[-2].events == [f"channel_closed=0,0x0{CLOSED_SECURITY}"]


@pytest.mark.covers("core_listen")
def test_an_incoming_channel_on_a_link_that_is_secure_enough_is_accepted_at_once(core):
    request = sig_rx(sig_connection_request(0x21, PSM, 0x0140))
    steps = run(core, *just_works(), f"listen={PSM},{MEDIUM}", request)
    assert sig_out(sig_connection_response(0x21, FIRST_CID, 0x0140, 0, 0)) in steps[-1].sent
