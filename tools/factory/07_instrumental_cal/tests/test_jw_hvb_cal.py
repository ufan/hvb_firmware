#!/usr/bin/env python3
"""Unit tests for tools/factory/07_instrumental_cal/jw_hvb_cal.py.

Copyright (c) 2026 Jianwei
SPDX-License-Identifier: Apache-2.0
"""

import json
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
import jw_hvb_cal as cal  # noqa: E402


class FakeSocket:
    """In-memory SCPI socket emulator for ScpiTcpDmm."""

    def __init__(self, responses):
        self.responses = dict(responses)
        self.sent = []
        self._pending = bytearray()
        self.closed = False

    def settimeout(self, _t):
        pass

    def sendall(self, data: bytes):
        cmd = data.decode("ascii").strip()
        self.sent.append(cmd)
        if cmd in self.responses:
            val = self.responses[cmd]
            if callable(val):
                reply = val()
            elif isinstance(val, list):
                reply = val.pop(0)
            else:
                reply = val
            self._pending.extend((str(reply) + "\n").encode("ascii"))

    def recv(self, n: int) -> bytes:
        out = bytes(self._pending[:n])
        del self._pending[:n]
        return out

    def close(self):
        self.closed = True


class MockPhysicsHvb:
    """Simulates a physical jw_hvb channel with realistic DW-P202 gain error,
    R12-R15 (400 kOhm) series droop under 10 MOhm DMM loading, and divider error."""

    def __init__(self):
        # True physical plant parameters (deliberately off nominal)
        self.dac_gain_v_per_code = (2000.0 / 65536.0) * 1.024  # +2.4% HV module gain
        self.dac_offset_v = 3.5                                # +3.5 V offset
        self.adc_counts_per_v = (1.0 / 0.0002387) * 0.985      # -1.5% divider tolerance
        self.adc_v_offset_counts = -1200.0
        self.adc_i_counts_per_na = 1.0 / 0.0014901             # matches 14901e-6
        self.unloaded_leakage_na = -4.2                        # -> i_cal_b ~ +42 raw
        self.r_series_ohm = 400e3
        self.dmm_r_in_ohm = 10e6

        self.dmm_connected = True
        self.load_ohms = None
        self.dac_code = 0
        self.cal_enabled = False
        self.dac_history = []
        self.commits = []
        self.fail_on_read_count = None
        self.dmm_read_count = 0

        # Holding registers (starting at nominal factory defaults)
        self.holding = {
            cal.CH_OUTPUT_CAL_K(0): 32768,
            cal.CH_OUTPUT_CAL_K_EXP(0): -4,
            cal.CH_OUTPUT_CAL_B(0): 0,
            cal.CH_MEASURED_V_CAL_K(0): 2387,
            cal.CH_MEASURED_V_CAL_K_EXP(0): -6,
            cal.CH_MEASURED_V_CAL_B(0): 0,
            cal.CH_MEASURED_I_CAL_K(0): 14901,
            cal.CH_MEASURED_I_CAL_K_EXP(0): -6,
            cal.CH_MEASURED_I_CAL_B(0): 0,
            cal.CH_CAL_OUTPUT_ENABLE(0): 0,
            cal.CH_CAL_DAC_CODE(0): 0,
        }
        self.last_raw_v = 0
        self.last_raw_i = 0

    def true_unloaded_v(self, code):
        if not self.cal_enabled or code == 0:
            return 0.0
        return code * self.dac_gain_v_per_code + self.dac_offset_v

    def true_tp4_v(self, code):
        v_unloaded = self.true_unloaded_v(code)
        if v_unloaded == 0.0:
            return 0.0
        if self.dmm_connected:
            # 10 MOhm DMM loads TP4 across 400 kOhm R12-R15 (-3.846% droop)
            return v_unloaded * (self.dmm_r_in_ohm / (self.dmm_r_in_ohm + self.r_series_ohm))
        return v_unloaded

    def sample_adc(self):
        v_tp4 = self.true_tp4_v(self.dac_code)
        self.last_raw_v = round(v_tp4 * self.adc_counts_per_v + self.adc_v_offset_counts)
        i_na = self.unloaded_leakage_na
        if self.load_ohms is not None and v_tp4 > 0:
            i_na += (v_tp4 / self.load_ohms) * 1e9
        self.last_raw_i = round(i_na * self.adc_i_counts_per_na)

    def read_register(self, addr, _dec=0, functioncode=4, signed=False):
        if functioncode == 3:
            return self.holding.get(addr, 0)
        if addr == cal.CH_CAPABILITIES(0):
            return (cal.CH_CAP_RAW_OUTPUT_DRIVE
                    | cal.CH_CAP_VOLTAGE_MEASUREMENT
                    | cal.CH_CAP_CURRENT_MEASUREMENT)
        if addr == cal.CH_STATUS(0):
            return 0x0001
        if addr == cal.CH_MEASURED_VOLTAGE(0):
            return 0
        if addr == cal.CH_MEASURED_CURRENT(0):
            return 0
        return 0

    def read_registers(self, addr_hi, count, functioncode=4):
        assert count == 2 and functioncode == 4
        val = self.last_raw_v if addr_hi == cal.CH_RAW_ADC_VOLTAGE_HI(0) else self.last_raw_i
        if val < 0:
            val += 0x100000000
        return [(val >> 16) & 0xFFFF, val & 0xFFFF]

    def write_register(self, addr, value, number_of_decimals=0, functioncode=6, signed=False):
        if addr == cal.CH_CAL_OUTPUT_ENABLE(0):
            self.cal_enabled = bool(value)
            self.holding[addr] = value
        elif addr == cal.CH_CAL_DAC_CODE(0):
            self.dac_code = value
            self.dac_history.append(value)
            self.holding[addr] = value
        elif addr == cal.CH_CAL_SAMPLE_CMD(0):
            self.sample_adc()
        elif addr == cal.CH_CAL_COMMIT_CMD(0):
            self.commits.append(dict(self.holding))
        else:
            self.holding[addr] = value


