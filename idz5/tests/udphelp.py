"""Общие помощники UDP IPv4 для тестов ИДЗ5."""

import socket
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def line_sock(timeout=3):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(timeout)
    s.bind(("127.0.0.1", 0))
    return s


def send(s, text):
    # Каждое сообщение обязано заканчиваться LF.
    if isinstance(text, str):
        data = text.encode()
    else:
        data = text
    if not data.endswith(b"\n"):
        data += b"\n"
    s.send(data)


def send_raw(s, text):
    """Кадр без добавления LF: для проверки некорректных пакетов."""
    s.send(text.encode() if isinstance(text, str) else text)


def recv(s):
    data, _ = s.recvfrom(65535)
    return data


def attach(s, port):
    s.connect(("127.0.0.1", port))


def hello(s, role, ident, tries=10, interval=0.05):
    """HELLO с ретрансмиссией; возвращает первый ответ (WELCOME/REJECT)."""
    for attempt in range(tries):
        try:
            send(s, f"HELLO {role} {ident}\n")
            return recv(s)
        except OSError:
            # ICMP port unreachable до привязки сервера: повторяем.
            time.sleep(interval)
    raise AssertionError("нет ответа на HELLO")


def connect(port, role, ident, expect=b"WELCOME"):
    s = line_sock()
    attach(s, port)
    reply = hello(s, role, ident)
    assert reply.startswith(expect), reply
    return s


class FakeUDP:
    """Одноразовый фейковый UDP-сервер: один запрос -> один ответ."""

    def __init__(self, frame):
        self.sock = line_sock(timeout=8)
        self.frame = frame
        import threading

        self.worker = threading.Thread(target=self._serve)
        self.worker.start()

    def _serve(self):
        try:
            data, addr = self.sock.recvfrom(65535)
            self.sock.sendto(self.frame, addr)
        except OSError:
            pass

    @property
    def port(self):
        return self.sock.getsockname()[1]

    def join(self):
        self.worker.join(timeout=2)
        self.sock.close()
