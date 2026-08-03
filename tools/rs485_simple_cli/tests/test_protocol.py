import pytest

from rs485_simple_adapter_cli import protocol


def test_target_reg_and_measured_reg():
    assert protocol.target_reg(0) == 0
    assert protocol.measured_reg(0) == 1
    assert protocol.target_reg(1) == 2
    assert protocol.measured_reg(1) == 3


def test_persist_reg():
    assert protocol.persist_reg(0) == 4
    assert protocol.persist_reg(1) == 5


def test_target_reg_rejects_invalid_channel():
    with pytest.raises(ValueError):
        protocol.target_reg(2)
    with pytest.raises(ValueError):
        protocol.measured_reg(-1)
    with pytest.raises(ValueError):
        protocol.persist_reg(2)


def test_build_request_little_endian():
    assert protocol.build_request(0, 1500) == bytes([0xAA, 0x00, 0xDC, 0x05])
    assert protocol.build_request(2, -1) == bytes([0xAA, 0x02, 0xFF, 0xFF])
    assert protocol.build_request(1) == bytes([0xAA, 0x01, 0x00, 0x00])


def test_build_request_rejects_out_of_range_volts():
    with pytest.raises(ValueError):
        protocol.build_request(0, 40000)


def test_parse_response_round_trip():
    frame = bytes([0x55, 0x01, 0x65, 0x00])
    response = protocol.parse_response(frame)
    assert response.reg == 1
    assert response.volts == 101


def test_parse_response_negative_volts():
    frame = bytes([0x55, 0x00, 0xFF, 0xFF])
    response = protocol.parse_response(frame)
    assert response.volts == -1


def test_parse_response_rejects_bad_sof():
    with pytest.raises(protocol.ProtocolError):
        protocol.parse_response(bytes([0x00, 0x01, 0x00, 0x00]))


def test_parse_response_rejects_wrong_length():
    with pytest.raises(protocol.ProtocolError):
        protocol.parse_response(bytes([0x55, 0x01, 0x00]))


def test_parse_response_rejects_reg_mismatch():
    with pytest.raises(protocol.ProtocolError):
        protocol.parse_response(bytes([0x55, 0x02, 0x00, 0x00]), expected_reg=1)