class MockDmm(cal.DmmBackend):
    def __init__(self, plant: MockPhysicsHvb):
        self.plant = plant
        self.configured = False

    def idn(self) -> str:
        return "Hantek, HDM3065_2000V_50A, MOCK12345, 2.0.0.6"

    def configure_dcv(self, range_v=2000.0, nplc=10):
        self.configured = True

    def read_dcv(self, n_samples=1, inter_sample_s=0.0):
        self.plant.dmm_read_count += 1
        if (self.plant.fail_on_read_count is not None
                and self.plant.dmm_read_count >= self.plant.fail_on_read_count):
            raise cal.DmmError("Simulated DMM read failure")
        if not self.plant.dmm_connected:
            return [0.001] * n_samples
        return [self.plant.true_tp4_v(self.plant.dac_code)] * n_samples


def _make_fast_args():
    parser = cal.build_parser()
    args = parser.parse_args([
        "--dmm", "scpi://192.168.101.9:5025",
        "--settle-poll-s", "0.0",
        "--inter-sample-s", "0.0",
        "--ramp-down-step-s", "0.0",
        "--post-cal-settle-s", "0.0",
        "--samples-per-point", "2,2,2,2,2",
        "--operator", "tester",
        "--serial", "SN-001",
    ])
    args.fractions = [float(f) for f in args.fractions.split(",")]
    args.samples_per_point = [int(n) for n in args.samples_per_point.split(",")]
    args.max_voltage_raw = args.max_voltage * 10
    return args


