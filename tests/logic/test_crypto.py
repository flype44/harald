# SPDX-License-Identifier: MPL-2.0
"""The Security Manager's arithmetic (core/aes.c, core/smp_crypto.c) through LogicCrypto (tests/logic/crypto.c). The
vectors are the standards' own: FIPS-197 Appendix B and C.1 for the cipher, and the worked examples of Core
Specification 7.0 Volume 3 Part H sections 2.2.3 (c1), 2.2.4 (s1) and Appendix D.7 (ah). The specification writes its
values most significant octet first; the program takes and gives them in wire order, least significant first, so
wire() turns the one into the other."""
import pytest

pytestmark = pytest.mark.logic


def wire(most_significant_first: str) -> str:
    """A value written most significant octet first, as the specification writes it, in wire order."""
    return bytes.fromhex(most_significant_first.replace(" ", ""))[::-1].hex()


# FIPS-197 Appendix B and Appendix C.1: key, plaintext, ciphertext, in the standard's byte order.
FIPS_B = ("2b7e151628aed2a6abf7158809cf4f3c", "3243f6a8885a308d313198a2e0370734", "3925841d02dc09fbdc118597196a0b32")
FIPS_C1 = ("000102030405060708090a0b0c0d0e0f", "00112233445566778899aabbccddeeff", "69c4e0d86a7b0430d8cdb78070b4c55a")

ZERO_KEY = "00000000000000000000000000000000"


@pytest.mark.covers("security functions")
def test_aes_encrypts_the_block_of_fips_197_appendix_b(crypto):
    key, plain, cipher = FIPS_B
    assert crypto(f"aes={key},{plain}")[0]["result"] == cipher


@pytest.mark.covers("security functions")
def test_aes_encrypts_the_block_of_fips_197_appendix_c_1(crypto):
    key, plain, cipher = FIPS_C1
    assert crypto(f"aes={key},{plain}")[0]["result"] == cipher


@pytest.mark.covers("security functions")
def test_e_takes_and_gives_octets_least_significant_first(crypto):
    key, plain, cipher = FIPS_C1
    steps = crypto(f"e={wire(key)},{wire(plain)}")
    assert steps[0]["result"] == wire(cipher)


@pytest.mark.covers("security functions")
def test_c1_gives_the_confirm_value_of_the_specification_example(crypto):
    # Volume 3 Part H 2.2.3: preq 0x07071000000101, pres 0x05000800000302, iat 1, rat 0.
    steps = crypto("c1=" + ",".join([
        wire(ZERO_KEY), wire("5783D52156AD6F0E6388274EC6702EE0"), wire("07071000000101"), wire("05000800000302"),
        "1", wire("A1A2A3A4A5A6"), "0", wire("B1B2B3B4B5B6")]))
    assert steps[0]["result"] == wire("1E1E3FEF878988EAD2A74DC5BEF13B86")


@pytest.mark.covers("security functions")
def test_c1_takes_the_pairing_pdus_as_they_are_sent_with_the_opcode_first(crypto):
    # The example's 56-bit preq is the Pairing Request 01 01 00 00 10 07 07 on the air (opcode 1, IO capability 1,
    # no OOB, no authentication, maximum key size 16, both key distributions 7); the response is opcode 2 likewise.
    request = bytes.fromhex("01010000100707")
    response = bytes.fromhex("02030000080005")
    assert request == bytes.fromhex(wire("07071000000101"))
    assert response == bytes.fromhex(wire("05000800000302"))
    steps = crypto("c1=" + ",".join([
        ZERO_KEY, wire("5783D52156AD6F0E6388274EC6702EE0"), request.hex(), response.hex(),
        "1", wire("A1A2A3A4A5A6"), "0", wire("B1B2B3B4B5B6")]))
    assert steps[0]["result"] == wire("1E1E3FEF878988EAD2A74DC5BEF13B86")


@pytest.mark.covers("security functions")
def test_s1_gives_the_key_of_the_specification_example(crypto):
    # Volume 3 Part H 2.2.4: r1 and r2 as the example gives them, of which the low 64 bits are used.
    steps = crypto("s1=" + ",".join([wire(ZERO_KEY), wire("000F0E0D0C0B0A091122334455667788"),
                                     wire("010203040506070899AABBCCDDEEFF00")]))
    assert steps[0]["result"] == wire("9a1fe1f0e8b0f49b5b4216ae796da062")


@pytest.mark.covers("security functions")
def test_ah_gives_the_hash_of_the_specification_sample_data(crypto):
    # Volume 3 Part H Appendix D.7: prand 0x708194, ah 0x0dfbaa.
    steps = crypto(f"ah={wire('ec0234a357c8ad05341010a60a397d9b')},{wire('708194')}")
    assert steps[0]["result"] == wire("0dfbaa")
