# SPDX-License-Identifier: MPL-2.0
"""The HID host's LE devices (hid/gatt.c, the LE block of hid/cache.c): HID over GATT Profile 1.2 as a Report
Host, on HID Service 1.1. LogicHid (tests/logic/hid.c) is the platform: it numbers the host's GATT requests and
the script answers them in order. The databases are laid out as HID Service 1.1's Appendix A lays one out
(hidgattsupport.Database), with the report maps of the BR/EDR tests: the USB HID specification's boot keyboard
and boot mouse (HID 1.11, B.1 and B.2) and a keyboard with a pointing stick and media keys that uses report
IDs."""
import pytest

from hidgattsupport import (ATTRIBUTE_NOT_FOUND, BLOCK_MAX, BOOT_KEYBOARD_INPUT, COMMAND, CONFIGURATION,
                            FEATURE_REPORT, FIRST_REQUEST, FLAG_CONNECTABLE, FLAG_LE, HID_CONTROL_POINT,
                            INPUT_REPORT, INVALID_HANDLE, LE_BLOCK_OVERHEAD, LE_ENTRY, LE_REPORTS_MAX,
                            NOTIFICATIONS_ON, NOTIFY, OUTPUT_REPORT, READ, REPORT_PROTOCOL, UNLIKELY_ERROR, WRITE,
                            WRITE_NOT_PERMITTED, Database, Report, answer, check_calls, discover, gatt_present,
                            le_block, led_call, own_uuid, ready_calls, requested, service_entry, stored, value)
from hidsupport import (APPLICATION, BOOT_KEYBOARD, BOOT_MOUSE, COLLECTION, COMBO, COMBO_CONSUMER, COMBO_KEYBOARD,
                        COMBO_MOUSE, DATA_VARIABLE, END_COLLECTION, GENERIC_DESKTOP, INPUT, KEY_A, KEY_B,
                        KEYBOARD, KEYBOARD_DEVICE, LEFT_SHIFT, LOGICAL_MAXIMUM, LOGICAL_MINIMUM, PLAY_PAUSE,
                        PSM_CONTROL, REPORT_COUNT, REPORT_SIZE, USAGE, USAGE_PAGE, block, by_device, incoming,
                        inputs, item, present, record, report, services)

pytestmark = pytest.mark.logic

SERVICES_CALL = "gatt 1 services 1 65535 1812"
SHIFT_A = bytes([0x02, 0, KEY_A, 0, 0, 0, 0, 0])      # a boot keyboard report: left Shift and A
RELEASES = [f"key 1 {KEY_A} up", f"key 1 {LEFT_SHIFT} up"]


def keyboard(**options) -> Database:
    """The boot keyboard: one Input Report, one Output Report (its lights), no report IDs."""
    return Database(BOOT_KEYBOARD, [Report(INPUT_REPORT), Report(OUTPUT_REPORT)], **options)


def mouse(**options) -> Database:
    """The boot mouse: one Input Report."""
    return Database(BOOT_MOUSE, [Report(INPUT_REPORT)], **options)


def combo(output: int | None = None) -> Database:
    """The combined keyboard: an Input Report for each of its three report IDs, and the keyboard's lights."""
    lights = Report(OUTPUT_REPORT, COMBO_KEYBOARD, properties=output)
    return Database(COMBO, [Report(INPUT_REPORT, COMBO_KEYBOARD), Report(INPUT_REPORT, COMBO_MOUSE),
                            Report(INPUT_REPORT, COMBO_CONSUMER), lights])


def state(step) -> dict[str, str]:
    return step.group("device")


def pending(step) -> int:
    """The GATT requests LogicHid's platform has not answered yet."""
    return int(step["pending"])


def failing(database: Database, index: int, failure: str) -> list[str]:
    """The steps of a discovery whose request @index is answered by @failure instead."""
    return discover(database)[:index + 1] + [failure]


