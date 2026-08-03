import pytest

from rs485_simple_adapter_cli.transport import Rs485SimpleTransport, Rs485SimpleTransportError


def test_open_nonexistent_port_raises_clean_error():
    with pytest.raises(Rs485SimpleTransportError, match="could not open"):
        Rs485SimpleTransport("/dev/definitely-does-not-exist-xyz")