class TestJwHvbCal(unittest.TestCase):
    def test_scpi_tcp_dmm_verifies_sens_range_quirk(self):
        sock = FakeSocket({
            "*IDN?": "Hantek, HDM3065_2000V_50A, CN2515013002455, 2.0.0.6",
            "SYST:ERR?": ['+0,"No error"', '+0,"No error"'],
            "SENS:VOLT:DC:RANG?": "+2.000000E+03",
            "READ?": ["+5.001230E+02", "+5.001250E+02"],
        })
        dmm = cal.ScpiTcpDmm("192.168.101.9", 5025, sock=sock)
        self.assertIn("HDM3065_2000V_50A", dmm.idn())
        dmm.configure_dcv(range_v=2000.0, nplc=10)
        vals = dmm.read_dcv(n_samples=2)
        self.assertAlmostEqual(vals[0], 500.123, places=3)
        self.assertAlmostEqual(vals[1], 500.125, places=3)
        self.assertIn("SENS:VOLT:DC:RANG?", sock.sent)
        dmm.close()
        self.assertTrue(sock.closed)

    def test_scpi_tcp_dmm_rejects_wrong_range(self):
        sock = FakeSocket({
            "SYST:ERR?": ['+0,"No error"', '+0,"No error"'],
            "SENS:VOLT:DC:RANG?": "+1.000000E+03",
        })
        dmm = cal.ScpiTcpDmm("192.168.101.9", 5025, sock=sock)
        with self.assertRaises(cal.DmmError):
            dmm.configure_dcv(range_v=2000.0, nplc=10)

    def test_two_step_cal_eliminates_10mohm_droop_and_preserves_i_cal_k(self):
        plant = MockPhysicsHvb()
        dmm = MockDmm(plant)
        args = _make_fast_args()

        prompts = []

        def fake_input(prompt):
            prompts.append(prompt)
            if "UNLOADED" in prompt:
                # Simulate operator physically disconnecting the 10 MOhm DMM
                plant.dmm_connected = False
            return "yes"

        plan = cal.calibrate_channel(plant, dmm, 0, args, dry_run=False, input_fn=fake_input)
        self.assertIsNotNone(plan)
        self.assertTrue(plan["committed_meas_v"])
        self.assertTrue(plan["committed_out"])
        self.assertTrue(plan["committed_i_b"])
        self.assertEqual(len(plant.commits), 2)

        # Verify i_cal_k and i_cal_k_exp were NEVER modified
        self.assertEqual(plant.holding[cal.CH_MEASURED_I_CAL_K(0)], 14901)
        self.assertEqual(plant.holding[cal.CH_MEASURED_I_CAL_K_EXP(0)], -6)
        # Verify unloaded i_cal_b recovered (+42 raw for -4.2 nA leakage)
        self.assertAlmostEqual(plant.holding[cal.CH_MEASURED_I_CAL_B(0)], 42, delta=1)

        # Verify meas-v accuracy at 1500 V (must be within < 0.5 V of true TP4 V)
        vf = plan["step1_meas_v"]
        self.assertLess(vf["max_resid_v"], 0.5)
        raw_v_at_1500 = round(1500.0 * plant.adc_counts_per_v + plant.adc_v_offset_counts)
        meas_v_1500 = (cal.apply_gain(raw_v_at_1500, vf["v_k"], vf["v_k_exp"]) + vf["v_b"]) / 10.0
        self.assertAlmostEqual(meas_v_1500, 1500.0, delta=0.5)

        # Verify out_cal predicts UNLOADED DAC code accurately (NO -3.85% / -58 V droop!)
        of = plan["step2_out"]
        self.assertLess(of["max_resid_v"], 0.5)
        dac_for_1500 = cal.dac_code_for_voltage_raw(15000, of["out_k"], of["out_k_exp"], of["out_b"])
        plant.cal_enabled = True
        achieved_unloaded_v = plant.true_unloaded_v(dac_for_1500)
        self.assertAlmostEqual(achieved_unloaded_v, 1500.0, delta=1.0)

    def test_step2_real_load_guard_skips_i_cal_b(self):
        plant = MockPhysicsHvb()
        plant.load_ohms = 1e9  # 1 GOhm accidentally left attached -> 200..1800 nA
        dmm = MockDmm(plant)
        args = _make_fast_args()

        def fake_input(prompt):
            if "UNLOADED" in prompt:
                plant.dmm_connected = False
            return "yes"

        plan = cal.calibrate_channel(plant, dmm, 0, args, dry_run=False, input_fn=fake_input)
        self.assertIsNotNone(plan)
        self.assertTrue(plan["committed_out"])
        self.assertFalse(plan["committed_i_b"])
        self.assertFalse(plan["step2_i_offset"]["ok"])
        # i_cal_b must remain untouched (0)
        self.assertEqual(plant.holding[cal.CH_MEASURED_I_CAL_B(0)], 0)

    def test_stepped_reverse_ramp_down_on_dmm_error(self):
        plant = MockPhysicsHvb()
        plant.fail_on_read_count = 3  # fail during point 2 (after 2 samples at point 1)
        dmm = MockDmm(plant)
        args = _make_fast_args()

        with self.assertRaises(cal.DmmError):
            cal.calibrate_channel(plant, dmm, 0, args, dry_run=False, input_fn=lambda _: "yes")

        # Must have ramped back down through previous code and finished at DAC=0, output OFF
        self.assertEqual(plant.dac_code, 0)
        self.assertFalse(plant.cal_enabled)
        self.assertEqual(plant.dac_history[-1], 0)
        self.assertGreaterEqual(len(plant.dac_history), 4)
        # Second-to-last DAC write must be the lower visited code (reverse descent)
        self.assertEqual(plant.dac_history[-2], plant.dac_history[0])

    def test_report_generation(self):
        plant = MockPhysicsHvb()
        dmm = MockDmm(plant)
        args = _make_fast_args()

        def fake_input(prompt):
            if "UNLOADED" in prompt:
                plant.dmm_connected = False
            return "yes"

        plan = cal.calibrate_channel(plant, dmm, 0, args, dry_run=False, input_fn=fake_input)
        cal.verify_post_cal(plant, [plan], -10, 0.0)
        board_info = {
            "protocol": "3.4",
            "variant_id": 1,
            "supported_channels": 2,
            "fw_version": "0.92.0",
            "fw_version_hex": "0x005C0000",
            "current_unit_exp": -10,
            "hw_rev": 1,
        }
        with tempfile.TemporaryDirectory() as tmpdir:
            plan["current_verify"] = {
                "load_ohms": 1e9,
                "tolerance_pct": 7.0,
                "all_pass": True,
                "points": [
                    {"target_v": 200.0, "meas_v": 200.0, "meas_i_na": 204.0, "expected_i_na": 200.0, "err_pct": 2.0, "pass": True},
                    {"target_v": 1000.0, "meas_v": 1000.0, "meas_i_na": 1025.0, "expected_i_na": 1000.0, "err_pct": 2.5, "pass": True},
                ],
            }
            json_p, md_p = cal.write_reports(tmpdir, board_info, dmm.idn(), args, [plan])
            data = json.loads(json_p.read_text(encoding="utf-8"))
            md = md_p.read_text(encoding="utf-8")
            svg_p = json_p.with_name(f"{json_p.stem}_ch0.svg")
            self.assertTrue(svg_p.exists())
            svg_txt = svg_p.read_text(encoding="utf-8")
            self.assertIn("<svg", svg_txt)
            self.assertIn("Step 1: meas-v Residual", svg_txt)
            self.assertIn("Step 2: Unloaded out Residual", svg_txt)
            self.assertIn("Step 3: Current Error", svg_txt)
            self.assertEqual(data["operator"], "tester")
            self.assertEqual(data["board_serial"], "SN-001")
            self.assertIn("HDM3065_2000V_50A", md)
            self.assertIn("Step 1", md)
            self.assertIn("Step 2", md)
            self.assertIn(svg_p.name, md)
            self.assertTrue(data["channels"][0]["post_cal"]["readback_ok"])

    def test_usbtmc_unbuffered_and_auto_discovery(self):
        with tempfile.TemporaryDirectory() as tmpdir:
            dev_dir = pathlib.Path(tmpdir) / "dev"
            sys_dir = pathlib.Path(tmpdir) / "sys"
            dev_dir.mkdir()
            (dev_dir / "usbtmc1").touch()
            (dev_dir / "usbtmc0").touch()

            # sysfs metadata marks usbtmc1 as Hantek HDM3065
            d1 = sys_dir / "usbtmc1" / "device"
            d1.mkdir(parents=True)
            (sys_dir / "usbtmc1" / "device" / "idVendor").write_text("049f", encoding="utf-8")
            (sys_dir / "usbtmc1" / "device" / "idProduct").write_text("605e", encoding="utf-8")
            (sys_dir / "usbtmc1" / "device" / "product").write_text("HDM3065", encoding="utf-8")

            devs = cal.discover_linux_usbtmc(str(dev_dir), str(sys_dir))
            self.assertEqual(len(devs), 2)
            self.assertEqual(devs[0]["path"], str(dev_dir / "usbtmc1"))
            self.assertTrue(devs[0]["is_hantek"])

        # Test unbuffered ScpiUsbtmcDmm read/write framing without Poll
        writes = []
        reads = [
            b"Hantek, HDM3065_2000V_50A, CN2515013002455, 2.0.0.6\n",
            b'+0,"No error"\n',
            b'+0,"No error"\n',
            b"+2.000000E+03\n",
            b"+1.000500E+03\n",
        ]
        closed = [False]

        class DummyPoll:
            def register(self, *_args):
                pass

            def poll(self, _ms):
                return [(99, 1)]

        dmm = cal.ScpiUsbtmcDmm(
            "/dev/usbtmc0",
            timeout=2.0,
            fd=99,
            poll_factory=DummyPoll,
            os_write=lambda _fd, b: (writes.append(b), len(b))[1],
            os_read=lambda _fd, _n: reads.pop(0) if reads else b"",
            os_close=lambda _fd: closed.__setitem__(0, True),
        )
        self.assertIn("HDM3065_2000V_50A", dmm.idn())
        dmm.configure_dcv(range_v=2000.0, nplc=10)
        self.assertAlmostEqual(dmm.read_dcv()[0], 1000.5, places=3)
        dmm.close()
        self.assertTrue(closed[0])

    def test_visa_dll_and_serial_dmm_backends(self):
        import ctypes
        from unittest import mock

        class FakeVisaLib:
            def __init__(self):
                self.last_cmd = b""
                self.closed = []

            def viOpenDefaultRM(self, rm_ptr):
                rm_ptr._obj.value = 1
                return 0

            def viFindRsrc(self, _rm, _expr, fl_ptr, cnt_ptr, desc_buf):
                fl_ptr._obj.value = 2
                cnt_ptr._obj.value = 1
                ctypes.memmove(desc_buf, b"USB0::0x049F::0x605E::CN2515013002455::INSTR\x00", 47)
                return 0

            def viFindNext(self, _fl, _desc):
                return -1

            def viOpen(self, _rm, _rsrc, _mode, _tmo, instr_ptr):
                instr_ptr._obj.value = 3
                return 0

            def viSetAttribute(self, _instr, _attr, _val):
                return 0

            def viWrite(self, _instr, payload, length, written_ptr):
                self.last_cmd = payload.strip()
                written_ptr._obj.value = length
                return 0

            def viRead(self, _instr, buf, _maxlen, ret_ptr):
                replies = {
                    b"*IDN?": b"Hantek, HDM3065_2000V_50A, CN2515013002455, 2.0.0.6\n",
                    b"SYST:ERR?": b'+0,"No error"\n',
                    b"SENS:VOLT:DC:RANG?": b"+2.000000E+03\n",
                    b"READ?": b"+4.999000E+02\n",
                }
                rep = replies.get(self.last_cmd, b"0\n")
                ctypes.memmove(buf, rep, len(rep))
                ret_ptr._obj.value = len(rep)
                return 0

            def viClose(self, handle):
                self.closed.append(handle if isinstance(handle, int) else handle.value)
                return 0

        fake_visa = FakeVisaLib()
        dmm_v = cal.ScpiVisaDllDmm("auto", visa_lib=fake_visa)
        self.assertIn("HDM3065", dmm_v.idn())
        dmm_v.configure_dcv(range_v=2000.0, nplc=10)
        self.assertAlmostEqual(dmm_v.read_dcv()[0], 499.9, places=2)
        dmm_v.close()
        self.assertIn(3, fake_visa.closed)

        with mock.patch.object(cal, "discover_linux_usbtmc", return_value=[]), \
             mock.patch.object(cal, "_load_visa_cdll", return_value=None):
            with self.assertRaises(cal.DmmError):
                cal.create_dmm("usb")

        with mock.patch.object(cal, "serial") as mock_serial:
            fake_ser = mock.MagicMock()
            fake_ser.readline.return_value = b"Hantek, HDM3065_2000V_50A, MOCK, 2.0\n"
            mock_serial.Serial.return_value = fake_ser
            dmm_s = cal.create_dmm("serial:///dev/ttyUSB1?baud=9600", timeout=2.0)
            self.assertIsInstance(dmm_s, cal.ScpiSerialDmm)
            self.assertEqual(dmm_s.port, "/dev/ttyUSB1")
            self.assertEqual(dmm_s.baud, 9600)
            self.assertIn("HDM3065", dmm_s.idn())
            dmm_s.close()


if __name__ == "__main__":
    unittest.main()
