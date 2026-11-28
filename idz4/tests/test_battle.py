#!/usr/bin/env python3
import os, re, signal, socket, subprocess, tempfile, time
from pathlib import Path
P = Path(__file__).resolve().parents[1]
def battle(scenario, expected, forbidden=(), check=None):
    port = str(20000 + os.getpid() % 30000)
    processes = []
    def start(*args):
        p = subprocess.Popen(args, cwd=P, stdout=subprocess.DEVNULL if args[0] == './participant' else subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        processes.append(p)
        return p
    try:
        server = start('./server', '127.0.0.1', port, scenario, '42', '20')
        time.sleep(.2)
        obs = start('./observer', '127.0.0.1', port)
        for role, ident in [('tank','0'),('tank','1'),('coordinator','0'),('coordinator','1')]:
            start('./participant', '127.0.0.1', port, role, ident)
        output, _ = obs.communicate(timeout=10)
        for text in expected: assert text in output, output
        for text in forbidden: assert text not in output, output
        if check: check(output)
        for p in processes:
            assert p.wait(timeout=3) == 0, (p.args, p.returncode)
        print(scenario + ': OK')
    finally:
        for p in processes:
            if p.poll() is None: p.kill()
        for p in processes: p.wait()
def check_accuracy(output):
    # При фиксированном seed низкие биты LCG ранее исключали попадания танка 0.
    sources = {int(match) for match in re.findall(r'^HIT \d+ (\d+) \d+', output, re.M)}
    assert sources == {0, 1}, sources

def network_reconnect():
    # Файлы не ограничивают объём вывода процессов, в отличие от PIPE.
    port = str(20000 + os.getpid() % 30000)
    processes = []
    with tempfile.TemporaryDirectory() as directory:
        def start(name, *args):
            path = Path(directory) / name
            with path.open('w') as output:
                p = subprocess.Popen(args, cwd=P, stdout=output, stderr=subprocess.STDOUT, text=True)
            processes.append(p)
            return p, path

        def wait_for(path, predicate, timeout=8):
            deadline = time.monotonic() + timeout
            while time.monotonic() < deadline:
                text = path.read_text()
                if predicate(text):
                    return text
                time.sleep(.03)
            raise AssertionError(f'Таймаут ожидания {path.name}: {path.read_text()}')

        def stop(p):
            p.kill()
            p.wait(timeout=2)

        try:
            server, server_log = start('server', './server', '127.0.0.1', port,
                                       'scenarios/endurance.txt', '42', '40')
            wait_for(server_log, lambda s: 'ожидает' in s)
            obs1, log1 = start('obs1', './observer', '127.0.0.1', port)
            obs2, log2 = start('obs2', './observer', '127.0.0.1', port)
            tank0, _ = start('tank0', './participant', '127.0.0.1', port, 'tank', '0')
            tank1, _ = start('tank1', './participant', '127.0.0.1', port, 'tank', '1')
            coord0, _ = start('coord0', './participant', '127.0.0.1', port, 'coordinator', '0')
            coord1, _ = start('coord1', './participant', '127.0.0.1', port, 'coordinator', '1')
            wait_for(log1, lambda s: '\nFIELD 3 ' in s)
            wait_for(log2, lambda s: '\nFIELD 3 ' in s)
            stop(obs1)
            stop(tank0)
            stop(coord0)
            # Сервер должен обработать EOF до повторной регистрации ID.
            time.sleep(.2)
            obs1b, log1b = start('obs1b', './observer', '127.0.0.1', port)
            tank0b, tank_log = start('tank0b', './participant', '127.0.0.1', port, 'tank', '0')
            coord0b, coord_log = start('coord0b', './participant', '127.0.0.1', port, 'coordinator', '0')
            text = wait_for(log1b, lambda s: 'SNAPSHOT ' in s)
            match = re.search(r'^SNAPSHOT (\d+) .* 0,\d+,\d+,(\d+),4 ', text, re.M)
            assert match and int(match[1]) > 0 and 0 < int(match[2]) < 100000, text
            wait_for(tank_log, lambda s: 'Ответ: OBS ' in s and 'Ответ: ACT ' in s)
            wait_for(coord_log, lambda s: '\nCOORD ' in s)
            wait_for(log2, lambda s: '\nFIELD 5 ' in s)
            server.send_signal(signal.SIGINT)
            for p in (server, obs1b, obs2, tank0b, tank1, coord0b, coord1):
                assert p.wait(timeout=5) == 0, (p.args, p.returncode)
            for path in (log1b, log2, tank_log, coord_log):
                assert 'END interrupted' in path.read_text(), path.read_text()
            print('network reconnect and shutdown: OK')
        finally:
            for p in processes:
                if p.poll() is None:
                    p.kill()
            for p in processes:
                p.wait()

if __name__ == '__main__':
    battle('scenarios/duel.txt', ['DESTROY 0', 'DESTROY 1', 'END draw tick=1'])
    battle('scenarios/wall.txt', ['END limit tick=3'], ['\nSHOT ', '\nHIT '])
    battle('scenarios/delayed.txt', ['END draw tick=3', 'HIT 3'], ['HIT 1', 'HIT 2'])
    network_reconnect()
    battle('scenarios/accuracy.txt', ['END limit tick=200'], check=check_accuracy)

