#!/usr/bin/env python3
"""The fan of the active cooler under Pi OS, at runtime only (sysfs; a reboot undoes it).

usage: fan.py full | stock | read | pwm <0-255>  <file>      (environment: BOARD=<address>, KNOWN=<known_hosts file>)
full    fan at PWM 255 and kept there. Started right after the power-on: waits for ssh and is done before the
        drivers' first reading (90 s after the boot).
stock   the trip temperatures of the device tree again, so that the governor drives the fan
pwm     one fixed value, after "full"
Appends what it did and read to <file>. Exit code 1: refused, or the values read back are not the ones asked for.

"full" leaves the thermal zone enabled and its critical trip (110 C) untouched. It lowers the four fan trips to 10-13 C, so
the governor (step_wise is the only one in this kernel) asks for its highest level (PWM 250) at every working temperature
and never changes it. Then PWM is set to 255. The firmware's own temperature limit doesn't depend on any of this."""
import os
import re
import subprocess
import sys
import time

IP, KNOWN = os.environ['BOARD'], os.environ['KNOWN']
what, out = sys.argv[1], sys.argv[-1]
OPT = ['-o', 'BatchMode=yes', '-o', 'ConnectTimeout=5', '-o', f'UserKnownHostsFile={KNOWN}', '-o', 'StrictHostKeyChecking=accept-new']
Z, H = '/sys/class/thermal/thermal_zone0', '/sys/devices/platform/cooling_fan/hwmon/hwmon*'
STOCK, LOW = (50000, 60000, 67500, 75000), (10000, 11000, 12000, 13000)
READ = (f'echo "uptime $(cut -d" " -f1 /proc/uptime) mode $(cat {Z}/mode) trips $(cat {Z}/trip_point_[0-4]_temp | tr "\\n" " ")'
        f'state $(cat /sys/class/thermal/cooling_device0/cur_state) pwm $(cat {H}/pwm1) rpm $(cat {H}/fan1_input)"; '
        'vcgencmd measure_temp; vcgencmd get_throttled')


def ssh(c, check=True):
    r = subprocess.run(['ssh', *OPT, f'pi@{IP}', c], stdin=subprocess.DEVNULL, capture_output=True, text=True)
    if check and r.returncode:
        log(f'FAILED ({r.returncode}): {c[:80]}: {r.stderr.strip()[-200:]}')
        sys.exit(1)
    return r


def log(t):
    line = f'{time.strftime("%FT%TZ", time.gmtime())} {what}: {t}'.replace(IP, '<board>')
    print(line, flush=True)
    open(out, 'a').write(line + '\n')


def read():
    t = ssh(READ).stdout.replace('\n', ' ')
    log(t)
    return {k: v for k, v in re.findall(r'(pwm|rpm|state|mode) (\w+)', t)}


def trips(values):
    ssh(' && '.join(f'echo {v} | sudo -n tee {Z}/trip_point_{i}_temp > /dev/null' for i, v in enumerate(values, 1)))


def pwm(v):
    ssh(f'echo {v} | sudo -n tee {H}/pwm1 > /dev/null')


t0 = time.time()
while ssh('true', check=False).returncode:
    if time.time() - t0 > 100:
        log('no ssh in 100 s')
        sys.exit(1)
    time.sleep(1)
if what == 'read':
    read()
elif what == 'stock':
    read()
    trips(STOCK)
    time.sleep(10)
    read()
elif what == 'pwm':
    pwm(int(sys.argv[2]))
    time.sleep(8)
    if read()['pwm'] != sys.argv[2]:
        sys.exit(1)
elif what == 'full':
    read()
    trips(LOW)
    time.sleep(4)  # the governor's next pass sets level 4 (PWM 250)
    read()
    pwm(255)
    for pause in (8, 10):
        time.sleep(pause)
        r = read()
        if r['pwm'] != '255' or r['state'] != '4' or r['mode'] != 'enabled' or int(r['rpm']) < 1000:
            log('NOT at full speed')
            sys.exit(1)
    log('full speed, held')
else:
    sys.exit(__doc__)
