#!/usr/bin/env python3
"""Регрессии отказов журнала, регистрации и разбора UDP-датаграмм."""

import signal
import socket
import subprocess
import threading
import time

from udphelp import (
    ROOT,
    FakeUDP,
    attach,
    connect,
    free_port,
    hello,
    line_sock,
    recv,
    send,
    send_raw,
)


def run(binary, args, timeout=5):
    return subprocess.run(
        [str(ROOT / binary), "127.0.0.1", *map(str, args)],
        text=True,
        capture_output=True,
        timeout=timeout,
    )


def test_reject():
    fake = FakeUDP(b"REJECT duplicate\n")
    p = run("participant", [fake.port, "tank", "0"])
    fake.join()
    assert p.returncode != 0 and "REJECT" in p.stdout, (
        p.returncode,
        p.stdout,
        p.stderr,
    )


def test_full():
    fake = FakeUDP(b"END draw\n")
    p = run("observer", [fake.port, "/dev/full"])
    fake.join()
    assert p.returncode != 0 and p.stderr, (p.returncode, p.stdout, p.stderr)


def test_ping():
    s = line_sock(timeout=5)
    port = s.getsockname()[1]
    p = subprocess.Popen(
        [str(ROOT / "observer"), "127.0.0.1", str(port)],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    try:
        data, addr = s.recvfrom(65535)
        assert data.startswith(b"HELLO"), data
        s.sendto(b"WELCOME O 0\n", addr)
        # Ретрансляции HELLO в полёте допустимы, ждём именно PING.
        while True:
            data, _ = s.recvfrom(65535)
            if data.startswith(b"PING"):
                break
            assert data.startswith(b"HELLO"), data
        s.sendto(b"PONG\n", addr)
        s.sendto(b"END draw\n", addr)
        data, _ = s.recvfrom(65535)
        assert data.startswith(b"ACK"), data
        assert p.wait(timeout=3) == 0
    finally:
        if p.poll() is None:
            p.kill()
            p.wait()


def test_lost_hello():
    # Первый HELLO теряется: клиент обязан ретранслировать его.
    s = line_sock(timeout=8)
    port = s.getsockname()[1]
    p = subprocess.Popen(
        [str(ROOT / "observer"), "127.0.0.1", str(port)],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    try:
        first, addr = s.recvfrom(65535)
        assert first.startswith(b"HELLO"), first
        time.sleep(0.3)
        second, addr = s.recvfrom(65535)
        assert second.startswith(b"HELLO"), second
        s.sendto(b"WELCOME O 0\n", addr)
        s.sendto(b"SNAPSHOT 0 5 3 2 0 ............... 0,0,1,10,4 1,4,1,10,4\n", addr)
        s.sendto(b"END draw\n", addr)
        ack, _ = s.recvfrom(65535)
        assert ack.startswith(b"ACK"), ack
        out = p.stdout.read()
        assert "SNAPSHOT" in out, out
        assert p.wait(timeout=3) == 0
    finally:
        if p.poll() is None:
            p.kill()
            p.wait()


def start_server(port, ticks="0"):
    argv = [
        str(ROOT / "server"),
        "127.0.0.1",
        str(port),
        str(ROOT / "scenarios/duel.txt"),
        "42",
        ticks,
    ]
    server = subprocess.Popen(argv, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    probe = line_sock(timeout=0.3)
    attach(probe, port)
    deadline = time.monotonic() + 2
    while time.monotonic() < deadline:
        try:
            send(probe, "PING\n")
            reply = recv(probe)
            assert reply.startswith(b"PONG"), reply
            probe.close()
            return server
        except (socket.timeout, OSError):
            time.sleep(0.01)
    probe.close()
    server.send_signal(signal.SIGTERM)
    server.wait(timeout=3)
    raise AssertionError("server did not start")


def collector(s, lines, done):
    """Непрерывно вычитывает датаграммы наблюдателя, чтобы события не терялись."""
    s.settimeout(0.2)
    while not done.is_set():
        try:
            lines.append(recv(s))
        except (socket.timeout, OSError):
            pass


def wait_count(lines, prefix, n, timeout=6):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        found = sum(1 for line in lines if line.startswith(prefix))
        if found >= n:
            return found
        time.sleep(0.02)
    raise AssertionError((prefix, n, lines))


def test_frames():
    port = free_port()
    server = None
    done = threading.Event()
    events = []
    reader = None
    sockets = []
    try:
        server = start_server(port)
        obs = connect(port, "O", 0)
        sockets.append(obs)
        assert recv(obs).startswith(b"SNAPSHOT")
        # Фоновое чтение: события не теряются между фазами.
        reader = threading.Thread(target=collector, args=(obs, events, done))
        reader.start()

        players = {("T", i): connect(port, "T", i) for i in (0, 1)}
        players.update({("C", i): connect(port, "C", i) for i in (0, 1)})
        sockets.extend(players.values())

        def task(s, prefix):
            # Повторные задания возможны: ждём именно строку с префиксом.
            s.settimeout(5)
            while True:
                line = recv(s)
                if line.startswith(prefix):
                    return line

        def count(prefix):
            return sum(1 for line in events if line.startswith(prefix))

        def tick_of(line, offset):
            return line.split()[offset].decode()

        wait_count(events, b"START ", 1)

        # Фаза донесений: некорректный кадр с LF проверяет разбор содержимого.
        for i in (0, 1):
            s = players["T", i]
            line = task(s, b"OBS ")
            tick, bits = tick_of(line, 1), 2 if i == 0 else 1
            send(s, f"OBS {tick}+{bits}")
            time.sleep(0.05)
            assert count(b"OBS ") == i, events
            send(s, f"OBS {tick} {bits}")
            assert wait_count(events, b"OBS ", i + 1) == i + 1

        # Фаза координаторов.
        for i in (0, 1):
            s = players["C", i]
            line = task(s, b"COORD ")
            tick, target = tick_of(line, 1), 1 - i
            send(s, f"COORD {tick}+{target}")
            time.sleep(0.05)
            assert count(b"FOCUS ") == i, events
            send(s, f"COORD {tick} {target}")
            assert wait_count(events, b"FOCUS ", i + 1) == i + 1

        # Фаза намерений.
        for i in (0, 1):
            s = players["T", i]
            line = task(s, b"ACT ")
            tick, target = tick_of(line, 2), 1 - i
            send(s, f"ACT {tick}+{target}+0+0")
            time.sleep(0.05)
            assert count(b"INTENT ") == i, events
            send(s, f"ACT {tick} {target} 0 0")
            assert wait_count(events, b"INTENT ", i + 1) == i + 1

        # Ровно по два события каждого вида: дубликаты ответов не учитываются.
        for kind in (b"OBS ", b"FOCUS ", b"INTENT "):
            assert count(kind) == 2, (kind, events)

        # Итог боя обязан прийти наблюдателю с причиной draw.
        assert wait_count(events, b"END ", 1) >= 1
        for line in events:
            if line.startswith(b"END "):
                assert b"END draw" in line, line
        # ACK шлёт только клиент и только после END.
        send(obs, "ACK")
        assert server.wait(timeout=5) == 0
    finally:
        done.set()
        if reader:
            reader.join(timeout=2)
        for s in sockets:
            s.close()
        if server is not None and server.poll() is None:
            server.send_signal(signal.SIGTERM)
        if server is not None:
            server.wait(timeout=3)


def expect_silence(s, window=0.4):
    """Сервер не отвечает на отброшенные кадры."""
    s.settimeout(window)
    try:
        reply = recv(s)
        raise AssertionError(reply)
    except socket.timeout:
        pass


def test_joined():
    # Многострочный пакет, слишком длинный пакет и NUL с LF не регистрируют роль.
    port = free_port()
    server = start_server(port)
    sockets = []
    try:
        bad = line_sock(timeout=0.5)
        attach(bad, port)
        sockets.append(bad)
        send_raw(bad, "HELLO O 5\nGARBAGE\n")
        expect_silence(bad)
        send_raw(bad, b"HELLO O 6" + b"A" * 9000 + b"\n")
        expect_silence(bad)
        send_raw(bad, b"HELLO O 7\x00\n")
        expect_silence(bad)
        # Сервер жив и принимает корректную регистрацию.
        s = connect(port, "O", 1)
        sockets.append(s)
        assert recv(s).startswith(b"SNAPSHOT")
    finally:
        for s in sockets:
            s.close()
        if server.poll() is None:
            server.send_signal(signal.SIGTERM)
        server.wait(timeout=3)


def test_duplicate():
    # Вторая регистрация той же роли отклоняется, первая продолжает работу.
    port = free_port()
    server = start_server(port)
    sockets = []
    try:
        first = connect(port, "T", 0)
        sockets.append(first)
        dup = line_sock()
        attach(dup, port)
        sockets.append(dup)
        reply = hello(dup, "T", 0)
        assert reply.startswith(b"REJECT"), reply
        # До регистрации всех ролей рассылок нет; доступность первой роли
        # проверяем повторным HELLO с того же сокета.
        reply = hello(first, "T", 0)
        assert reply.startswith(b"WELCOME"), reply
    finally:
        for s in sockets:
            s.close()
        if server.poll() is None:
            server.send_signal(signal.SIGTERM)
        server.wait(timeout=3)


def test_rehello():
    # Повторный HELLO уже зарегистрированной роли не сбрасывает её.
    port = free_port()
    server = start_server(port)
    sockets = []
    try:
        s = connect(port, "O", 0)
        sockets.append(s)
        assert recv(s).startswith(b"SNAPSHOT")
        reply = hello(s, "O", 0)
        assert reply.startswith(b"WELCOME"), reply
        assert not reply.startswith(b"REJECT"), reply
        # Повторный HELLO наблюдателя обязан доставить второй снимок.
        assert recv(s).startswith(b"SNAPSHOT"), reply
    finally:
        for s in sockets:
            s.close()
        if server.poll() is None:
            server.send_signal(signal.SIGTERM)
        server.wait(timeout=3)


def test_shutdown_event_order():
    # END interrupted приходит одной строкой, клиент обязан ответить ACK.
    port = free_port()
    server = start_server(port)
    sockets = []
    try:
        obs = connect(port, "O", 0)
        sockets.append(obs)
        players = []
        for role in ("T", "C"):
            for ident in (0, 1):
                s = connect(port, role, ident)
                sockets.append(s)
                players.append(s)
        for s in players[:2]:
            assert recv(s).startswith(b"OBS ")
        server.send_signal(signal.SIGINT)
        # Первый END намеренно пропускаем: END обязан повторяться до ACK.
        obs.settimeout(3)
        while True:
            first_end = recv(obs)
            if first_end.startswith(b"END "):
                break
        assert b"END interrupted" in first_end, first_end
        assert first_end.count(b"\n") == 1, first_end
        # До ACK приходят только повторы того же END.
        second_end = recv(obs)
        assert second_end == first_end, (first_end, second_end)
        send(obs, "ACK")
        assert server.wait(timeout=3) == 0
    finally:
        for s in sockets:
            s.close()
        if server.poll() is None:
            server.send_signal(signal.SIGTERM)
        server.wait(timeout=3)


def test_stale_frames():
    # Опоздавший FIELD старого такта и дубли не должны откатывать поле.
    s = line_sock(timeout=8)
    port = s.getsockname()[1]
    import tempfile
    import os

    logfd, logpath = tempfile.mkstemp(suffix=".log")
    os.close(logfd)
    p = subprocess.Popen(
        [str(ROOT / "observer"), "127.0.0.1", str(port), logpath],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    try:
        data, addr = s.recvfrom(65535)
        assert data.startswith(b"HELLO"), data
        s.sendto(b"WELCOME O 0\n", addr)
        while True:
            data, _ = s.recvfrom(65535)
            if data.startswith(b"PING"):
                break
            assert data.startswith(b"HELLO"), data
        s.sendto(b"PONG\n", addr)

        def field(tick, hp):
            return f"FIELD {tick} 5 3 2 0 ............... 0,0,1,{hp},4 1,4,1,{hp},4"

        # Формат кадров как в examples/duel.log.
        snap = lambda tick, hp: field(tick, hp).replace("FIELD", "SNAPSHOT", 1)
        for frame in [
            snap(0, 10),
            snap(1, 8),
            field(1, 8),
            field(1, 8),
            field(2, 5),
            field(1, 10),
            snap(2, 5),
        ]:
            s.sendto((frame + "\n").encode(), addr)
        s.sendto(b"END draw\n", addr)
        data, _ = s.recvfrom(65535)
        assert data.startswith(b"ACK"), data
        assert p.wait(timeout=3) == 0
        out = p.stdout.read()
        # Сырые кадры: только принятые, без дублей и опоздавших.
        expected = [
            line + "\n" for line in (snap(0, 10), snap(1, 8), field(1, 8), field(2, 5))
        ]
        raw = [
            line + "\n"
            for line in out.splitlines()
            if line.startswith(("FIELD", "SNAPSHOT"))
        ]
        assert raw == expected, raw
        # Такт 0 не сломан, такт 1 выведен дважды (SNAPSHOT и FIELD),
        # такт 2 один раз; повторы и опоздавшие кадры не откатили поле.
        assert out.count("Поле, такт 0") == 1, out
        assert out.count("Поле, такт 1") == 2, out
        assert out.count("Поле, такт 2") == 1, out
        with open(logpath, encoding="utf-8") as f:
            logged = f.read()
        log_raw = [
            line + "\n"
            for line in logged.splitlines()
            if line.startswith(("FIELD", "SNAPSHOT"))
        ]
        assert log_raw == expected, log_raw
        assert logged.count("Поле, такт 1") == 2, logged
        assert logged.count("Поле, такт 2") == 1, logged
    finally:
        if p.poll() is None:
            p.kill()
            p.wait()
        s.close()
        os.unlink(logpath)


if __name__ == "__main__":
    failures = []
    tests = (
        test_reject,
        test_full,
        test_ping,
        test_lost_hello,
        test_frames,
        test_joined,
        test_duplicate,
        test_rehello,
        test_shutdown_event_order,
        test_stale_frames,
    )
    for test in tests:
        try:
            test()
            print(test.__name__ + ": OK")
        except Exception as error:
            failures.append(test.__name__)
            print(test.__name__ + ": FAIL", repr(error))
    if failures:
        raise SystemExit(1)
