#!/usr/bin/env python3
"""Compile and exercise the RTC warning scheduler and wire-format fixtures."""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--fixture', type=Path, default=ROOT.parent /
                        'controller_v6_22_13/tests/FactoryTimer.Protocol.Tests/fixtures/warning_start_at.txt')
    args = parser.parse_args()
    if not args.fixture.is_file():
        parser.error('point --fixture at the shared controller tests/fixtures/warning_start_at.txt')
    display = ROOT / 'components/factory_display'
    firmware_host = ROOT / 'tests/firmware-host'
    lifecycle = ROOT / 'tests/lifecycle-host'
    cxx = ['g++', '-std=c++17', '-Wall', '-Wextra', '-Werror']
    includes = ['-I', lifecycle / 'stubs', '-I', ROOT / 'components/rtc_discipline']
    with tempfile.TemporaryDirectory(prefix='factory_warning_') as tmp:
        gpio = Path(tmp) / 'warning_output'
        protocol = Path(tmp) / 'warning_protocol'
        subprocess.run(cxx + includes + [lifecycle / 'warning_output_test.cpp', '-o', gpio], check=True)
        subprocess.run([gpio], check=True)
        subprocess.run(cxx + includes + ['-DCONFIG_IDF_TARGET_ESP32=0', '-DCONFIG_IDF_TARGET_ESP32S3=1',
                       lifecycle / 'warning_output_test.cpp', '-o', gpio], check=True)
        subprocess.run([gpio], check=True)
        subprocess.run(cxx + ['-I', ROOT / 'main', firmware_host / 'warning_protocol_test.cpp',
                              ROOT / 'main/protocol_codec.cpp', ROOT / 'main/countdown_timer.cpp',
                              '-o', protocol], check=True)
        subprocess.run([protocol, args.fixture.resolve()], check=True)
        conflicting = {
            'start': ['FACTORY_START_EDGE_DIAGNOSTICS=1', 'FACTORY_START_EDGE_GPIO=32'],
            'probe': ['FACTORY_TIMING_PROBE_OUTPUT=1', 'FACTORY_TIMING_PROBE_GPIO=32'],
            'commit': ['FACTORY_DISPLAY_EDGE_DIAGNOSTICS=1', 'FACTORY_DISPLAY_EDGE_GPIO=32'],
            'refresh': ['FACTORY_DISPLAY_REFRESH_EDGE_DIAGNOSTICS=1', 'FACTORY_DISPLAY_REFRESH_EDGE_GPIO=32'],
            'external crystal': ['RTC_CLK_SRC_EXT_CRYS=1'],
            'external oscillator': ['RTC_CLK_SRC_EXT_OSC=1'],
        }
        for label, defines in conflicting.items():
            run = subprocess.run(cxx + includes + [f'-DCONFIG_{name}' for name in defines] +
                                 ['-fsyntax-only', display / 'warning_output.cpp'], capture_output=True, text=True)
            assert run.returncode != 0 and 'GPIO32 is the warning output' in run.stderr, f'{label}: {run.stderr}'
        # Merely naming GPIO32 with its marker disabled must not reject an ordinary build.
        subprocess.run(cxx + includes + ['-DCONFIG_FACTORY_START_EDGE_GPIO=32',
                       '-DCONFIG_FACTORY_DISPLAY_EDGE_DIAGNOSTICS=1', '-DCONFIG_FACTORY_DISPLAY_EDGE_GPIO=17',
                       '-fsyntax-only', display / 'warning_output.cpp'], check=True)

    source = (display / 'factory_display.cpp').read_text()
    reset = source.split('extern "C" void factory_display_reset(void)', 1)[1].split('\n}', 1)[0]
    assert 'warning_output::Cancel();' in reset and 'factory_output::Cancel();' in reset
    warning = (display / 'warning_output.cpp').read_text().split('bool Init()', 1)[0]
    assert 'ESP_LOG' not in warning and 'portMAX_DELAY' not in warning and 'xSemaphoreTake(mutex, 0)' in warning
    arm = (ROOT / 'main/main.cpp').read_text()
    gate = arm.split('START refused: GPIO32 warning output is unavailable', 1)[1].split('} else if', 1)[0]
    assert 'AckResult::Invalid' in gate
    print(f'WARNING_CONTRACT=PASS conflicts_rejected={len(conflicting)} reset=1 callback_nonblocking=1')


if __name__ == '__main__':
    main()
