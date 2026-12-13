#!/usr/bin/env python3
"""Run synthetic protocol/layout fixtures; no phone, firmware or kernel build."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
fixtures = [(name, name + '.c') for name in (
    'goodix9916r_report_decoder', 'goodix9916r_spi_read',
    'marble_gpi_spi_tre', 'marble_smmu_stream')]
fixtures += [('marble_touch_probe_clock', 'MarbleTouchProbeClock.c'),
             ('marble_touch_prereq_layout', None)]
# GPIO touch path; extra sources are linked in after the module under test.
fixtures += [('marble_gpio_spi', 'marble_gpio_spi.c'),
             ('marble_gpio_spi_tlmm', 'marble_gpio_spi_tlmm.c'),
             ('marble_gpio_version', 'marble_gpio_version.c marble_gpio_spi.c goodix9916r_spi_read.c'),
             ('marble_rpmh_vreg', 'marble_rpmh_vreg.c'),
             ('marble_goodix_touch', 'marble_goodix_touch.c goodix9916r_report_decoder.c')]
with tempfile.TemporaryDirectory(prefix='marble-host-') as temp:
    for name, source in fixtures:
        output = Path(temp) / name
        command = ['clang', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                   str(ROOT / 'touch' / ('test_' + name + '.c'))]
        if source:
            command += [str(ROOT / 'touch' / part) for part in source.split()]
        subprocess.run(command + ['-o', str(output)], check=True)
        subprocess.run([str(output)], check=True)
    # Post-v4 unattended-test pstore layout (legacy-xnu/post-v4).
    post = ROOT / 'legacy-xnu' / 'post-v4'
    for name in ('marble_autotest', 'marble_smp'):
        output = Path(temp) / name
        subprocess.run(['clang', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                        '-I', str(post / 'files' / 'osfmk' / 'arm64'), str(post / f'test_{name}.c'),
                        '-o', str(output)], check=True)
        subprocess.run([str(output)], check=True)