def long_map(length: int) -> bytes:
    """A keyboard's report map of exactly @length octets: the boot keyboard's, with Usage Page items that change
    nothing before its end."""
    filler = length - len(BOOT_KEYBOARD)
    wide = item(USAGE_PAGE, KEYBOARD, 2) if filler % 2 else b""
    return BOOT_KEYBOARD[:-1] + item(USAGE_PAGE, KEYBOARD) * ((filler - len(wide)) // 2) + wide + BOOT_KEYBOARD[-1:]


# Discovery -------------------------------------------------------------------------------------------------------


@pytest.mark.covers("hid_host_gatt_present", "hid_host_gatt_done", "HidHostOps.gatt", "HidHostOps.subscribe",
                    "HidHostOps.store", "HID_HOST_NOTICE_READY")
def test_a_keyboard_is_discovered_one_request_at_a_time_in_the_order_of_the_profile(hid):
    # Handles: service 0x10; HID Information 0x11/0x12; Report Map 0x13/0x14; the Input Report 0x15/0x16 with its
    # configuration 0x17 and reference 0x18; the Output Report 0x19/0x1A with its reference 0x1B; Protocol Mode
    # 0x1C/0x1D.
    steps = hid(*discover(keyboard()))
    assert [step.calls for step in steps] == [
        [SERVICES_CALL], ["gatt 1 characteristics 16 29"], ["gatt 1 read 18"], ["gatt 1 descriptors 23 24"],
        ["gatt 1 read 24"], ["gatt 1 descriptors 27 27"], ["gatt 1 read 27"], ["gatt 1 write 23 0100"],
        ["gatt 1 read 20"], ["store 1 93", "gatt 1 command 29 01"],     # no request follows a command closely
        ["subscribe 1 16 29", "notify 1 ready", "gatt 1 command 26 00"]]
    assert all(pending(step) == 1 for step in steps)


@pytest.mark.covers("hid_host_gatt_done", "HidHostOps.store")
def test_the_block_kept_holds_the_service_its_reports_and_the_report_map(hid):
    steps = hid(*discover(keyboard()))
    expected = bytes.fromhex("02" "10" "00" "02" "0111" "0010" "001d" "003f"
                             "0016" "0017" "12" "00" "01"
                             "001a" "0000" "0e" "00" "02") + BOOT_KEYBOARD
    assert stored(steps).block[:-4] == expected and stored(steps).block == keyboard().block()


@pytest.mark.covers("hid_host_gatt_done", "hid_host_device")
def test_a_mouse_is_discovered_and_ready_and_is_sent_no_lights(hid):
    database = mouse()
    steps = hid(*discover(database), "device=0")
    assert requested(steps[:-2]) == [call for call, _ in database.requests()]
    assert steps[-2].calls == ready_calls(database, leds=None) and pending(steps[-2]) == 0
    assert state(steps[-1]) == {"found": "yes", "id": "1", "state": "running", "control": "0", "interrupt": "0",
                                "flags": str(FLAG_LE), "subclass": "0", "country": "0",
                                "parser_version": str(0x0111)}


@pytest.mark.covers("hid_host_gatt_done", "HidHostOps.gatt")
def test_every_input_report_has_its_notifications_switched_on_and_the_lights_go_without_the_report_id(hid):
    database = combo()
    steps = hid(*discover(database))
    writes = [call for step in steps for call in step.calls if " write " in call]
    assert writes == check_calls(database) and len(writes) == 3
    assert steps[-1].calls == ready_calls(database, leds="00")       # the report is 01 00: its ID goes
    assert stored(steps).block == database.block()


@pytest.mark.parametrize("information, parser, country, flags", [
    (bytes([0x01, 0x01, 0x21, 0x03]), 0x0101, 0x21, FLAG_LE | FLAG_CONNECTABLE),
    (bytes([0x11, 0x01, 0x00, 0x01]), 0x0111, 0, FLAG_LE),
    (bytes([0x11, 0x01, 0x09, 0xFC]), 0x0111, 9, FLAG_LE),
    (bytes([0x11, 0x01, 0x09]), 0x0100, 0, FLAG_LE),
    (None, 0x0100, 0, FLAG_LE)], ids=["normally-connectable", "remote-wake", "reserved-flags", "short", "none"])
@pytest.mark.covers("hid_host_gatt_done", "hid_host_device")
def test_hid_information_gives_the_hid_version_the_country_and_normally_connectable(hid, information, parser,
                                                                                   country, flags):
    database = mouse(information=information)
    steps = hid(*discover(database), "device=0")
    assert state(steps[-1])["parser_version"] == str(parser) and state(steps[-1])["country"] == str(country)
    assert state(steps[-1])["flags"] == str(flags) and state(steps[-1])["state"] == "running"
    assert stored(steps).block == database.block()


@pytest.mark.covers("hid_host_gatt_done")
def test_the_first_hid_service_of_several_is_the_one_whichever_comes_first_in_the_answer(hid):
    found = service_entry(0x40, 0x60) + service_entry(0x01, 0x05, 0x1800) + service_entry(0x10, 0x1D) + \
        service_entry(0x30, 0x2F)
    steps = hid(gatt_present(1), answer(found))
    assert steps[1].calls == ["gatt 1 characteristics 16 29"]


@pytest.mark.parametrize("properties, call", [(READ | COMMAND, "gatt 1 command 26 01"),
                                              (READ | WRITE, "gatt 1 write 26 01"),
                                              (READ | COMMAND | WRITE, "gatt 1 command 26 01"),
                                              (READ, None), (None, None)],
                         ids=["write-without-response", "write", "both", "read-only", "absent"])
@pytest.mark.covers("hid_host_gatt_done")
def test_protocol_mode_is_set_to_report_protocol_by_the_write_its_properties_allow(hid, properties, call):
    database = mouse(protocol=properties)
    made = requested(hid(*discover(database))[:-1])
    assert [entry for entry in made if entry.endswith(f" {REPORT_PROTOCOL}")] == ([call] if call else [])
    assert made == [request for request, _ in database.requests()]
    assert not call or made[-1] == call                 # the last request of the discovery


@pytest.mark.covers("hid_host_gatt_done")
def test_reports_without_a_reference_feature_reports_and_input_reports_that_cannot_notify_are_handled_apart(hid):
    reports = [Report(INPUT_REPORT, reference=False), Report(FEATURE_REPORT, 5), Report(INPUT_REPORT, 1),
               Report(INPUT_REPORT, 2, configuration=False), Report(INPUT_REPORT, 3, properties=READ)]
    database = Database(COMBO, reports)
    steps = hid(*discover(database))
    made = requested(steps[:-1])
    assert made == [request for request, _ in database.requests()]
    assert [call for call in made if " write " in call] == [f"gatt 1 write {reports[2].ccc} {NOTIFICATIONS_ON}"]
    assert f"gatt 1 descriptors {reports[0].ccc} {reports[0].ccc}" in made and reports[0].ref == 0
    assert f"gatt 1 read {reports[1].ref}" in made
    assert database.used == reports[2:] and stored(steps).block == database.block()


@pytest.mark.covers("hid_host_gatt_done")
def test_characteristics_the_host_does_not_use_are_passed_over(hid):
    database = Database(BOOT_KEYBOARD, [Report(INPUT_REPORT)],
                        extra=((BOOT_KEYBOARD_INPUT, READ | NOTIFY, [CONFIGURATION]), (HID_CONTROL_POINT, COMMAND, []),
                               (own_uuid(0x2A4D), READ | NOTIFY, [CONFIGURATION])))
    steps = hid(*discover(database))
    assert requested(steps[:-1]) == [request for request, _ in database.requests()]
    assert steps[-1].calls == ready_calls(database, leds=None)


@pytest.mark.covers("hid_host_gatt_done")
def test_a_search_answered_with_attribute_not_found_found_nothing(hid):
    database = keyboard()
    steps = hid(*discover(database)[:4], f"answer_error={ATTRIBUTE_NOT_FOUND}")
    assert steps[3].calls == ["gatt 1 descriptors 23 24"]
    assert steps[4].calls == ["gatt 1 descriptors 27 27"]          # the Input Report has no reference: it is not used


@pytest.mark.covers("hid_host_gatt_value")
def test_a_report_map_without_report_ids_takes_every_report_as_id_0_whatever_its_reference_says(hid):
    database = Database(BOOT_KEYBOARD, [Report(INPUT_REPORT, 7)])
    steps = hid(*discover(database), value(1, database.input().value, SHIFT_A))
    assert steps[-1].calls == [f"key 1 {LEFT_SHIFT} down", f"key 1 {KEY_A} down"]


# What cannot be used ---------------------------------------------------------------------------------------------


@pytest.mark.parametrize("found", ["answer", f"answer_error={ATTRIBUTE_NOT_FOUND}",
                                   answer(service_entry(0x10, 0x1D, 0x180F)), answer(service_entry(0x10, 0x0F)),
                                   answer(service_entry(0, 0x0F))],
                         ids=["none", "not-found", "battery-only", "empty-range", "handle-0"])
@pytest.mark.covers("hid_host_gatt_done", "HID_HOST_NOTICE_REFUSED")
def test_a_device_without_a_usable_hid_service_is_refused_until_it_is_gone(hid, found):
    steps = hid(gatt_present(1), found, "device=0", gatt_present(1), "gone=1", gatt_present(1))
    assert steps[1].calls == ["notify 1 refused"] and pending(steps[1]) == 0
    assert state(steps[2])["state"] == "refused"
    assert steps[3].calls == [] and steps[4].calls == [] and steps[4].devices == 0
    assert steps[5].calls == [SERVICES_CALL]


@pytest.mark.parametrize("found", ["answer", f"answer_error={ATTRIBUTE_NOT_FOUND}", "no-map"])
@pytest.mark.covers("hid_host_gatt_done", "HID_HOST_NOTICE_REFUSED")
def test_a_hid_service_without_a_report_map_is_refused(hid, found):
    database = Database(None, [Report(INPUT_REPORT)])
    steps = hid(*discover(database)[:2], found if found != "no-map" else discover(database)[2])
    assert steps[2].calls == ["notify 1 refused"]


@pytest.mark.covers("hid_host_gatt_done", "HID_HOST_NOTICE_REFUSED")
def test_more_report_characteristics_than_the_host_keeps_refuse_the_device_and_as_many_do_not(hid):
    most = Database(BOOT_KEYBOARD, [Report(INPUT_REPORT, number) for number in range(LE_REPORTS_MAX)])
    over = Database(BOOT_KEYBOARD, [Report(INPUT_REPORT, number) for number in range(LE_REPORTS_MAX + 1)])
    assert hid(*discover(most)[:3])[2].calls == [most.requests()[2][0]]
    assert hid(*discover(over)[:3])[2].calls == ["notify 1 refused"]


@pytest.mark.covers("hid_host_gatt_done", "HID_HOST_NOTICE_REFUSED")
def test_the_longest_report_map_that_fits_the_block_with_the_reports_is_taken_and_a_longer_one_refused(hid):
    room = BLOCK_MAX - LE_BLOCK_OVERHEAD - 2 * LE_ENTRY
    fits, over = keyboard(), keyboard()
    fits.report_map, over.report_map = long_map(room), long_map(room + 1)
    steps = hid(*discover(fits))
    taken = stored(steps)
    assert taken.calls[0] == f"store 1 {BLOCK_MAX}" and "notify 1 ready" in steps[-1].calls
    assert len(taken.block) == BLOCK_MAX and taken.block == fits.block()
    assert hid(*discover(over)[:-1])[-1].calls == ["notify 1 refused"]


@pytest.mark.parametrize("report_map", [
    b"", item(USAGE_PAGE, GENERIC_DESKTOP) + item(USAGE, KEYBOARD_DEVICE) + item(COLLECTION, APPLICATION),
    bytes([0x05]),
    item(USAGE_PAGE, GENERIC_DESKTOP) + item(USAGE, KEYBOARD_DEVICE) + item(COLLECTION, APPLICATION)
    + item(USAGE_PAGE, KEYBOARD) + item(LOGICAL_MINIMUM, 0) + item(LOGICAL_MAXIMUM, 1) + item(REPORT_SIZE, 1)
    + item(REPORT_COUNT, 1) + (item(USAGE, KEY_A) + item(INPUT, DATA_VARIABLE)) * 65 + item(END_COLLECTION)],
    ids=["empty", "collection-open", "truncated", "65-fields"])
@pytest.mark.covers("hid_host_gatt_done", "HID_HOST_NOTICE_REFUSED")
def test_a_report_map_that_is_empty_does_not_parse_or_needs_more_than_the_hosts_tables_is_refused(hid, report_map):
    database = keyboard()
    database.report_map = report_map
    steps = hid(*discover(database)[:-1], "device=0")      # refused at the map: Protocol Mode is not written
    assert steps[-2].calls == ["notify 1 refused"] and state(steps[-1])["state"] == "refused"


@pytest.mark.parametrize("failure", [f"answer_error={UNLIKELY_ERROR}", "answer_failed"], ids=["error", "failed"])
@pytest.mark.parametrize("index", range(10))
@pytest.mark.covers("hid_host_gatt_done", "HID_HOST_NOTICE_REFUSED")
def test_a_request_that_fails_at_any_step_of_the_discovery_refuses_the_device(hid, index, failure):
    database = keyboard()
    assert len(database.requests()) == 10
    steps = hid(*failing(database, index, failure), "device=0", "gone=1")
    assert steps[-3].calls == ["notify 1 refused"] and pending(steps[-3]) == 0
    assert state(steps[-2])["state"] == "refused" and steps[-1].devices == 0


@pytest.mark.parametrize("index", range(10))
@pytest.mark.covers("HidHostOps.gatt", "HID_HOST_NOTICE_REFUSED")
def test_a_request_the_platform_cannot_make_at_any_step_refuses_the_device(hid, index):
    database = keyboard()
    script = discover(database)
    steps = hid(*script[:index], "no_gatt=1", script[index])
    assert steps[-1].calls[-2:] == [database.requests()[index][0] + " none", "notify 1 refused"]


@pytest.mark.parametrize("index", range(10))
@pytest.mark.covers("hid_host_gatt_done", "hid_host_gone")
def test_a_link_lost_at_any_step_of_the_discovery_forgets_the_device_and_it_starts_again_when_it_is_back(hid, index):
    steps = hid(*failing(keyboard(), index, "answer_lost"), "gone=1", gatt_present(1))
    assert steps[-3].calls == [] and steps[-3].devices == 0 and pending(steps[-3]) == 0
    assert steps[-2].calls == [] and steps[-1].calls == [SERVICES_CALL]


@pytest.mark.parametrize("index", range(10))
@pytest.mark.covers("hid_host_gone", "hid_host_gatt_done")
def test_a_device_gone_at_any_step_of_the_discovery_is_forgotten_and_the_late_answer_ignored(hid, index):
    database = keyboard()
    script = discover(database)
    steps = hid(*script[:index + 1], "gone=1", script[index + 1])
    assert steps[-2].calls == [] and steps[-2].devices == 0
    assert steps[-1].calls == [] and steps[-1].devices == 0


@pytest.mark.covers("hid_host_gatt_present", "HID_HOST_NOTICE_REFUSED")
def test_a_ninth_device_is_refused(hid):
    steps = hid(*(gatt_present(device) for device in range(1, 10)))
    assert steps[7].devices == 8 and steps[7].calls == ["gatt 8 services 1 65535 1812"]
    assert steps[8].calls == ["notify 9 refused"] and steps[8].devices == 8


# Input -----------------------------------------------------------------------------------------------------------


def keys(*usages: int, modifiers: int = 0) -> bytes:
    """A boot keyboard's report: the modifier byte, the reserved byte, six keys."""
    return bytes([modifiers, 0, *usages, *[0] * (6 - len(usages))])


@pytest.mark.covers("hid_host_gatt_value", "HidHostOps.key")
def test_a_keyboards_notifications_give_the_events_its_reports_give_over_channels(hid):
    database = keyboard()
    payloads = [keys(KEY_A, modifiers=0x02), keys(KEY_A, KEY_B), keys(KEY_B), keys()]
    le = hid(*discover(database), *(value(1, database.input().value, payload) for payload in payloads))
    classic = hid(*by_device(BOOT_KEYBOARD), *(report(8, payload) for payload in payloads))
    assert inputs(le[-4:]) == inputs(classic[-4:])
    assert inputs(le[-4:])[:2] == [f"key 1 {LEFT_SHIFT} down", f"key 1 {KEY_A} down"]


@pytest.mark.covers("hid_host_gatt_value", "HidHostOps.buttons", "HidHostOps.motion")
def test_a_mouses_notifications_give_the_events_its_reports_give_over_channels(hid):
    database = mouse()
    payloads = [bytes([0x01, 5, 0xFB]), bytes([0x03, 0, 0]), bytes([0x00, 0x81, 0x7F])]
    le = hid(*discover(database), *(value(1, database.input().value, payload) for payload in payloads))
    classic = hid(*by_device(BOOT_MOUSE), *(report(8, payload) for payload in payloads))
    assert inputs(le[-3:]) == inputs(classic[-3:])
    assert inputs(le[-3:])[:2] == ["buttons 1 1", "motion 1 5 -5 0 0"]


@pytest.mark.covers("hid_host_gatt_value", "HidHostOps.consumer", "HidHostOps.motion")
def test_reports_with_ids_are_told_apart_by_their_characteristic_and_give_the_events_they_give_over_channels(hid):
    database = combo()
    sent = [(COMBO_KEYBOARD, bytes([0x02, 0, KEY_A, 0, 0, 0, 0, 0])),
            (COMBO_MOUSE, bytes([0x01]) + (300).to_bytes(2, "little", signed=True)
             + (-2).to_bytes(2, "little", signed=True) + bytes([1, 0xFF])),
            (COMBO_CONSUMER, PLAY_PAUSE.to_bytes(2, "little") + bytes(2)),
            (COMBO_KEYBOARD, bytes(8)), (COMBO_MOUSE, bytes(7)), (COMBO_CONSUMER, bytes(4))]
    handles = {number: database.input(number - 1).value for number in (COMBO_KEYBOARD, COMBO_MOUSE, COMBO_CONSUMER)}
    le = hid(*discover(database), *(value(1, handles[number], payload) for number, payload in sent))
    classic = hid(*by_device(COMBO), *(report(8, bytes([number]) + payload) for number, payload in sent))
    assert inputs(le[-6:]) == inputs(classic[-6:])
    assert f"consumer 1 {PLAY_PAUSE} down" in inputs(le[-6:]) and "motion 1 300 -2 1 -1" in inputs(le[-6:])


@pytest.mark.covers("hid_host_gatt_value")
def test_notifications_of_attributes_that_are_no_input_report_and_of_unknown_devices_are_ignored(hid):
    database = keyboard()
    handles = [database.output().value, database.map_handle, database.input().ccc, database.first, database.last,
               0x0100, 0]
    stranger = value(2, database.input().value, SHIFT_A)
    steps = hid(*discover(database), *(value(1, handle, SHIFT_A) for handle in handles), stranger)
    assert [step.calls for step in steps[-len(handles) - 1:]] == [[]] * (len(handles) + 1)


@pytest.mark.parametrize("index", range(10))
@pytest.mark.covers("hid_host_gatt_value")
def test_notifications_before_the_device_is_ready_are_dropped(hid, index):
    database = keyboard()
    steps = hid(*discover(database)[:index + 1], value(1, database.input().value, SHIFT_A))
    assert steps[-1].calls == []


@pytest.mark.covers("hid_host_gatt_value")
def test_an_empty_notification_and_one_of_an_id_the_map_does_not_have_say_nothing(hid):
    database = Database(COMBO, [Report(INPUT_REPORT, 9), Report(INPUT_REPORT, COMBO_KEYBOARD)])
    steps = hid(*discover(database), value(1, database.input(0).value, keys(KEY_A)),
                value(1, database.input(1).value, b""), value(1, database.input(1).value, keys(KEY_A)))
    assert steps[-3].calls == [] and steps[-2].calls == [] and steps[-1].calls == [f"key 1 {KEY_A} down"]


# The lights ------------------------------------------------------------------------------------------------------


@pytest.mark.covers("hid_host_leds", "HidHostOps.gatt")
def test_the_lights_go_to_the_output_report_without_response_when_they_change(hid):
    database = keyboard()
    script = discover(database)
    ready = len(script)
    steps = hid("leds=1", *script, "answer", "leds=3", "answer", "leds=3", "leds=0")
    assert steps[ready].calls[-1] == led_call(database, "01")
    assert steps[ready + 1].calls == [] and pending(steps[ready + 1]) == 0
    assert steps[ready + 2].calls == [led_call(database, "03")]
    assert steps[ready + 3].calls == [] and steps[ready + 4].calls == []        # the lights did not change
    assert steps[ready + 5].calls == [led_call(database, "00")]


@pytest.mark.covers("hid_host_leds")
def test_lights_that_change_while_a_write_is_under_way_follow_it_with_the_lights_wanted_then(hid):
    database = keyboard()
    steps = hid(*discover(database), "leds=1", "leds=3", "answer", "answer")
    assert steps[-4].calls == [] and steps[-3].calls == []
    assert steps[-2].calls == [led_call(database, "03")] and steps[-1].calls == []


@pytest.mark.parametrize("properties, call", [(READ | WRITE, "gatt 1 write 26 00"),
                                              (READ | WRITE | COMMAND, "gatt 1 command 26 00"),
                                              (READ, None)], ids=["write", "both", "read-only"])
@pytest.mark.covers("hid_host_leds", "HidHostOps.gatt")
def test_the_lights_are_written_as_the_output_reports_properties_allow(hid, properties, call):
    database = Database(BOOT_KEYBOARD, [Report(INPUT_REPORT), Report(OUTPUT_REPORT, properties=properties)])
    steps = hid(*discover(database), *(["answer"] if call else []), "leds=2")
    assert steps[len(database.requests())].calls[2:] == ([call] if call else [])
    assert steps[-1].calls == ([call[:-2] + "02"] if call else [])


@pytest.mark.covers("hid_host_leds")
def test_the_lights_of_a_map_with_report_ids_go_without_the_id(hid):
    database = combo(output=READ | WRITE)
    steps = hid(*discover(database), "answer", "leds=2")
    assert steps[-1].calls == [f"gatt 1 write {database.output().value} 02"]


@pytest.mark.parametrize("failure", [f"answer_error={WRITE_NOT_PERMITTED}", "answer_failed"], ids=["error", "failed"])
@pytest.mark.covers("hid_host_leds", "hid_host_gatt_done")
def test_a_failed_write_of_the_lights_of_a_device_discovered_in_this_connection_is_passed_over(hid, failure):
    database = keyboard()
    steps = hid(*discover(database), failure, "leds=1", "device=0")
    assert steps[-3].calls == [] and steps[-2].calls == [led_call(database, "01")]
    assert state(steps[-1])["state"] == "running"


@pytest.mark.covers("hid_host_leds")
def test_lights_set_while_a_device_is_discovered_go_out_when_it_is_ready(hid):
    database = keyboard()
    steps = hid(*discover(database)[:5], "leds=4", *discover(database)[5:])
    assert steps[5].calls == [] and steps[-1].calls[-1] == led_call(database, "04")


# The block -------------------------------------------------------------------------------------------------------


@pytest.mark.covers("hid_host_gatt_present", "HidHostOps.subscribe", "HID_HOST_NOTICE_READY")
def test_a_keyboard_known_from_its_block_is_ready_at_once_and_its_lights_follow_its_notifications_switched_on(hid):
    # The lights are a write without an answer: a request close behind one was seen refused by a keyboard.
    database = keyboard()
    steps = hid("leds=2", gatt_present(1, database.block()), value(1, database.input().value, SHIFT_A), "answer",
                "answer", "device=0")
    assert steps[1].calls == ["subscribe 1 16 29", "notify 1 ready"] + check_calls(database)
    assert steps[2].calls == [f"key 1 {LEFT_SHIFT} down", f"key 1 {KEY_A} down"]
    assert steps[3].calls == [led_call(database, "02")] and steps[4].calls == [] and pending(steps[4]) == 0
    assert state(steps[5])["state"] == "running" and state(steps[5])["parser_version"] == str(0x0111)


@pytest.mark.covers("hid_host_gatt_present", "hid_host_gatt_done")
def test_a_combined_keyboard_known_from_its_block_has_each_input_reports_notifications_switched_on_in_turn(hid):
    database = combo()
    steps = hid(gatt_present(1, database.block()), "answer", "answer", "answer", "answer")
    assert steps[0].calls == [f"subscribe 1 {database.first} {database.last}", "notify 1 ready",
                              check_calls(database)[0]]
    assert [step.calls for step in steps[1:]] == [[call] for call in check_calls(database)[1:]] + \
        [[led_call(database, "00")], []]
    assert pending(steps[-1]) == 0


@pytest.mark.covers("hid_host_gatt_done")
def test_a_check_that_fails_without_an_error_answer_is_passed_over(hid):
    database = combo()
    steps = hid(gatt_present(1, database.block()), "answer_failed", "answer_failed", "answer_failed", "answer")
    assert [step.calls for step in steps] == [steps[0].calls[:2] + [check_calls(database)[0]]] + \
        [[call] for call in check_calls(database)[1:]] + [[led_call(database, "00")], []]


@pytest.mark.covers("hid_host_gatt_present")
def test_a_mouse_known_from_its_block_switches_its_notifications_on_at_once(hid):
    database = mouse()
    steps = hid(gatt_present(1, database.block()))
    assert steps[0].calls == [f"subscribe 1 {database.first} {database.last}", "notify 1 ready"] + \
        check_calls(database)


def damaged(database: Database) -> dict[str, bytes]:
    """Blocks that are not the host's to use, each with a reason."""
    good = database.block()
    entries = [(r.value, r.ccc, r.properties, r.id, r.kind) for r in database.used]
    common = {"first": database.first, "last": database.last}
    return {
        "br-edr-block": block(BOOT_KEYBOARD),
        "version-3": le_block(BOOT_KEYBOARD, entries, version=3, **common),
        "checksum": good[:-1] + bytes([good[-1] ^ 1]),
        "octet-changed": good[:20] + bytes([good[20] ^ 0x40]) + good[21:],
        "cut-short": good[:-5] + good[-4:],
        "count-wrong": le_block(BOOT_KEYBOARD, entries, count=3, **common),
        "map-length-wrong": le_block(BOOT_KEYBOARD, entries, map_length=10, **common),
        "too-many-reports": le_block(BOOT_KEYBOARD, entries * 17, **common),
        "no-map": le_block(b"", entries, **common),
        "header-only": good[:15],
        "outside-the-service": le_block(BOOT_KEYBOARD, [(0x40, 0, 0x12, 0, 1)], **common),
        "configuration-outside": le_block(BOOT_KEYBOARD, [(0x16, 0x50, 0x12, 0, 1)], **common),
        "service-declaration": le_block(BOOT_KEYBOARD, [(0x10, 0, 0x12, 0, 1)], **common),
        "feature-report": le_block(BOOT_KEYBOARD, [(0x16, 0, 0x0A, 0, 3)], **common),
        "service-backwards": le_block(BOOT_KEYBOARD, entries, first=0x20, last=0x10),
        "service-at-0": le_block(BOOT_KEYBOARD, [], first=0, last=0x10),
    }


@pytest.mark.parametrize("name", list(damaged(keyboard())))
@pytest.mark.covers("hid_host_gatt_present")
def test_a_block_that_is_not_sound_is_no_block_and_the_device_is_discovered(hid, name):
    steps = hid(gatt_present(1, damaged(keyboard())[name]))
    assert steps[0].calls == [SERVICES_CALL]


@pytest.mark.covers("hid_host_gatt_present", "HidHostOps.store")
def test_a_sound_block_whose_report_map_does_not_parse_is_removed_and_the_device_discovered(hid):
    database = keyboard()
    broken = item(USAGE_PAGE, GENERIC_DESKTOP) + item(USAGE, KEYBOARD_DEVICE) + item(COLLECTION, APPLICATION)
    kept = le_block(broken, [(r.value, r.ccc, r.properties, r.id, r.kind) for r in database.used],
                    first=database.first, last=database.last)
    steps = hid(gatt_present(1, kept), *discover(database)[1:])
    assert steps[0].calls == ["store 1 0", SERVICES_CALL]
    assert steps[-1].calls == ready_calls(database) and stored(steps).block == database.block()


@pytest.mark.covers("hid_host_gatt_present", "HidHostOps.store")
def test_the_block_the_host_stored_starts_the_device_as_its_discovery_did(hid):
    database = combo()
    kept = stored(hid(*discover(database))).block
    steps = hid(gatt_present(1, kept), value(1, database.input(2).value, PLAY_PAUSE.to_bytes(2, "little") + bytes(2)))
    assert steps[0].calls[:2] == [f"subscribe 1 {database.first} {database.last}", "notify 1 ready"]
    assert steps[1].calls == [f"consumer 1 {PLAY_PAUSE} down"]


@pytest.mark.parametrize("answered", ["lights", "check"])
@pytest.mark.covers("hid_host_gatt_done", "HID_HOST_NOTICE_ENDED", "HidHostOps.store")
def test_an_error_answer_to_a_device_known_from_its_block_removes_the_block_and_discovers_it_again(hid, answered):
    database = keyboard()
    before = ["answer"] if answered == "lights" else []       # the check is asked first
    steps = hid(gatt_present(1, database.block()), value(1, database.input().value, SHIFT_A), *before,
                f"answer_error={INVALID_HANDLE}", *discover(database)[1:], "device=0")
    failed = steps[2 + len(before)]
    assert failed.calls == RELEASES + ["notify 1 ended", "store 1 0", SERVICES_CALL]
    assert steps[-2].calls == ready_calls(database) and stored(steps).block == database.block()
    assert state(steps[-1])["state"] == "running"


@pytest.mark.covers("hid_host_gatt_done", "HID_HOST_NOTICE_REFUSED")
def test_after_the_block_proved_stale_the_device_is_discovered_once_and_a_failure_then_refuses_it(hid):
    database = keyboard()
    steps = hid(gatt_present(1, database.block()), "answer", f"answer_error={INVALID_HANDLE}",
                f"answer_error={UNLIKELY_ERROR}", "device=0")
    assert steps[2].calls == ["notify 1 ended", "store 1 0", SERVICES_CALL]
    assert steps[3].calls == ["subscribe 1 0 0", "notify 1 refused"] and state(steps[4])["state"] == "refused"


@pytest.mark.covers("hid_host_gatt_done")
def test_an_error_answer_after_the_device_was_discovered_again_is_passed_over(hid):
    database = keyboard()
    steps = hid(gatt_present(1, database.block()), f"answer_error={INVALID_HANDLE}", *discover(database)[1:],
                f"answer_error={INVALID_HANDLE}", "leds=1", "device=0")
    assert steps[-4].calls[-1] == led_call(database, "00")
    assert steps[-3].calls == [] and steps[-2].calls == [led_call(database, "01")]
    assert state(steps[-1])["state"] == "running"


@pytest.mark.covers("hid_host_gatt_done")
def test_a_request_that_ends_with_the_link_lost_while_the_device_runs_is_the_device_gone(hid):
    database = keyboard()
    steps = hid(*discover(database), value(1, database.input().value, SHIFT_A), "answer_lost",
                value(1, database.input().value, SHIFT_A))
    assert steps[-2].calls == RELEASES + ["notify 1 ended", "subscribe 1 0 0"] and steps[-2].devices == 0
    assert steps[-1].calls == []


# The end of a device ---------------------------------------------------------------------------------------------


@pytest.mark.covers("hid_host_gone", "HID_HOST_NOTICE_ENDED", "HidHostOps.subscribe")
def test_a_device_that_is_gone_has_everything_released_and_its_notifications_let_go(hid):
    database = keyboard()
    steps = hid(*discover(database), value(1, database.input().value, SHIFT_A), "gone=1", "answer",
                value(1, database.input().value, SHIFT_A))
    assert steps[-3].calls == RELEASES + ["notify 1 ended", "subscribe 1 0 0"] and steps[-3].devices == 0
    assert steps[-2].calls == [] and steps[-1].calls == []


@pytest.mark.covers("hid_host_stop")
def test_stopping_lets_every_le_device_go_and_forgets_it(hid):
    database = keyboard()
    steps = hid(*discover(database), value(1, database.input().value, SHIFT_A), gatt_present(2), "stop",
                gatt_present(1))
    assert steps[-2].calls == RELEASES + ["notify 1 ended", "subscribe 1 0 0"] and steps[-2].devices == 0
    assert steps[-1].calls == [SERVICES_CALL]


@pytest.mark.covers("hid_host_unplug")
def test_removing_an_le_device_lets_it_go_without_a_message(hid):
    database = keyboard()
    steps = hid(*discover(database), value(1, database.input().value, SHIFT_A), "unplug=1", "unplug=1")
    assert steps[-2].calls == RELEASES + ["notify 1 ended", "subscribe 1 0 0"] and steps[-2].devices == 0
    assert steps[-1].calls == []


@pytest.mark.covers("hid_host_gatt_done")
def test_an_answer_to_a_request_the_host_did_not_make_or_no_longer_waits_for_is_ignored(hid):
    database = mouse()
    script = discover(database)
    steps = hid(script[0], f"gatt_done={FIRST_REQUEST + 50},0,0:00", f"gatt_done={FIRST_REQUEST - 1},1,1",
                "gatt_done=0,0,0", *script[1:], f"gatt_done={FIRST_REQUEST},0,0:{database.services().hex()}",
                "device=0")
    assert [step.calls for step in steps[1:4]] == [[], [], []]
    assert steps[-2].calls == [] and state(steps[-1])["state"] == "running"


@pytest.mark.covers("hid_host_present", "hid_host_services", "hid_host_channel_incoming", "hid_host_gatt_present")
def test_an_le_device_is_given_no_channels_and_no_service_record_and_is_not_told_twice(hid):
    database = keyboard()
    steps = hid(*discover(database)[:3], incoming(1, PSM_CONTROL, 7), services(1, record(BOOT_KEYBOARD)),
                present(1, block(BOOT_KEYBOARD)), gatt_present(1, database.block()), "device=0")
    assert steps[3].calls == ["close 7"]
    assert steps[4].calls == [] and steps[5].calls == [] and steps[6].calls == []
    assert state(steps[7])["state"] == "query" and state(steps[7])["flags"] == str(FLAG_LE)


@pytest.mark.covers("hid_host_gatt_present")
def test_a_bredr_device_is_not_taken_for_an_le_one(hid):
    steps = hid(*by_device(BOOT_KEYBOARD), gatt_present(1, keyboard().block()), "device=0")
    assert steps[3].calls == [] and state(steps[4])["flags"] != str(FLAG_LE) and state(steps[4])["control"] == "7"


@pytest.mark.covers("hid_host_device", "hid_host_wait")
def test_an_le_device_times_nothing_and_is_queried_until_it_is_ready(hid):
    database = keyboard()
    script = discover(database)
    steps = hid(script[0], "device=0", "tick=600000", *script[1:], "device=0")
    assert state(steps[1])["state"] == "query" and steps[1].wait == 0xFFFFFFFF
    assert steps[2].calls == [] and state(steps[-1])["state"] == "running"
