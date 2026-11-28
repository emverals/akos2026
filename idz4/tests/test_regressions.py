#!/usr/bin/env python3
"""Регрессии отказов журнала, регистрации и разбора TCP-кадров."""
import os
import signal
import socket
import subprocess
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def fake_server(binary, args, frame):
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0))
        listener.listen()
        port = str(listener.getsockname()[1])
        def serve():
            conn, _ = listener.accept()
            with conn:
                conn.recv(1024)
                conn.sendall(frame)
        worker = threading.Thread(target=serve)
        worker.start()
        result = subprocess.run([str(ROOT / binary), '127.0.0.1', port, *args],
                                text=True, capture_output=True, timeout=5)
        worker.join(timeout=2)
        return result


def test_reject():
    p = fake_server('participant', ['tank', '0'], b'REJECT duplicate\n')
    assert p.returncode != 0 and 'REJECT' in p.stdout, (p.returncode, p.stdout, p.stderr)


def test_full():
    p = fake_server('observer', ['/dev/full'], b'END draw\n')
    assert p.returncode != 0 and p.stderr, (p.returncode, p.stdout, p.stderr)


def test_frames(check_nul=True):
    with socket.socket() as probe:
        probe.bind(('127.0.0.1', 0))
        port = probe.getsockname()[1]
    server = subprocess.Popen([str(ROOT / 'server'), '127.0.0.1', str(port),
                               str(ROOT / 'scenarios/duel.txt'), '42', '0'],
                              stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    sockets = []
    try:
        for _ in range(100):
            try:
                bad = socket.create_connection(('127.0.0.1', port), .2)
                break
            except OSError:
                time.sleep(.01)
        else:
            raise AssertionError('server did not start')
        sockets.append(bad)
        bad.settimeout(2)
        bad.sendall(b'HELLO O 0\x00ignored\n')
        try:
            response = bad.recv(4096)
        except ConnectionResetError:
            response = b''
        if check_nul:
            assert b'WELCOME' not in response, response

        def connect(role, ident):
            s = socket.create_connection(('127.0.0.1', port), 2)
            sockets.append(s)
            s.settimeout(3)
            f = s.makefile('rb')
            s.sendall(f'HELLO {role} {ident}\n'.encode())
            assert f.readline().startswith(b'WELCOME')
            return s, f

        obs, events = connect('O', 0)
        assert events.readline().startswith(b'SNAPSHOT')
        players = {('T', i): connect('T', i) for i in (0, 1)}
        players.update({('C', i): connect('C', i) for i in (0, 1)})
        for i in (0, 1):
            s, f = players['T', i]
            assert f.readline().startswith(b'OBS ')
            s.sendall(f'OBS 1+{2 if i == 0 else 1}\n'.encode())
        time.sleep(.1)
        assert b'\nOBS ' not in obs.recv(65535, socket.MSG_PEEK), 'OBS accepted without separator'
        for i in (0, 1):
            players['T', i][0].sendall(f'OBS 1 {2 if i == 0 else 1}\n'.encode())
        for i in (0, 1):
            s, f = players['C', i]
            assert f.readline().startswith(b'COORD ')
            s.sendall(f'COORD 1+{1-i}\n'.encode())
        time.sleep(.1)
        assert b'\nFOCUS ' not in obs.recv(65535, socket.MSG_PEEK), 'COORD accepted without separator'
        for i in (0, 1):
            players['C', i][0].sendall(f'COORD 1 {1-i}\n'.encode())
        for i in (0, 1):
            s, f = players['T', i]
            assert f.readline().startswith(b'ACT ')
            s.sendall(f'ACT 1+{1-i}+0+0\n'.encode())
        time.sleep(.1)
        assert b'\nINTENT ' not in obs.recv(65535, socket.MSG_PEEK), 'ACT accepted without separator'
        for i in (0, 1):
            players['T', i][0].sendall(f'ACT 1 {1-i} 0 0\n'.encode())
        lines = []
        while True:
            line = events.readline()
            assert line, lines
            lines.append(line.decode())
            if line.startswith(b'END '):
                break
        for kind in ('OBS', 'FOCUS', 'INTENT'):
            assert sum(line.startswith(kind + ' ') for line in lines) == 2, lines
        assert any('END draw' in line for line in lines), lines
        assert server.wait(timeout=3) == 0
    finally:
        for s in sockets:
            s.close()
        if server.poll() is None:
            server.send_signal(signal.SIGTERM)
        server.wait(timeout=3)


def test_shutdown_event_order():
    with socket.socket() as probe:
        probe.bind(('127.0.0.1', 0))
        port = probe.getsockname()[1]
    server = subprocess.Popen([str(ROOT / 'server'), '127.0.0.1', str(port),
                               str(ROOT / 'scenarios/duel.txt'), '42', '0'],
                              stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    sockets = []
    try:
        for _ in range(100):
            try:
                obs = socket.create_connection(('127.0.0.1', port), .2)
                break
            except OSError:
                time.sleep(.01)
        else:
            raise AssertionError('server did not start')
        sockets.append(obs)
        obs.settimeout(3)
        obs.sendall(b'HELLO O 0\n')
        players = []
        for role in ('T', 'C'):
            for ident in (0, 1):
                s = socket.create_connection(('127.0.0.1', port), 2)
                sockets.append(s)
                s.settimeout(3)
                f = s.makefile('rb')
                s.sendall(f'HELLO {role} {ident}\n'.encode())
                assert f.readline().startswith(b'WELCOME')
                players.append((s, f))
        for _, f in players[:2]:
            assert f.readline().startswith(b'OBS ')
        # SIGSTOP обеспечивает доставку ответа во время завершающей рассылки.
        os.kill(server.pid, signal.SIGSTOP)
        time.sleep(.05)
        server.send_signal(signal.SIGINT)
        players[0][0].sendall(b'OBS 1 2\n')
        os.kill(server.pid, signal.SIGCONT)
        data = b''
        while True:
            part = obs.recv(65535)
            if not part:
                break
            data += part
        assert b'END interrupted' in data, data
        assert data.split(b'END interrupted', 1)[1].count(b'\n') == 1, data
        assert server.wait(timeout=3) == 0
    finally:
        if server.poll() is None:
            os.kill(server.pid, signal.SIGCONT)
            server.send_signal(signal.SIGTERM)
        for s in sockets:
            s.close()
        server.wait(timeout=3)


def test_joined():
    test_frames(False)


if __name__ == '__main__':
    failures = []
    for test in (test_reject, test_full, test_frames, test_joined, test_shutdown_event_order):
        try:
            test()
            print(test.__name__ + ': OK')
        except Exception as error:
            failures.append(test.__name__)
            print(test.__name__ + ': FAIL', repr(error))
    if failures:
        raise SystemExit(1)
